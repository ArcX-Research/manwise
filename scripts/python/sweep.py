#!/usr/bin/env python3
"""Read every installed manual through Manwise and report what did not work.

Each distinct topic and section pair on the manual path is requested once.
With --compare, a second binary reads the same manuals and the text digests
are compared, which shows whether a change altered what any manual says.
"""
import argparse
import collections
import concurrent.futures
import contextlib
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import statistics
import subprocess
import sys
import threading
import time

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tests/python"))
from harness import Session  # noqa: E402

ENVIRONMENT = {"PATH": "/usr/bin:/bin:/usr/sbin:/sbin", "LANG": "C", "LC_ALL": "C"}
COMPRESSED = (".gz", ".bz2", ".xz", ".zst", ".lz", ".lzma", ".Z")
TOPIC = re.compile(r"\[|[A-Za-z0-9_][A-Za-z0-9_.+:-]{0,127}")
SECTION = re.compile(r"[0-9nl][0-9A-Za-z]{0,15}|[po]|tcl")
DIRECTORY = re.compile(r"man(?:[0-9][0-9A-Za-z]{0,15}|[nlpo]|tcl)")


def manual_path(given):
    if given:
        return given.split(":")
    # The directories the server's viewer searches, not this shell's.
    found = subprocess.run(["manpath"], env=ENVIRONMENT, capture_output=True, text=True,
                           stdin=subprocess.DEVNULL, timeout=10, check=True)
    return [d for d in found.stdout.strip().split(":") if d]


def installed(directories):
    """(topic, section) of each manual file, and the names that cannot be asked for."""
    pages, unaddressable = {}, []
    for directory in directories:
        root = Path(directory)
        if not root.is_dir():
            continue
        for sub in sorted(root.glob("man*")):
            if not DIRECTORY.fullmatch(sub.name) or not sub.is_dir():
                continue
            for entry in sorted(sub.iterdir()):
                name = entry.name
                for suffix in COMPRESSED:
                    if name.endswith(suffix):
                        name = name[: -len(suffix)]
                        break
                topic, dot, section = name.rpartition(".")
                if not dot or not section.startswith(sub.name[3:4]) or not entry.is_file():
                    continue
                if not TOPIC.fullmatch(topic) or not SECTION.fullmatch(section):
                    unaddressable.append(str(entry))
                    continue
                pages.setdefault((topic, section), str(entry))
    return pages, unaddressable


def read(session, topic, section):
    """Older servers only offer MCP and return text without a digest."""
    begun = time.monotonic()
    digest = hashlib.sha256()
    start = 1
    for _ in range(2048):
        identity = session.start("read_manual", topic=topic, section=section, start_line=start, limit=200)
        message = session.read(timeout=12)
        if identity != message["id"] or "error" in message:
            raise RuntimeError(message)
        result = message["result"]["structuredContent"]
        if result["status"] != "ok" or result.get("text_sha256"):
            break
        digest.update(result["text"].encode())
        following = result["next_start_line"]
        if following is None:
            result["text_sha256"] = digest.hexdigest()
            break
        if following <= start:
            result = {"status": "error", "code": "no_progress"}
            break
        start = following
    else:
        result = {"status": "error", "code": "pagination_limit"}
    return result, (time.monotonic() - begun) * 1000


def outcome(result, section):
    if result["status"] != "ok":
        return result.get("code", "unknown")
    # Base sections can resolve to variants or aliases. A specific subsection
    # must match. Earlier builds omitted the resolved section altogether.
    if len(section) > 1 and result.get("section", section) != section:
        return "section_mismatch"
    return "ok"


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--binary", default=str(ROOT / "build/manwise"))
    parser.add_argument("--compare", metavar="BINARY", help="another build to compare text digests with")
    parser.add_argument("--manpath", help="manual directories, colon-separated; default: the host's")
    parser.add_argument("--limit", type=int, default=0, help="read at most this many manuals, spread evenly")
    parser.add_argument("--jobs", type=int, default=min(6, os.cpu_count() or 2))
    args = parser.parse_args()

    if args.jobs < 1 or args.limit < 0:
        parser.error("jobs must be positive and limit must be nonnegative")
    options = [arg for root in args.manpath.split(":") for arg in ("--manpath", root)] if args.manpath else []
    try:
        pages, unaddressable = installed(manual_path(args.manpath))
    except (OSError, subprocess.SubprocessError) as exc:
        parser.error(f"manual discovery failed: {exc}")
    if not pages:
        parser.error("found no requestable manuals, so no reads were checked")
    chosen = sorted(pages)
    if args.limit and len(chosen) > args.limit:
        chosen = chosen[:: len(chosen) // args.limit][: args.limit]

    worker = threading.local()
    lock = threading.Lock()

    def session(binary):
        # Reuse one pair of processes per worker. No cross-thread reads.
        if not hasattr(worker, "clients"):
            worker.clients = {}
        if binary not in worker.clients:
            client = Session(binary=Path(binary).resolve(), args=options)
            with lock:
                worker.clients[binary] = clients.enter_context(client)
        return worker.clients[binary]

    def one(page):
        topic, section = page
        result, elapsed = read(session(args.binary), topic, section)
        other = read(session(args.compare), topic, section)[0] if args.compare else None
        return page, result, elapsed, other

    outcomes, times, failures, different, trust = collections.Counter(), [], [], [], collections.Counter()
    filtered, groups = collections.Counter(), collections.Counter()
    mismatches, changed_text = [], 0
    begun = time.monotonic()
    with contextlib.ExitStack() as clients, concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as pool:
        for (topic, section), result, elapsed, other in pool.map(one, chosen):
            name = f"{topic}({section})"
            code = outcome(result, section)
            if result["status"] == "ok" and result.get("section", section) != section:
                mismatches.append({"manual": name, "returned": result["section"], "file": result.get("source")})
            outcomes[code] += 1
            times.append((elapsed, name))
            if code != "ok":
                failures.append({"manual": name, "file": pages[(topic, section)], "code": code})
            else:
                trust[result.get("source_trust", "unreported")] += 1
                for field in ("hidden_characters_removed", "unknown_characters_replaced"):
                    if result.get(field):
                        filtered[field] += 1
            if other is not None:
                previous = outcome(other, section)
                if previous == code:
                    if code != "ok" or result["text_sha256"] == other["text_sha256"]:
                        continue
                    changed_text += 1
                groups[f"{previous} to {code}"] += 1
                different.append({"manual": name, "this": result["text_sha256"] if code == "ok" else code,
                                  "other": other["text_sha256"] if previous == "ok" else previous})
    times.sort()
    milliseconds = [t for t, _ in times]
    report = {
        "host": f"{platform.system()} {platform.release()} {platform.machine()}",
        "binary": args.binary,
        "manuals_found": len(pages),
        "manuals_read": len(chosen),
        "names_that_cannot_be_requested": len(unaddressable),
        "outcomes": dict(outcomes),
        "section_mismatches": len(mismatches),
        "section_mismatch_examples": mismatches[:50],
        "source_trust": dict(trust),
        "manuals_with_filtered_characters": dict(filtered),
        "latency_ms": {"median": round(statistics.median(milliseconds), 1), "p95": round(milliseconds[int(len(milliseconds) * 0.95)], 1),
                       "max": round(milliseconds[-1], 1), "slowest": [name for _, name in times[-5:]]} if milliseconds else {},
        "seconds": round(time.monotonic() - begun, 1),
        "failures": failures[:50],
    }
    if args.compare:
        report["difference_groups"] = dict(groups)
        report["changed_text"] = changed_text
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
