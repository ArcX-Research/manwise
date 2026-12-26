"""Compare check_command with hand-labelled macOS 26 manuals.

Run from the repository root after make. This measures agreement with a
specific manual collection. Other versions and Linux can legitimately differ.
The commands below are text sent to the stdio server. They never run.
Exit 1 for any unexpected not_found claim against these labels. Misses,
abstentions and omissions remain visible and do not trigger that exit.
"""
import argparse
from collections import Counter
from pathlib import Path
import platform
from statistics import median
import sys
from time import perf_counter
from typing import NamedTuple, Optional

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tests/python"))
from harness import Session

STATUS = {"!": "not_found", "?": "not_checked", "~": "mentioned", "+": "listed"}


class Row(NamedTuple):
    program: str
    topic: Optional[str]
    status: str
    options: list


def manual(program, labels="", *, topic=None):
    """One command, with an optional subcommand page and per-option page overrides."""
    topic = topic or program
    options = []
    for label in labels.split():
        page, _, spelling = label.rpartition(":")
        prefix = spelling[0]
        status = STATUS.get(prefix, "documented")
        options.append((page or topic, spelling[1:] if prefix in STATUS else spelling, status))
    return Row(program, topic, "checked", options)


def missing(program):
    return Row(program, None, "no_manual", [])


# Each expected command has its own row, even when it has no options.
# Labels use the spelling after separating clusters and attached arguments.
# ! absent, ? uncertain, ~ mentioned only, + synopsis only, otherwise defined.
# A topic before a colon identifies an option on a parent page, e.g. git:-C.
CASES = [
    (r"grep -P 'a\d' f", [manual("grep", "!-P")]),
    ("sed -i 's/a/b/' f", [manual("sed", "-i")]),
    ("tar -xzf a.tgz --wildcards '*.c'", [manual("tar", "-x -z -f !--wildcards")]),
    ("rsync -a --info=progress2 s/ d/", [manual("rsync", "-a !--info")]),
    ("git -C repo commit --amend --no-hooks", [manual("git", "git:-C --amend !--no-hooks", topic="git-commit")]),
    (r"find . -name '*.c' -printf '%p\n'", [manual("find", "-name !-printf")]),
    ("timeout 5 curl -m 3 https://example.com", [missing("timeout"), manual("curl", "-m")]),
    ("sudo -u www ls -la /var", [manual("sudo", "-u"), manual("ls", "-l -a")]),
    ("FOO=1 ls --colour", [manual("ls", "!--colour")]),
    ("cat f | grep -c x | sort -V", [manual("cat"), manual("grep", "-c"), manual("sort", "-V")]),
    ("ls $FLAGS", [manual("ls", "?$FLAGS")]),
    ('for f in *; do rm -rf "$f"; done', [manual("rm", "-r -f ?$f")]),
    ("ps aux", [manual("ps")]),
    ("clang -Wall -O2 -std=c11 a.c", [manual("clang", "!-Wall -O2 -std")]),
    ("awk -v x=1 -F, '{print $1}' f", [manual("awk", "+-v +-F")]),
    ("openssl x509 -in c.pem -noout -sha256", [manual("openssl", "-in -noout !-sha256", topic="openssl-x509")]),
    ("gh pr create --draft --yes", [manual("gh", "--draft !--yes", topic="gh-pr-create")]),
    (r"xargs -d '\n' -r cmd", [manual("xargs", "~-d -r")]),
    ("ip addr show", [missing("ip")]),
    ("ls -lth", [manual("ls", "-l -t -h")]),
    ("ls -A --color=auto", [manual("ls", "-A --color")]),
    ("cat -nv file", [manual("cat", "-n -v")]),
    ("cat -bs file.txt", [manual("cat", "-b -s")]),
    ("cp -Rpv source target", [manual("cp", "-R -p -v")]),
    ("cp -i a b", [manual("cp", "-i")]),
    ("mv -n a b", [manual("mv", "-n")]),
    ("rm -i file", [manual("rm", "-i")]),
    ("pwd -P", [manual("pwd", "-P")]),
    ("du -sh home", [manual("du", "-s -h")]),
    ("du -d 2 home", [manual("du", "-d")]),
    ("df -hi", [manual("df", "-h -i")]),
    ("df -k /", [manual("df", "-k")]),
    ("sort -nru file", [manual("sort", "-n -r -u")]),
    ("sort -t , -k 2 data.csv", [manual("sort", "-t -k")]),
    ("head -n 4 file", [manual("head", "-n")]),
    ("head -c 40 file", [manual("head", "-c")]),
    ("tail -f -n 5 log", [manual("tail", "-f -n")]),
    ("cut -d: -f1 records", [manual("cut", "-d -f")]),
    ("wc -lwc records", [manual("wc", "-l -w -c")]),
    ("uniq -cd file", [manual("uniq", "-c -d")]),
    ("grep -Ein 'error|warn' log", [manual("grep", "-E -i -n")]),
    ("grep -vqF specific log", [manual("grep", "-v -q -F")]),
    ("sed -nE '/file/p' in", [manual("sed", "-n -E")]),
    ("find . -type f -print0", [manual("find", "-type -print0")]),
    ("tar -czf out.tar.gz source", [manual("tar", "-c -z -f")]),
    ("tar -tf out.tar", [manual("tar", "-t -f")]),
    ("curl --max-time 10 --connect-timeout 2 https://example.org", [manual("curl", "--max-time --connect-timeout")]),
    ('curl -s -o "$file" --retry 4 https://example.org', [manual("curl", "-s -o --retry")]),
    ("curl --silent --location https://example.org", [manual("curl", "--silent --location")]),
    ("git log --oneline --graph", [manual("git", "--oneline --graph", topic="git-log")]),
    ("git -C repo status --short --branch", [manual("git", "git:-C --short --branch", topic="git-status")]),
    ("git commit --amend --no-verify", [manual("git", "--amend --no-verify", topic="git-commit")]),
    ("man -k printf", [manual("man", "-k")]),
    ("man -w grep", [manual("man", "-w")]),
    ("ssh -vp22 -i key host", [manual("ssh", "-v -p -i")]),
    ("rsync -av source target", [manual("rsync", "-a -v")]),
    ("mkdir -p -m 755 tmp/work", [manual("mkdir", "-p -m")]),
    ("chmod -R 755 project", [manual("chmod", "-R")]),
    ("file -bL file", [manual("file", "-b -L")]),
    ("xargs -0 -n 4 ls -l", [manual("xargs", "-0 -n"), manual("ls", "-l")]),
    ("env -i -u HOME uname -a", [manual("env", "-i -u"), manual("uname", "-a")]),
    ("sudo -u user uname -s", [manual("sudo", "-u"), manual("uname", "-s")]),
    ("tr -ds a b", [manual("tr", "+-ds")]),  # The synopsis literally lists -ds as a unit.
    ("less -R file", [manual("less", "-R")]),
    ("tee -a log", [manual("tee", "-a")]),
    ("diff -ur first second", [manual("diff", "-u -r")]),
    ('git "commit" --amend -m x', [manual("git", "?--amend ?-m")]),
    ("git commit --help", [manual("git", "?--help", topic="git-commit")]),
    ("git reflog show --date=iso", [manual("git", "?--date", topic="git-reflog")]),
    ("git $sub --amend", [manual("git", "?$sub ?--amend")]),
    # Repeated names on two pages, on opposite sides of a pipe, and on the same page.
    ("git -C repo commit -C HEAD", [manual("git", "git:-C -C", topic="git-commit")]),
    ("ls -P . | grep -P text", [manual("ls", "-P"), manual("grep", "!-P")]),
    ("curl --max-time 1 --max-time 2 https://example.org", [manual("curl", "--max-time --max-time")]),
]


def check(server, command):
    data = server.tool("check_command", command=command)["structuredContent"]
    if data["status"] != "ok":
        raise RuntimeError((command, data))
    return data


def occurrences(rows):
    """Keep repeated spellings distinct without shifting scores for unrelated omissions."""
    result = {}
    for index, row in enumerate(rows):
        seen = Counter()
        for page, name, status in row.options:
            seen[name] += 1
            result[index, row.program, page, name, seen[name]] = status
    return result


def evaluate(server, command, expected, counts):
    data = check(server, command)
    actual = [Row(row["program"], row.get("topic"), row["status"],
                  [(v.get("topic"), v["option"], v["status"]) for v in row["options"]])
              for row in data["commands"]]
    reference = occurrences(expected)
    observed = occurrences(actual)
    wanted = {key for key, status in reference.items() if status == "not_found"}
    found = {key for key, status in observed.items() if status == "not_found"}
    counts["lines"] += 1
    counts["expected"] += len(reference)
    counts["observed"] += len(observed)
    counts["abstentions"] += sum(status == "not_checked" for status in observed.values())
    counts["unanalysed_spans"] += len(data["not_analysed"])
    counts["no_manual"] += sum(row.status == "no_manual" for row in actual)
    counts["expected_absences"] += len(wanted)
    counts["matched_absences"] += len(wanted & found)
    counts["false_not_found"] += len(found - wanted)
    counts["missed_not_found"] += len(wanted - found)
    counts["omitted_options"] += len(reference.keys() - observed.keys())
    counts["unexpected_options"] += len(observed.keys() - reference.keys())
    if expected != actual:
        counts["different_lines"] += 1
        print(f"{command}\n  reference {expected}\n  observed  {actual}")


def latency(binary, repeats):
    for command in ("ls -la", "cat f | grep -c x | sort -V", "git -C repo commit --amend"):
        cold, warm = [], []
        for _ in range(repeats):
            with Session(binary=binary) as s:
                for times in (cold, warm):
                    start = perf_counter()
                    data = check(s, command)
                    times.append((perf_counter() - start) * 1000)
                    if any(row["status"] != "checked" for row in data["commands"]):
                        raise RuntimeError(f"Missing reference manual for {command}")
        print(f"{command} | median over {repeats} sessions | cold {median(cold):.2f} ms | cached {median(warm):.2f} ms")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=ROOT / "build/manwise")
    parser.add_argument("--brew-manpath", type=Path, default=Path("/opt/homebrew/share/man"))
    parser.add_argument("--latency", type=int, default=0, help="also time each workload in this many fresh sessions")
    args = parser.parse_args(argv)
    binary = args.binary.resolve()
    if len({line for line, _ in CASES}) != len(CASES):
        raise RuntimeError("Duplicate command line")
    print(platform.system(), platform.release(), platform.machine(), platform.mac_ver()[0])
    counts = Counter(dict(false_not_found=0, missed_not_found=0))
    with Session(binary=binary) as server:
        for command, labels in CASES:
            if command.startswith(("gh ", "openssl ")):
                if not args.brew_manpath.is_dir():
                    counts["skipped_lines"] += 1
                    print("Skipped, Homebrew manuals unavailable:", command)
                    continue
                with Session(binary=binary, args=["--manpath", str(args.brew_manpath.resolve())]) as brew:
                    evaluate(brew, command, labels, counts)
            else:
                evaluate(server, command, labels, counts)
    print(dict(counts))
    if counts["false_not_found"]:
        print(f"Evaluation failed with {counts['false_not_found']} unexpected not_found results. "
              "Check the affected manual editions and labels.", file=sys.stderr)
        return 1
    if args.latency > 0:
        latency(binary, args.latency)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
