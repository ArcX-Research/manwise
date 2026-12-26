#!/usr/bin/env python3
"""Report which exploit mitigations a built program carries.

Usage: check_hardening.py [--cc "COMPILER [OPTIONS]"] BINARY

The binary is read as data and never run. The report is JSON on standard
output. A protection is required when it belongs to the floor for the binary's
format, or when a reference program built by --cc with the matching option
shows it, which is how the script learns what this host can provide. Without
--cc only the floor is required.

    ELF floor:    pie, relro, bind_now, stack_canary, nonexecutable_stack
    Mach-O floor: pie, stack_canary, nonexecutable_stack

Exit status: 0 when no required protection is missing, 1 when one is, 2 when
the binary cannot be read or the reference compiler builds for another target.

Branch protection is judged by the first instruction of main, because startup
code that the compiler vendor built is linked into every program and can hold
landing pads of its own. "present" is null when main cannot be found (a
stripped ELF file); that is reported and not counted as missing.

Some options leave no dependable trace in a binary (stack clash protection,
automatic variable initialisation, the safer-semantics options, the fortify
level): the report lists them under "not_readable" instead of guessing. The
build records the options it used in BUILD/hardening/probe.log.
"""
import argparse
import json
import re
import shlex
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

LIMIT = 256 * 1024 * 1024
REFERENCE = """#include <stdio.h>
#include <string.h>
int main(int argc, char **argv) {
    char text[64];
    memcpy(text, argv[0], (size_t)argc);
    snprintf(text, sizeof(text), "%s", argv[argc - 1]);
    return puts(text) < 0;
}
"""
NOT_READABLE = [
    "stack clash protection", "automatic variable initialisation", "call-used register zeroing",
    "signed overflow, aliasing and null-pointer-check semantics", "fortify level (2 or 3)",
]
FLOOR = {
    "ELF": ("pie", "relro", "bind_now", "stack_canary", "nonexecutable_stack"),
    "Mach-O": ("pie", "stack_canary", "nonexecutable_stack"),
}
# The option that asks for each protection, per format. An empty list means the
# toolchain's default output is what the reference shows.
OPTIONS = {
    "ELF": {
        "pie": ["-fPIE", "-pie"], "relro": ["-Wl,-z,relro"], "bind_now": ["-Wl,-z,now"],
        "nonexecutable_stack": ["-Wl,-z,noexecstack"], "stack_canary": ["-fstack-protector-strong"],
        "fortified_calls": ["-U_FORTIFY_SOURCE", "-D_FORTIFY_SOURCE=2"],
        "branch_protection_code": {"x86": ["-fcf-protection=full"], "arm": ["-mbranch-protection=standard"]},
        "branch_protection_marking": {"x86": ["-fcf-protection=full"], "arm": ["-mbranch-protection=standard"]},
    },
    "Mach-O": {
        "pie": ["-fPIE", "-Wl,-pie"], "nonexecutable_stack": [], "stack_canary": ["-fstack-protector-strong"],
        "fortified_calls": ["-U_FORTIFY_SOURCE", "-D_FORTIFY_SOURCE=2"],
        "branch_protection_code": {"x86": ["-fcf-protection=full"], "arm": ["-mbranch-protection=standard"]},
        "data_const": [], "bind_at_load": [],
    },
}
ARM_CODE = {
    0xd503233f: "paciasp", 0xd503237f: "pacibsp", 0xd50323bf: "autiasp", 0xd50323ff: "autibsp",
    0xd65f0bff: "retaa", 0xd65f0fff: "retab",
    0xd503245f: "bti c", 0xd503249f: "bti j", 0xd50324df: "bti jc",
}
X86_CODE = {b"\xf3\x0f\x1e\xfa": "endbr64", b"\xf3\x0f\x1e\xfb": "endbr32"}
# What a function compiled with branch protection starts with.
ENTRY = ("paciasp", "pacibsp", "bti c", "bti jc", "endbr64", "endbr32")
FORTIFIED = re.compile(r"^_{2,3}[A-Za-z0-9_]+_chk$")
CANARY = re.compile(r"^_{2,3}stack_chk_(fail|guard|fail_local)$")


class Unreadable(Exception):
    pass


class Reader:
    """Bounds-checked access to the file's bytes."""

    def __init__(self, data, little=True):
        self.data, self.order = data, "<" if little else ">"

    def unpack(self, layout, offset):
        size = struct.calcsize(self.order + layout)
        if offset < 0 or offset + size > len(self.data):
            raise Unreadable("a header points outside the file")
        return struct.unpack_from(self.order + layout, self.data, offset)

    def slice(self, offset, size):
        if offset < 0 or size < 0 or offset + size > len(self.data):
            raise Unreadable("a header points outside the file")
        return self.data[offset:offset + size]

    def text(self, offset, limit=None):
        end = self.data.find(b"\0", offset, None if limit is None else offset + limit)
        if offset < 0 or offset > len(self.data) or end < 0:
            raise Unreadable("a name is not terminated")
        return self.data[offset:end].decode("utf-8", "replace")


def item(present, evidence):
    return {"present": None if present is None else bool(present), "evidence": evidence}


def code_marks(architecture, blocks, entry):
    """Say how main begins, and count such instructions in all executable code.

    On x86 the count is of the byte pattern, which can also occur inside
    another instruction."""
    counts, arm = {}, architecture in ("aarch64", "arm64", "arm64e")
    for block in blocks:
        if arm:
            for (word,) in struct.iter_unpack("<I", block[:len(block) & ~3]):
                if word in ARM_CODE:
                    counts[ARM_CODE[word]] = counts.get(ARM_CODE[word], 0) + 1
        elif architecture in ("x86_64", "i386"):
            for pattern, name in X86_CODE.items():
                if block.count(pattern):
                    counts[name] = counts.get(name, 0) + block.count(pattern)
    evidence = {"in_all_code": dict(sorted(counts.items()))}
    if entry is None or len(entry) < 4:
        evidence["main_begins_with"] = "main was not found"
        return item(None, evidence)
    first = ARM_CODE.get(struct.unpack("<I", entry[:4])[0]) if arm else X86_CODE.get(entry[:4])
    evidence["main_begins_with"] = first or "bytes " + entry[:4].hex(" ")
    return item(first in ENTRY, evidence)


def symbols(names):
    canary = sorted(name for name in names if CANARY.match(name))
    fortified = sorted(name for name in names if FORTIFIED.match(name) and not CANARY.match(name))
    return (item(canary, canary or "no __stack_chk symbol"),
            item(fortified, fortified or "no fortified (_chk) library calls"))


def inspect_elf(data):
    if len(data) < 20 or data[4] not in (1, 2) or data[5] not in (1, 2):
        raise Unreadable("unsupported ELF class or byte order")
    wide, r = data[4] == 2, Reader(data, data[5] == 1)
    if wide:
        kind, machine, _, _, phoff, shoff, _, _, phentsize, phnum, shentsize, shnum, _ = r.unpack("HHIQQQIHHHHHH", 16)
    else:
        kind, machine, _, _, phoff, shoff, _, _, phentsize, phnum, shentsize, shnum, _ = r.unpack("HHIIIIIHHHHHH", 16)
    architecture = {3: "i386", 62: "x86_64", 40: "arm", 183: "aarch64", 243: "riscv"}.get(machine, "machine %d" % machine)
    segments = []
    for i in range(phnum):
        at = phoff + i * phentsize
        if wide:
            p_type, flags, offset, vaddr, _, filesz, _, align = r.unpack("IIQQQQQQ", at)
        else:
            p_type, offset, vaddr, _, filesz, _, flags, align = r.unpack("IIIIIIII", at)
        segments.append((p_type, flags, offset, filesz, align, vaddr))
    dynamic = {}
    for p_type, _, offset, filesz, *_ in segments:
        if p_type != 2:
            continue
        step = 16 if wide else 8
        for at in range(offset, offset + filesz - step + 1, step):
            tag, value = r.unpack("qQ" if wide else "iI", at)
            if tag == 0:
                break
            dynamic.setdefault(tag, []).append(value)
    flags, flags_1 = sum(dynamic.get(30, [])), sum(dynamic.get(0x6ffffffb, []))
    interpreter = any(p_type == 3 for p_type, *_ in segments)
    names, entry = set(), None
    for i in range(shnum):
        at = shoff + i * shentsize
        if wide:
            _, sh_type, _, _, offset, size, link, _, _, entsize = r.unpack("IIQQQQIIQQ", at)
        else:
            _, sh_type, _, _, offset, size, link, _, _, entsize = r.unpack("IIIIIIIIII", at)
        if sh_type not in (2, 11) or not entsize or link >= shnum:
            continue
        strings = r.unpack("IIQQQQ" if wide else "IIIIII", shoff + link * shentsize)[4:6]
        table = Reader(r.slice(*strings))
        for symbol in range(offset, offset + size - entsize + 1, entsize):
            if wide:
                name, _, _, defined, value = r.unpack("IBBHQ", symbol)
            else:
                name, value, _, _, _, defined = r.unpack("IIIBBH", symbol)
            if not name:
                continue
            names.add(table.text(name))
            if table.text(name) == "main" and defined:
                for p_type, _, start, filesz, _, vaddr in segments:
                    if p_type == 1 and vaddr <= value < vaddr + filesz:
                        entry = r.slice(start + value - vaddr, min(4, vaddr + filesz - value))
    marks = set()
    for p_type, _, offset, filesz, align, _ in segments:
        if p_type not in (4, 0x6474e553):
            continue
        pad = 8 if align == 8 else 4
        at, end = offset, offset + filesz
        while at + 12 <= end:
            namesz, descsz, note = r.unpack("III", at)
            name = r.slice(at + 12, namesz)
            desc = at + (12 + namesz + pad - 1) // pad * pad
            if note == 5 and name == b"GNU\0":
                feature = desc
                while feature + 8 <= desc + descsz:
                    pr_type, pr_size = r.unpack("II", feature)
                    if pr_type in (0xc0000000, 0xc0000002) and pr_size >= 4:
                        bits = r.unpack("I", feature + 8)[0]
                        labels = ("BTI", "PAC", "GCS") if pr_type == 0xc0000000 else ("IBT", "SHSTK")
                        marks.update(label for bit, label in enumerate(labels) if bits >> bit & 1)
                    feature += 8 + (pr_size + (7 if wide else 3)) // (8 if wide else 4) * (8 if wide else 4)
            at = desc + (descsz + pad - 1) // pad * pad
    stack = [flags for p_type, flags, *_ in segments if p_type == 0x6474e551]
    relro = any(p_type == 0x6474e552 for p_type, *_ in segments)
    canary, fortified = symbols(names)
    code = code_marks(architecture, [r.slice(offset, filesz) for p_type, flags, offset, filesz, *_ in segments
                                    if p_type == 1 and flags & 1], entry)
    if kind == 3 and flags_1 & 0x08000000:
        pie = item(True, "ET_DYN with DF_1_PIE")
    elif kind == 3 and interpreter:
        pie = item(True, "ET_DYN with a program interpreter")
    else:
        pie = item(False, "ET_EXEC: loaded at a fixed address" if kind == 2 else "not a position-independent executable")
    now = [label for label, found in (("DT_BIND_NOW", 24 in dynamic), ("DF_BIND_NOW", flags & 8), ("DF_1_NOW", flags_1 & 1)) if found]
    return {"format": "ELF", "architecture": architecture, "protections": {
        "pie": pie,
        "relro": item(relro, "PT_GNU_RELRO segment; full RELRO when bind_now is also present" if relro else "no PT_GNU_RELRO segment"),
        "bind_now": item(now, now or "lazy binding: no DT_BIND_NOW, DF_BIND_NOW or DF_1_NOW"),
        "stack_canary": canary,
        "fortified_calls": fortified,
        "nonexecutable_stack": item(stack and not stack[0] & 1,
                                    "no PT_GNU_STACK segment" if not stack else "PT_GNU_STACK flags %s" % "".join(
                                        letter for bit, letter in ((4, "R"), (2, "W"), (1, "X")) if stack[0] & bit)),
        "branch_protection_code": code,
        "branch_protection_marking": item(marks, sorted(marks) or "no feature bits in .note.gnu.property"),
    }}


def code_signature(r, offset, size):
    """The flags of an embedded code signature; its fields are big-endian."""
    blob = Reader(r.slice(offset, size), little=False)
    magic, _, count = blob.unpack("III", 0)
    if magic != 0xfade0cc0:
        return {"present": True, "evidence": "unrecognised signature data"}
    for i in range(min(count, 64)):
        _, at = blob.unpack("II", 12 + 8 * i)
        if blob.unpack("I", at)[0] == 0xfade0c02:
            flags = blob.unpack("I", at + 12)[0]
            return {"present": True, "adhoc": bool(flags & 2), "linker_signed": bool(flags & 0x20000),
                    "hardened_runtime": bool(flags & 0x10000)}
    return {"present": True, "evidence": "no code directory"}


def inspect_macho(data):
    magic = struct.unpack_from("<I", data)[0]
    if magic not in (0xfeedface, 0xfeedfacf):
        raise Unreadable("big-endian Mach-O files are not supported")
    wide, r = magic == 0xfeedfacf, Reader(data)
    _, cputype, cpusubtype, _, ncmds, _, flags = r.unpack("IiiIIII", 0)
    architecture = {7: "i386", 0x01000007: "x86_64", 12: "arm", 0x0100000c: "arm64"}.get(cputype, "cpu %d" % cputype)
    if architecture == "arm64" and cpusubtype & 0xffffff == 2:
        architecture = "arm64e"
    at, names, text, segments, commands, signature, entry = 32 if wide else 28, set(), [], {}, {}, {"present": False}, None
    for _ in range(ncmds):
        command, size = r.unpack("II", at)
        if size < 8:
            raise Unreadable("a load command is too small")
        commands[command] = at
        if command == (0x19 if wide else 0x1):
            if wide:
                name, _, vmsize, _, _, _, initprot, nsects, seg_flags = r.unpack("16sQQQQiiII", at + 8)
            else:
                name, _, vmsize, _, _, _, initprot, nsects, seg_flags = r.unpack("16sIIIIiiII", at + 8)
            name = name.rstrip(b"\0").decode("ascii", "replace")
            segments[name] = (vmsize, initprot, seg_flags)
            for i in range(nsects):
                header = at + (72 if wide else 56) + i * (80 if wide else 68)
                if wide:
                    section, _, _, sect_size, offset = r.unpack("16s16sQQI", header)
                else:
                    section, _, _, sect_size, offset = r.unpack("16s16sIII", header)
                if name == "__TEXT" and section.rstrip(b"\0") == b"__text":
                    text.append(r.slice(offset, sect_size))
        elif command == 0x2:
            symoff, nsyms, stroff, strsize = r.unpack("IIII", at + 8)
            table, step = Reader(r.slice(stroff, strsize)), 16 if wide else 12
            for i in range(nsyms):
                strx, kind = r.unpack("IB", symoff + i * step)
                if strx and not kind & 0xe0:
                    names.add(table.text(strx))
        elif command == 0x1d:
            signature = code_signature(r, *r.unpack("II", at + 8))
        elif command == 0x80000028:
            entry = r.slice(r.unpack("Q", at + 8)[0], 4)
        at += size
    canary, fortified = symbols(names)
    if 0x80000034 in commands:
        binding = item(True, "LC_DYLD_CHAINED_FIXUPS: every symbol is bound when the program is loaded")
    elif 0x80000022 in commands or 0x22 in commands:
        lazy = r.unpack("10I", commands.get(0x80000022, commands.get(0x22, 0)) + 8)[7]
        binding = item(not lazy, "no lazy binding information" if not lazy else "%d bytes of lazy binding information" % lazy)
    else:
        binding = item(False, "no dynamic loader information")
    constant = segments.get("__DATA_CONST")
    zero = segments.get("__PAGEZERO")
    return {"format": "Mach-O", "architecture": architecture, "protections": {
        "pie": item(flags & 0x200000, "MH_PIE" if flags & 0x200000 else "MH_PIE is not set"),
        "stack_canary": canary,
        "fortified_calls": fortified,
        "nonexecutable_stack": item(not flags & 0x20000, "MH_ALLOW_STACK_EXECUTION is %sset" % ("" if flags & 0x20000 else "not ")),
        "branch_protection_code": code_marks(architecture, text, entry),
        "data_const": item(constant and constant[2] & 0x10, "__DATA_CONST is read-only after the loader fixes it up"
                           if constant and constant[2] & 0x10 else "no read-only __DATA_CONST segment"),
        "bind_at_load": binding,
    }, "information": {
        "page_zero": bool(zero and zero[1] == 0 and zero[0] >= (1 << 32 if wide else 4096)),
        "no_heap_execution_flag": bool(flags & 0x1000000),
        "stack_probe_symbol": "___chkstk_darwin" in names,
        "code_signature": signature,
    }}


def inspect(data):
    """One report per architecture: a universal Mach-O file holds several."""
    try:
        if data[:4] == b"\x7fELF":
            return [inspect_elf(data)]
        if data[:4] in (b"\xca\xfe\xba\xbe", b"\xca\xfe\xba\xbf"):
            r, wide = Reader(data, little=False), data[3] == 0xbf
            count = r.unpack("I", 4)[0]
            if not 0 < count <= 16:
                raise Unreadable("not a universal Mach-O file")
            reports = []
            for i in range(count):
                offset, size = r.unpack("QQ" if wide else "II", 8 + i * (32 if wide else 20) + 8)
                reports.append(inspect_macho(r.slice(offset, size)))
            return reports
        if data[:4] in (b"\xcf\xfa\xed\xfe", b"\xce\xfa\xed\xfe", b"\xfe\xed\xfa\xcf", b"\xfe\xed\xfa\xce"):
            return [inspect_macho(data)]
    except (struct.error, IndexError, ValueError, OverflowError) as error:
        raise Unreadable("malformed file: %s" % error) from None
    raise Unreadable("neither an ELF nor a Mach-O file")


def read(path):
    with open(path, "rb") as file:
        data = file.read(LIMIT + 1)
    if len(data) > LIMIT:
        raise Unreadable("larger than %d bytes" % LIMIT)
    return data


def reference(compiler, report, workdir):
    """Build the reference program once per protection and say what each build shows."""
    family = {"arm64": "arm", "arm64e": "arm", "aarch64": "arm", "x86_64": "x86", "i386": "x86"}.get(report["architecture"])
    source = Path(workdir, "reference.c")
    source.write_text(REFERENCE)
    verdicts, built = {}, {}
    for name in report["protections"]:
        options = OPTIONS[report["format"]].get(name)
        if isinstance(options, dict):
            options = options.get(family)
        if options is None:
            verdicts[name] = "no option for this target"
            continue
        key = " ".join(options)
        if key not in built:
            output = Path(workdir, "reference-%d" % len(built))
            command = shlex.split(compiler) + ["-O2", "-Werror", *options, str(source), "-o", str(output)]
            try:
                done = subprocess.run(command, stdin=subprocess.DEVNULL, capture_output=True, timeout=120)
            except (OSError, subprocess.TimeoutExpired) as error:
                raise Unreadable("cannot run the reference compiler: %s" % error) from None
            built[key] = None
            if done.returncode == 0:
                target = (report["format"], report["architecture"])
                reports = inspect(read(output))
                same = [other for other in reports if (other["format"], other["architecture"]) == target]
                if not same:
                    raise Unreadable("the reference compiler builds %s, the binary is %s; pass --cc with the options that select its target"
                                     % (" and ".join("%s %s" % (other["format"], other["architecture"]) for other in reports),
                                        " ".join(target)))
                built[key] = same[0]["protections"]
        if built[key] is None:
            verdicts[name] = "option rejected"
        else:
            verdicts[name] = "present" if built[key][name]["present"] else "absent"
    return verdicts


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("binary", help="the program to inspect")
    parser.add_argument("--cc", metavar="COMMAND", help="compiler, with any target options, that builds the reference program")
    arguments = parser.parse_args()
    result = {"binary": arguments.binary, "reference_compiler": arguments.cc}
    try:
        reports = inspect(read(arguments.binary))
        with tempfile.TemporaryDirectory(prefix="manwise-hardening-") as workdir:
            for report in reports:
                verdicts = reference(arguments.cc, report, workdir) if arguments.cc else {}
                report["missing"] = []
                for name, protection in report["protections"].items():
                    protection["reference"] = verdicts.get(name, "not built")
                    protection["required"] = name in FLOOR[report["format"]] or protection["reference"] == "present"
                    if protection["required"] and protection["present"] is False:
                        report["missing"].append(name)
    except (OSError, Unreadable) as error:
        result.update(result="error", error=str(error))
        print(json.dumps(result, indent=2))
        return 2
    result.update(reports[0] if len(reports) == 1 else {"format": "Mach-O universal", "architectures": reports})
    result["not_readable"] = NOT_READABLE
    result["result"] = "fail" if any(report["missing"] for report in reports) else "pass"
    print(json.dumps(result, indent=2))
    return 1 if result["result"] == "fail" else 0


if __name__ == "__main__":
    sys.exit(main())
