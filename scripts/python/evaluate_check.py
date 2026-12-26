"""Compare check_command with hand-labelled macOS 26 manuals.

Run from the repository root after make. This measures agreement with a
specific manual collection. Other versions and Linux can legitimately differ.
The commands below are text sent to the stdio server. They never run.
"""
import argparse
from collections import Counter
from pathlib import Path
import platform
from statistics import median
import sys
from time import perf_counter

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tests/python"))
from harness import Session

# The expected spelling is the option name in the manual, after separating
# clusters and attached arguments. No prefix means a term with a description.
# ! absent from the manual, ? runtime word or uncertain subcommand, ~ mentioned only, + synopsis only.
# The first 19 examples cover host differences, wrappers and subcommands.
# The remaining examples use the printed terms of macOS, Xcode and curl.
CASES = [
    (r"grep -P 'a\d' f", "!-P"),
    ("sed -i 's/a/b/' f", "-i"),
    ("tar -xzf a.tgz --wildcards '*.c'", "-x -z -f !--wildcards"),
    ("rsync -a --info=progress2 s/ d/", "-a !--info"),
    ("git -C repo commit --amend --no-hooks", "-C --amend !--no-hooks"),
    (r"find . -name '*.c' -printf '%p\n'", "-name !-printf"),
    ("timeout 5 curl -m 3 https://example.com", "-m"),
    ("sudo -u www ls -la /var", "-u -l -a"),
    ("FOO=1 ls --colour", "!--colour"),
    ("cat f | grep -c x | sort -V", "-c -V"),
    ("ls $FLAGS", "?$FLAGS"),
    ('for f in *; do rm -rf "$f"; done', "-r -f ?$f"),
    ("ps aux", ""),
    ("clang -Wall -O2 -std=c11 a.c", "!-Wall -O2 -std"),
    ("awk -v x=1 -F, '{print $1}' f", "+-v +-F"),
    ("openssl x509 -in c.pem -noout -sha256", "-in -noout !-sha256"),
    ("gh pr create --draft --yes", "--draft !--yes"),
    (r"xargs -d '\n' -r cmd", "~-d -r"),
    ("ip addr show", ""),
    ("ls -lth", "-l -t -h"),
    ("ls -A --color=auto", "-A --color"),
    ("cat -nv file", "-n -v"),
    ("cat -bs file.txt", "-b -s"),
    ("cp -Rpv source target", "-R -p -v"),
    ("cp -i a b", "-i"),
    ("mv -n a b", "-n"),
    ("rm -i file", "-i"),
    ("pwd -P", "-P"),
    ("du -sh home", "-s -h"),
    ("du -d 2 home", "-d"),
    ("df -hi", "-h -i"),
    ("df -k /", "-k"),
    ("sort -nru file", "-n -r -u"),
    ("sort -t , -k 2 data.csv", "-t -k"),
    ("head -n 4 file", "-n"),
    ("head -c 40 file", "-c"),
    ("tail -f -n 5 log", "-f -n"),
    ("cut -d: -f1 records", "-d -f"),
    ("wc -lwc records", "-l -w -c"),
    ("uniq -cd file", "-c -d"),
    ("grep -Ein 'error|warn' log", "-E -i -n"),
    ("grep -vqF specific log", "-v -q -F"),
    ("sed -nE '/file/p' in", "-n -E"),
    ("find . -type f -print0", "-type -print0"),
    ("tar -czf out.tar.gz source", "-c -z -f"),
    ("tar -tf out.tar", "-t -f"),
    ("curl --max-time 10 --connect-timeout 2 https://example.org", "--max-time --connect-timeout"),
    ('curl -s -o "$file" --retry 4 https://example.org', "-s -o --retry"),
    ("curl --silent --location https://example.org", "--silent --location"),
    ("git log --oneline --graph", "--oneline --graph"),
    ("git -C repo status --short --branch", "-C --short --branch"),
    ("git commit --amend --no-verify", "--amend --no-verify"),
    ("man -k printf", "-k"),
    ("man -w grep", "-w"),
    ("ssh -vp22 -i key host", "-v -p -i"),
    ("rsync -av source target", "-a -v"),
    ("mkdir -p -m 755 tmp/work", "-p -m"),
    ("chmod -R 755 project", "-R"),
    ("file -bL file", "-b -L"),
    ("xargs -0 -n 4 ls -l", "-0 -n -l"),
    ("env -i -u HOME uname -a", "-i -u -a"),
    ("sudo -u user uname -s", "-u -s"),
    ("tr -ds a b", "+-ds"),  # The synopsis literally lists -ds as a unit.
    ("less -R file", "-R"),
    ("tee -a log", "-a"),
    ("diff -ur first second", "-u -r"),
    ('git "commit" --amend -m x', "?--amend ?-m"),
    ("git commit --help", "?--help"),
    ("git reflog show --date=iso", "?--date"),
    ("git $sub --amend", "?$sub ?--amend"),
]
STATUS = {"!": "not_found", "?": "not_checked", "~": "mentioned", "+": "listed"}


def expect(label):
    return (label[1:], STATUS[label[0]]) if label[0] in STATUS else (label, "documented")


def check(server, command):
    data = server.tool("check_command", command=command)["structuredContent"]
    if data["status"] != "ok":
        raise RuntimeError((command, data))
    return data


def evaluate(server, command, labels, counts):
    data = check(server, command)
    expected = [expect(label) for label in labels.split()]
    actual = [(v["option"], v["status"]) for row in data["commands"] for v in row["options"]]
    counts["lines"] += 1
    counts["expected"] += len(expected)
    counts["abstentions"] += sum(status == "not_checked" for _, status in actual)
    counts["unanalysed_spans"] += len(data["not_analysed"])
    counts["no_manual"] += sum(row["status"] == "no_manual" for row in data["commands"])
    wanted = Counter(name for name, status in expected if status == "not_found")
    found = Counter(name for name, status in actual if status == "not_found")
    counts["expected_absences"] += sum(wanted.values())
    counts["false_not_found"] += sum((found - wanted).values())
    counts["missed_not_found"] += sum((wanted - found).values())
    counts["omitted_options"] += sum((Counter(k for k, _ in expected) - Counter(k for k, _ in actual)).values())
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


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=ROOT / "build/manwise")
    parser.add_argument("--brew-manpath", type=Path, default=Path("/opt/homebrew/share/man"))
    parser.add_argument("--latency", type=int, default=0, help="also time each workload in this many fresh sessions")
    args = parser.parse_args()
    binary = args.binary.resolve()
    if len({line for line, _ in CASES}) != len(CASES):
        raise RuntimeError("Duplicate command line")
    print(platform.system(), platform.release(), platform.machine(), platform.mac_ver()[0])
    counts = Counter(dict(false_not_found=0, missed_not_found=0))
    with Session(binary=binary) as server:
        for command, labels in CASES:
            if command.startswith(("gh ", "openssl ")):
                if not args.brew_manpath.is_dir():
                    print("Skipped, Homebrew manuals unavailable:", command)
                    continue
                with Session(binary=binary, args=["--manpath", str(args.brew_manpath.resolve())]) as brew:
                    evaluate(brew, command, labels, counts)
            else:
                evaluate(server, command, labels, counts)
    print(dict(counts))
    if args.latency > 0:
        latency(binary, args.latency)


if __name__ == "__main__":
    main()
