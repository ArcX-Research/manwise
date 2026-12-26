#!/usr/bin/env python3
"""Read every installed manual through Manwise and report what did not work.

Each manual file found on the manual path is read once by topic and section.
With --compare, a second binary reads the same manuals and the text digests
are compared, which shows whether a change altered what any manual says.
"""
import argparse
import collections
import concurrent.futures
import json
import os
from pathlib import Path
import platform
import re
import statistics
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parents[2]
ENVIRONMENT = {"PATH": "/usr/bin:/bin:/usr/sbin:/sbin", "LANG": "C", "LC_ALL": "C"}
COMPRESSED = (".gz", ".bz2", ".xz", ".zst", ".lzma", ".Z")
TOPIC = re.compile(r"^(\[|[A-Za-z0-9_][A-Za-z0-9_.+:-]{0,127})$")
SECTION = re.compile(r"^[0-9a-z][0-9A-Za-z_+.-]{0,15}$")


def manual_path(given):
    if given:
        return given.split(":")
    # The directories the server's viewer searches, not this shell's.
    found = subprocess.run(["manpath"], env=ENVIRONMENT, capture_output=True, text=True, stdin=subprocess.DEVNULL)
    return [d for d in found.stdout.strip().split(":") if d]


def installed(directories):
    """(topic, section) of each manual file, and the names that cannot be asked for."""
    pages, unaddressable = {}, []
    for directory in directories:
        root = Path(directory)
        if not root.is_dir():
            continue
        for sub in sorted(root.glob("man*")):
            if not sub.is_dir():
                continue
            for entry in sorted(sub.iterdir()):
                name = entry.name
                for suffix in COMPRESSED:
                    if name.endswith(suffix):
                        name = name[: -len(suffix)]
                        break
                topic, dot, section = name.rpartition(".")
                if not dot or not section.startswith(sub.name[3:4]) or not entry.exists() or entry.is_dir():
                    continue
                if not TOPIC.match(topic) or not SECTION.match(section):
                    unaddressable.append(str(entry))
                    continue
                pages.setdefault((topic, section), str(entry))
    return pages, unaddressable


def read(binary, options, topic, section):
    arguments = json.dumps({"topic": topic, "section": section, "limit": 1})
    begun = time.monotonic()
    try:
        done = subprocess.run([binary, "call", "read_manual", arguments, *options], capture_output=True, text=True,
                              stdin=subprocess.DEVNULL, timeout=60)
        result = json.loads(done.stdout)
    except (subprocess.TimeoutExpired, ValueError) as error:
        result = {"status": "error", "code": "no_answer:" + type(error).__name__}
    return result, (time.monotonic() - begun) * 1000


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--binary", default=str(ROOT / "build/manwise"))
    parser.add_argument("--compare", metavar="BINARY", help="another build to compare text digests with")
    parser.add_argument("--manpath", help="manual directories, colon-separated; default: the host's")
    parser.add_argument("--limit", type=int, default=0, help="read at most this many manuals, spread evenly")
    parser.add_argument("--jobs", type=int, default=min(6, os.cpu_count() or 2))
    args = parser.parse_args()

    options = ["--manpath", args.manpath] if args.manpath else []
    pages, unaddressable = installed(manual_path(args.manpath))
    chosen = sorted(pages)
    if args.limit and len(chosen) > args.limit:
        chosen = chosen[:: len(chosen) // args.limit][: args.limit]

    def one(page):
        topic, section = page
        result, elapsed = read(args.binary, options, topic, section)
        other = read(args.compare, options, topic, section)[0] if args.compare else None
        return page, result, elapsed, other

    outcomes, times, failures, different, trust = collections.Counter(), [], [], [], collections.Counter()
    filtered = collections.Counter()
    begun = time.monotonic()
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as pool:
        for (topic, section), result, elapsed, other in pool.map(one, chosen):
            name = f"{topic}({section})"
            code = "ok" if result.get("status") == "ok" else result.get("code", "unknown")
            outcomes[code] += 1
            times.append((elapsed, name))
            if code != "ok":
                failures.append({"manual": name, "file": pages[(topic, section)], "code": code})
            else:
                trust[result.get("source_trust", "unreported")] += 1
                for field in ("hidden_characters_removed", "unknown_characters_replaced"):
                    if result.get(field):
                        filtered[field] += 1
            if other is not None and (other.get("status"), other.get("text_sha256")) != (result.get("status"), result.get("text_sha256")):
                different.append({"manual": name, "this": result.get("text_sha256") or code,
                                  "other": other.get("text_sha256") or other.get("code", "unknown")})
    times.sort()
    milliseconds = [t for t, _ in times]
    report = {
        "host": f"{platform.system()} {platform.release()} {platform.machine()}",
        "binary": args.binary,
        "manuals_found": len(pages),
        "manuals_read": len(chosen),
        "names_that_cannot_be_requested": len(unaddressable),
        "outcomes": dict(outcomes),
        "source_trust": dict(trust),
        "manuals_with_filtered_characters": dict(filtered),
        "latency_ms": {"median": round(statistics.median(milliseconds), 1), "p95": round(milliseconds[int(len(milliseconds) * 0.95)], 1),
                       "max": round(milliseconds[-1], 1), "slowest": [name for _, name in times[-5:]]} if milliseconds else {},
        "seconds": round(time.monotonic() - begun, 1),
        "failures": failures[:50],
    }
    if args.compare:
        report["compared_with"] = args.compare
        report["different"] = len(different)
        report["differences"] = different[:50]
    if unaddressable:
        report["examples_that_cannot_be_requested"] = unaddressable[:10]
    json.dump(report, sys.stdout, indent=2)
    print()
    return 1 if failures or different else 0


if __name__ == "__main__":
    sys.exit(main())
