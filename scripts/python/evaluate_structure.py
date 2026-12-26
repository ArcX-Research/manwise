#!/usr/bin/env python3
"""Measure the option index of lookup_options against manual sources.

For every page in the given manual directories the reference is the set of
option names the page source marks as list terms, read from `mandoc -T tree`:

  mdoc    the Fl flags in the head of each .It list item
  man(7)  the option names that begin the head of a .TP, .TQ or .IP paragraph,
          or a one-line paragraph that an indented .RS block follows

The index is what the built `manwise call lookup_options` lists for the same
page through the system viewer. A page is skipped when the viewer serves
another file for that topic. Recall is the share of reference names that are
indexed; "in reference" is the share of indexed names that the reference
holds. The rest are options written with other macros, or noise: read the
sample. The reference follows the page source, so it is only as good as the
source's markup.

Standard library only; no network. Exit status is 0 unless a tool failed.
"""

import argparse
import concurrent.futures
import gzip
import json
import os
import re
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
TOPIC = re.compile(r"^[A-Za-z0-9_][A-Za-z0-9_.+:@-]{0,127}$")
SECTION = re.compile(r"^[1-9][A-Za-z0-9_]{0,15}$")
NODE = re.compile(r"^( *)(\S+) \((block|head|body|tail|elem)\)(.*)$")
TEXT = re.compile(r"^( *)(.*) \(text\) \*?(\d+):\d+\S*$")
FONT = "\0"  # Marks a change of font inside a term.
ALTERNATING = {"BI", "BR", "IB", "IR", "RB", "RI"}


def parse_tree(output):
    """Nodes of a mandoc tree as (depth, name, kind, source line); text has kind 'text'."""
    nodes = []
    for line in output.split("\n"):
        text = TEXT.match(line)
        if text:
            nodes.append((len(text.group(1)), text.group(2), "text", int(text.group(3))))
            continue
        node = NODE.match(line)
        if node:
            where = re.search(r"\*?(\d+):\d+", node.group(4))
            nodes.append((len(node.group(1)), node.group(2), node.group(3), int(where.group(1)) if where else 0))
    return nodes


def subtree(nodes, index):
    """The index after the last descendant of nodes[index]."""
    end = index + 1
    while end < len(nodes) and nodes[end][0] > nodes[index][0]:
        end += 1
    return end


def unescape(text):
    """Roff text as it prints, with font changes kept as marks."""
    text = text.replace("\x1e", "-")
    text = re.sub(r"\\f(\[[^\]]*\]|\(..|.)", FONT, text)
    text = re.sub(r"\\s[-+]?\d+|\\[|^&,/:%0]|\\\*\(..|\\\*.", "", text)
    for escape, shown in (("\\-", "-"), ("\\(hy", "-"), ("\\(en", "-"), ("\\(em", "-"), ("\\ ", " "), ("\\~", " "),
                          ("\\e", "\\"), ("\\(aq", "'"), ("\\(dq", '"'), ("\\(lq", '"'), ("\\(rq", '"'),
                          ("\\(ha", "^"), ("\\(ti", "~"), ("\\(bu", "*"), ("\\(rs", "\\"), ("\\(co", "(c)")):
        text = text.replace(escape, shown)
    text = re.sub(r"\\\[[^\]]*\]|\\\(..", "?", text)
    return text


def normalised(names):
    """Reference names as an index can hold them, and how many were left out.

    --binary-files=, -d, and -x. carry syntax after the name; -o,--output and
    -h|--help are two names; -[no]verify is a name and its negation; the # of
    -T# stands for a number written after -T. A lone - or -- is the end of
    options or standard input, not an option, and is compared on neither
    side. What still holds a bracket or a space is not a name.
    """
    kept, dropped = set(), 0
    for name in names:
        name = re.sub(r"(?<=[A-Za-z0-9])\.$", "", name.split("=", 1)[0].rstrip(":,;"))
        if re.match(r"^-[A-Za-z0-9]+#$", name):
            name = name[:-1]
        pieces = re.split(r"[,|/](?=--?[A-Za-z])", name) if name[:1] == "-" else [name]
        for piece in pieces:
            negated = re.match(r"^(--?)\[(no-?)\](.+)$", piece)
            if negated:
                pieces = [negated.group(1) + negated.group(3), negated.group(1) + negated.group(2) + negated.group(3)]
                kept.update(p for p in pieces if not re.search(r"[\\\[\]()<>{} ]", p))
            elif not piece.strip("-+"):
                continue
            elif re.search(r"[\\\[\]()<>{} ]", piece):
                dropped += 1
            else:
                kept.add(piece)
    return kept, dropped


def mdoc_reference(nodes):
    """Flags named in the heads of list items."""
    names = set()
    index = 0
    while index < len(nodes):
        depth, name, kind, _ = nodes[index]
        if name != "It" or kind != "head":
            index += 1
            continue
        end = subtree(nodes, index)
        dashes = ""
        at = index + 1
        while at < end:
            if nodes[at][1] == "Fl" and nodes[at][2] == "elem":
                words = [n[1] for n in nodes[at + 1:subtree(nodes, at)] if n[2] == "text" and n[0] == nodes[at][0] + 4]
                if not words:
                    dashes += "-"  # .Fl Fl long prints --long
                for word in words:
                    word = unescape(word).replace(FONT, "")
                    if word in ("|", ","):
                        continue
                    names.add("-" + dashes + word)
                    dashes = ""
                at = subtree(nodes, at)
            else:
                at += 1
        if dashes:
            names.add(dashes)
        index = end
    return names


def head_text(nodes, start, end, skip_line):
    """The text of a head: macro arguments joined the way the fonts alternate."""
    parts = []
    at = start
    while at < end:
        depth, name, kind, line = nodes[at]
        if kind == "text":
            if line != skip_line:
                parts.append(unescape(name))
            at += 1
        elif kind == "elem":
            stop = subtree(nodes, at)
            words = [unescape(n[1]) for n in nodes[at + 1:stop] if n[2] == "text"]
            if name in ALTERNATING:
                parts.append(FONT + FONT.join(words) + FONT)
            elif words:
                parts.append(FONT + " ".join(words) + FONT)
            at = stop
        else:
            at += 1
    return re.sub(r"[ \t]+", " ", " ".join(parts)).strip()


def man_heads(nodes):
    heads = []
    index = 0
    while index < len(nodes):
        depth, name, kind, line = nodes[index]
        end = subtree(nodes, index)
        if name in ("TP", "TQ") and kind == "head":
            heads.append(head_text(nodes, index + 1, end, line))
        elif name == "IP" and kind == "head":
            # .IP tag width: the tag is the first argument.
            words = [unescape(n[1]) for n in nodes[index + 1:end] if n[2] == "text" and n[3] == line]
            if words:
                heads.append(words[0].strip())
        elif name == "PP" and kind == "body":
            # A one-line paragraph followed by an indented block, as docbook and asciidoc write a term.
            children = [n for n in nodes[index + 1:end] if n[0] == depth + 4]
            if len(children) == 1 and children[0][2] == "text" and end < len(nodes) and nodes[end][1] == "RS" and nodes[end][2] == "block":
                heads.append(unescape(children[0][1]).strip())
            index += 1
            continue
        elif (kind == "text" and index + 1 < len(nodes) and nodes[index + 1][1:3] == ("RS", "block") and nodes[index + 1][0] == depth
              and not (index and nodes[index - 1][2] == "text" and nodes[index - 1][0] == depth)):
            # The same after .sp, without a paragraph macro, as asciidoctor writes it.
            heads.append(unescape(name).strip())
        index = end if kind == "head" and name in ("TP", "TQ", "IP") else index + 1
    return heads


OPTION = re.compile(r"^(--?|\+)[A-Za-z0-9?#@%:!^_.,]|^--?\[no-?\]|^\[[-+|]{1,3}\][A-Za-z]|^--?(?=$| )")


def option_names(head):
    """Option names that a term names, from its printed text."""
    plain = head.replace(FONT, "")
    if not OPTION.match(plain):
        return set()
    names = []
    depth = 0
    for token in re.split(r"( +)", head):
        bare = token.replace(FONT, "")
        opens = sum(bare.count(c) for c in "[<{(") - sum(bare.count(c) for c in "]>})")
        inside = depth > 0
        depth = max(0, depth + opens)
        if inside or not bare.strip() or not OPTION.match(bare):
            continue
        sign = re.match(r"^\[([-+|]{1,3})\](.+)$", bare)
        if sign:
            rest = re.split(r"[=\[<({,:;]", sign.group(2))[0]
            names.extend(c + rest for c in sign.group(1) if c != "|")
            continue
        negated = re.match(r"^(--?)\[no-?\](.+)$", bare)
        if negated:
            rest = re.split(r"[=\[<({,:;]", negated.group(2))[0]
            names.extend([negated.group(1) + rest, negated.group(1) + "no-" + rest])
            continue
        # A font change after the name starts an attached argument: -Idir.
        marked = token.strip(FONT)
        cut = marked.find(FONT)
        dashes = len(bare) - len(bare.lstrip("-+"))
        if cut > dashes and len(marked.replace(FONT, "")) > cut:
            bare = marked[:cut]
        name = re.split(r"[=\[<({]", bare)[0] if len(bare) > dashes + 1 else bare
        name = re.sub(r"(?<=[^-+])[,:;.]+$", "", name)
        if name:
            names.append(name)
    # -0 ... -9 stands for every digit between.
    if re.search(r"-\d ?(\.\.\.?|\u2026) ?-\d", plain):
        digits = sorted(n for n in names if re.match(r"^-\d$", n))
        if len(digits) == 2:
            names.extend("-%d" % d for d in range(int(digits[0][1]) + 1, int(digits[1][1])))
    return set(names)


def reference(output):
    """('mdoc' | 'man' | None, option names, names left out) for one page's mandoc tree."""
    nodes = parse_tree(output)
    if any(n[1] == "Sh" and n[2] == "block" for n in nodes):
        return ("mdoc",) + normalised(mdoc_reference(nodes))
    if any(n[1] == "SH" and n[2] == "block" for n in nodes):
        names = set()
        for head in man_heads(nodes):
            names |= option_names(head)
        return ("man",) + normalised(names)
    return None, set(), 0


def read_source(path):
    with open(path, "rb") as stream:
        data = stream.read(16 << 20)
    return gzip.decompress(data) if data[:2] == b"\x1f\x8b" else data


def tree_of(mandoc, path):
    data = read_source(path)
    # A page that only includes another one is measured under the other's name.
    for line in data.split(b"\n")[:40]:
        if line.startswith(b".so "):
            return None
        if line.strip() and not line.startswith((b'.\\"', b"'\\\"", b"...")):
            break
    done = subprocess.run([mandoc, "-T", "tree"], input=data, capture_output=True, timeout=60)
    return done.stdout.decode("utf-8", "replace")


def indexed(binary, manpath, topic, section, timeout):
    """(source, option names, others, truncated) from the listing mode of lookup_options."""
    names, others, truncated, source, start = set(), 0, False, None, 1
    for _ in range(400):
        arguments = {"topic": topic, "section": section, "start_line": start, "limit": 200}
        command = [binary, "call", "lookup_options", json.dumps(arguments), "--timeout-ms", "10000"]
        for directory in manpath:
            command += ["--manpath", directory]
        done = subprocess.run(command, capture_output=True, timeout=timeout)
        if done.returncode not in (0, 1):
            raise RuntimeError("manwise exited with %d: %s" % (done.returncode, done.stderr.decode("utf-8", "replace")[:200]))
        result = json.loads(done.stdout)
        if done.returncode == 1:
            return None, result.get("error", {}).get("code", "error"), 0, False
        source = result.get("source")
        truncated = truncated or bool(result.get("index_truncated"))
        for entry in result.get("terms", []):
            options = [n for n in entry.get("names", []) if n[:1] in "-+" and n.strip("-+")]
            names.update(options)
            others += 0 if options else 1
        start = result.get("next_start_line")
        if not start:
            break
    return source, names, others, truncated


def looked_up(binary, manpath, topic, section, names, timeout):
    """How many of these names a lookup finds at each level."""
    levels = {}
    names = [n for n in names if 0 < len(n.encode("utf-8")) <= 128 and not re.search(r"[\x00-\x1f\x7f-\x9f]", n)]
    for first in range(0, len(names), 16):
        arguments = {"topic": topic, "section": section, "names": names[first:first + 16], "limit": 1}
        command = [binary, "call", "lookup_options", json.dumps(arguments), "--timeout-ms", "10000"]
        for directory in manpath:
            command += ["--manpath", directory]
        done = subprocess.run(command, capture_output=True, timeout=timeout)
        if done.returncode != 0:
            raise RuntimeError("manwise could not look up names in %s(%s)" % (topic, section))
        for entry in json.loads(done.stdout).get("results", []):
            levels[entry["found"]] = levels.get(entry["found"], 0) + 1
    return levels


def pages(directory):
    found = []
    try:
        entries = sorted(os.listdir(directory))
    except OSError:
        return found
    for entry in entries:
        path = os.path.join(directory, entry)
        name = entry[:-3] if entry.endswith(".gz") else entry
        topic, dot, section = name.rpartition(".")
        if dot and TOPIC.match(topic) and SECTION.match(section) and os.path.isfile(path):
            found.append((path, topic, section))
    return found


def measure(job):
    binary, mandoc, path, topic, section, timeout = job
    try:
        tree = tree_of(mandoc, path)
        if tree is None:
            return path, "skipped: includes another page", None
        kind, wanted, _ = reference(tree)
        if kind is None:
            return path, "skipped: not mdoc or man(7)", None
        manpath = [os.path.dirname(os.path.dirname(os.path.realpath(path)))]
        source, names, others, truncated = indexed(binary, manpath, topic, section, timeout)
        if source is None:
            return path, "skipped: " + str(names), None
        if os.path.realpath(source) != os.path.realpath(path):
            return path, "skipped: the viewer serves " + source, None
        levels = looked_up(binary, manpath, topic, section, sorted(wanted - names), timeout)
        return path, None, (kind, wanted, names, others, truncated, levels)
    except (OSError, ValueError, subprocess.TimeoutExpired, RuntimeError) as error:
        return path, "failed: %s" % error, None


def report(label, rows, sample):
    wanted = sum(len(r[1]) for r in rows)
    found = sum(len(r[2]) for r in rows)
    hit = sum(len(r[1] & r[2]) for r in rows)
    full = sum(1 for r in rows if r[1] and r[1] <= r[2])
    with_options = sum(1 for r in rows if r[1])
    print("%s: %d pages, %d with reference options" % (label, len(rows), with_options))
    if not rows:
        return
    print("  recall        %6.2f%%  (%d of %d reference names indexed)" % (100.0 * hit / wanted if wanted else 100.0, hit, wanted))
    print("  in reference  %6.2f%%  (%d of %d indexed option names)" % (100.0 * hit / found if found else 100.0, hit, found))
    print("  fully recalled %d of %d pages with reference options" % (full, with_options))
    print("  other terms indexed: %d; pages with a truncated index: %d" % (sum(r[3] for r in rows), sum(1 for r in rows if r[4])))
    levels = {}
    for r in rows:
        for level, count in r[5].items():
            levels[level] = levels.get(level, 0) + count
    print("  a lookup of the names not indexed as terms finds: %s" % (", ".join("%d %s" % (levels[k], k) for k in sorted(levels)) or "none"))
    misses = [(r[6], n) for r in rows for n in sorted(r[1] - r[2])]
    extras = [(r[6], n) for r in rows for n in sorted(r[2] - r[1])]
    for title, items in (("misses", misses), ("extras", extras)):
        step = max(1, len(items) // sample) if sample else 1
        shown = items[::step][:sample]
        print("  %s (%d of %d): %s" % (title, len(shown), len(items), "  ".join("%s:%s" % (os.path.basename(p), n) for p, n in shown)))


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("directories", nargs="*", help="manual section directories such as /usr/share/man/man1")
    parser.add_argument("--binary", default=os.path.join(ROOT, "build", "manwise"))
    parser.add_argument("--mandoc", default=shutil.which("mandoc"))
    parser.add_argument("--limit", type=int, default=0, help="measure at most this many pages per directory")
    parser.add_argument("--sample", type=int, default=20, help="misses and extras to print per group")
    parser.add_argument("--jobs", type=int, default=os.cpu_count() or 2)
    parser.add_argument("--timeout", type=float, default=30.0, help="seconds allowed for one page")
    parser.add_argument("--details", help="write every miss and extra to this file as JSON")
    args = parser.parse_args()
    if not args.mandoc:
        print("mandoc is not installed: there is no reference to measure against", file=sys.stderr)
        return 0
    if not os.access(args.binary, os.X_OK):
        print("build the server first (make): %s is missing" % args.binary, file=sys.stderr)
        return 2
    directories = args.directories
    if not directories:
        listed = subprocess.run(["man", "-w"], capture_output=True, text=True).stdout.strip() or subprocess.run(
            ["manpath"], capture_output=True, text=True).stdout.strip()
        directories = [os.path.join(d, s) for d in listed.split(":") if d for s in ("man1", "man8")]
        directories = [d for d in directories if os.path.isdir(d)]
    failed = 0
    details = {}
    for directory in directories:
        seen, jobs = set(), []
        for path, topic, section in pages(directory):
            try:
                status = os.stat(path)
            except OSError:
                continue
            if (status.st_dev, status.st_ino) in seen:
                continue  # Another name for a page already measured.
            seen.add((status.st_dev, status.st_ino))
            jobs.append((args.binary, args.mandoc, path, topic, section, args.timeout))
            if args.limit and len(jobs) >= args.limit:
                break
        rows = {"mdoc": [], "man": []}
        skipped = {}
        with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, args.jobs)) as pool:
            for path, problem, row in pool.map(measure, jobs):
                if problem:
                    reason = problem.split(":")[0]
                    skipped[reason] = skipped.get(reason, 0) + 1
                    if reason == "failed":
                        failed += 1
                        print("  %s: %s" % (path, problem), file=sys.stderr)
                    continue
                rows[row[0]].append(row + (path,))
                details[path] = {"kind": row[0], "misses": sorted(row[1] - row[2]), "extras": sorted(row[2] - row[1])}
        print("%s: %d pages measured, %s" % (directory, len(rows["mdoc"]) + len(rows["man"]),
                                             ", ".join("%d %s" % (n, r) for r, n in sorted(skipped.items())) or "none skipped"))
        report("  mdoc", rows["mdoc"], args.sample)
        report("  man(7)", rows["man"], args.sample)
    if args.details:
        with open(args.details, "w", encoding="utf-8") as stream:
            json.dump(details, stream, indent=1, sort_keys=True)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
