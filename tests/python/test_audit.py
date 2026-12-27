"""The audit log: one chained record for every tool call, written before the call is answered."""
from datetime import datetime, timezone
import fcntl
import hashlib
import json
import os
from pathlib import Path
import re
import resource
import subprocess
import tempfile
import threading
import time
import unittest

from harness import BUILD, UNCONFINED, Session, assert_stopped, wait_pids

FIRST = "0" * 64
CHAINED = ("seq", "time", "prev")
SERVED = ("topic", "section", "source", "source_sha256", "source_trust", "text_sha256")
CHANGED = "the next line's prev is not this line's digest"


def digest(data):
    return hashlib.sha256(data).hexdigest()


def chain(path):
    """Every record in the file, after checking the chain without the program under test."""
    data = Path(path).read_bytes()
    assert not data or data.endswith(b"\n"), data[-100:]
    records, prev = [], FIRST
    for number, line in enumerate(data.split(b"\n")[:-1], 1):
        record = json.loads(line)
        assert len(line) < 8192 and (record["seq"], record["prev"]) == (number, prev), line
        assert re.fullmatch(r"\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d\.\d{3}Z", record["time"]), line
        prev = digest(line)
        records.append(record)
    return records


def notes(count):
    """A log of this many records that some other program wrote."""
    lines, prev = [], FIRST
    for seq in range(1, count + 1):
        record = {"seq": seq, "time": "2026-01-02T03:04:05.678Z", "prev": prev, "event": "note", "pad": "x" * 300}
        lines.append(json.dumps(record, separators=(",", ":")).encode())
        prev = digest(lines[-1])
    return b"".join(line + b"\n" for line in lines)


def run(*args, binary="test-server"):
    done = subprocess.run([str(BUILD / binary), *map(str, args)], stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=10)
    assert "Sanitizer" not in done.stderr and "runtime error:" not in done.stderr, done.stderr
    return done


def verify(path):
    done = run("audit-verify", path, binary="manwise")
    return done.returncode, json.loads(done.stdout)


def cancel(session, identity):
    session.send({"jsonrpc": "2.0", "method": "notifications/cancelled", "params": {"requestId": identity}})


class AuditTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.root = Path(self.directory.name).resolve()
        self.log = self.root / "audit.jsonl"
        self.manuals = self.root / "manuals"
        self.manuals.mkdir()
        self.addCleanup(self.directory.cleanup)

    def serve(self, *options, **more):
        return Session(args=["--audit-log", str(self.log), *UNCONFINED, *options], **more)

    def call_record(self, record, pid, identity, tool, arguments, status, served=None):
        """A call record holds exactly this, and what the result said about the manual it served."""
        expected = {"event": "call", "pid": pid, "id": identity, "tool": tool, "arguments": arguments, "status": status}
        expected.update({key: served[key] for key in SERVED} if served else {})
        self.assertEqual({key: value for key, value in record.items() if key not in CHAINED + ("duration_ms",)}, expected)
        self.assertIsInstance(record["duration_ms"], int)
        self.assertTrue(0 <= record["duration_ms"] < 10000, record)

    def test_start_and_stop_describe_the_server(self):
        version = run("--version", binary="manwise").stdout.split()[1]
        host = os.uname()
        with Session(binary="manwise", args=["--audit-log", str(self.log)]) as s:
            first = s.process.pid
        options = ["--manpath", self.manuals, "--timeout-ms", "4000", "--source-trust", "system", "--audit-log", self.log]
        with Session(binary="manwise", args=list(map(str, options))) as s:
            second = s.process.pid
        records = chain(self.log)
        about = {"version": version, "os": host.sysname, "os_release": host.release}
        self.assertEqual([{key: value for key, value in r.items() if key not in CHAINED} for r in records], [
            {"event": "start", "pid": first, **about, "manpath": None, "source_trust": "any", "timeout_ms": 5000},
            {"event": "stop", "pid": first, "calls": 0, "unrecorded": 0},
            {"event": "start", "pid": second, **about, "manpath": str(self.manuals), "source_trust": "system", "timeout_ms": 4000},
            {"event": "stop", "pid": second, "calls": 0, "unrecorded": 0},
        ])
        self.assertEqual(self.log.stat().st_mode & 0o777, 0o600)
        # Each record carries the time it was written, in UTC.
        written = [datetime.strptime(r["time"], "%Y-%m-%dT%H:%M:%S.%f%z") for r in records]
        self.assertEqual(written, sorted(written))
        self.assertTrue(all(abs((datetime.now(timezone.utc) - moment).total_seconds()) < 300 for moment in written), records)

    def test_calls_are_recorded_as_their_results_reported_them(self):
        with self.serve() as s:
            pid = s.process.pid
            read = s.tool("read_manual", topic="demo", limit=3)["structuredContent"]
            # The record is on disk before the answer is sent, so it is there as soon as the answer is.
            self.assertEqual(chain(self.log)[-1]["id"], s.counter)
            found = s.tool("find_in_manual", topic="demo", section="5", query="demo")["structuredContent"]
            listed = s.tool("search_manuals", query="demo")["structuredContent"]
            nothing = s.tool("search_manuals", query="absent")["structuredContent"]
            missing = s.tool("read_manual", topic="missing")["structuredContent"]
            invalid = s.tool("read_manual", topic="../x")["structuredContent"]
            # Requests that are refused before a tool runs are not tool calls.
            self.assertEqual(s.call("tools/call", {"name": "run_shell", "arguments": {}})["error"]["code"], -32602)
            self.assertIn("tools", s.call("tools/list")["result"])
            # Numbers are recorded as the client spelled them.
            s.send_bytes(b'{"jsonrpc":"2.0","id":9007199254740991,"method":"tools/call","params":{"name":"read_manual",'
                         b'"arguments":{"topic":"demo","start_line":9007199254740993,"limit":1.50}}}\n')
            self.assertEqual(s.read()["result"]["structuredContent"]["code"], "invalid_arguments")
        # A search is an answer whatever it finds, so both are recorded as ok.
        self.assertEqual((read["status"], found["status"], listed["status"], nothing["status"]), ("ok", "ok", "ok", "ok"))
        self.assertEqual(read["source_sha256"], digest(Path(read["source"]).read_bytes()))
        records = chain(self.log)
        self.assertEqual([r["event"] for r in records], ["start"] + ["call"] * 7 + ["stop"])
        self.call_record(records[1], pid, 2, "read_manual", {"topic": "demo", "limit": 3}, "ok", read)
        self.call_record(records[2], pid, 3, "find_in_manual", {"topic": "demo", "section": "5", "query": "demo"}, "ok", found)
        self.call_record(records[3], pid, 4, "search_manuals", {"query": "demo"}, "ok")
        self.call_record(records[4], pid, 5, "search_manuals", {"query": "absent"}, "ok")
        self.call_record(records[5], pid, 6, "read_manual", {"topic": "missing"}, missing["code"])
        self.call_record(records[6], pid, 7, "read_manual", {"topic": "../x"}, invalid["code"])
        self.assertEqual((missing["code"], invalid["code"], records[7]["status"]), ("not_found", "invalid_arguments", "invalid_arguments"))
        self.assertEqual((records[2]["section"], records[8]["calls"], records[8]["unrecorded"]), ("5", 7, 0))
        text = self.log.read_text()
        self.assertIn('"id":9007199254740991,"tool":"read_manual","arguments":{"topic":"demo","start_line":9007199254740993,"limit":1.50}', text)
        # Which manual was served is recorded; what it says is not.
        for words in ("General Commands Manual", read["text"].splitlines()[0], found["matches"][0]["text"].splitlines()[0], listed["results"][0]["description"]):
            self.assertTrue(words.strip())
            self.assertNotIn(words.strip(), text)
        self.assertEqual(verify(self.log), (0, {"status": "intact", "records": 9, "last_sha256": digest(self.log.read_bytes().splitlines()[-1])}))

    def test_command_arguments_are_never_logged_in_full(self):
        cases = [{"command": "fetchit --proxy-password secret"}, {"command": "secret", "extra": True}]
        with self.serve() as s:
            for args in cases:
                s.tool("check_command", **args)
        self.assertNotIn("secret", self.log.read_text())
        records = chain(self.log)[1:-1]
        self.assertEqual([r["status"] for r in records], ["ok", "invalid_arguments"])
        for record, args in zip(records, cases):
            encoded = json.dumps(args, separators=(",", ":")).encode()
            self.assertEqual(record["arguments_sha256"], digest(encoded))
            self.assertEqual(record["arguments_bytes"], len(encoded))
            self.assertNotIn("arguments", record)

    def test_large_arguments_are_recorded_by_their_digest(self):
        with self.serve() as s:
            kept = {"topic": "test", "note": "n" * (2048 - len('{"topic":"test","note":""}'))}
            large = {"topic": "test", "note": "n" * (2049 - len('{"topic":"test","note":""}'))}
            for arguments in (kept, large):
                self.assertEqual(s.tool("read_manual", **arguments)["structuredContent"]["code"], "invalid_arguments")
        first, second = chain(self.log)[1:3]
        self.assertEqual(first["arguments"], kept)
        sent = json.dumps(large, separators=(",", ":")).encode()
        self.assertEqual((second["arguments_sha256"], second["arguments_bytes"], len(sent)), (digest(sent), 2049, 2049))
        self.assertNotIn("arguments", second)

    def test_calls_that_end_without_an_answer_are_recorded_as_cancelled(self):
        with self.serve("--manpath", str(self.manuals)) as s:
            pid = s.process.pid
            cancelled = s.start("read_manual", topic="hang1")
            pids = wait_pids(self.manuals, "pids-1")
            cancel(s, cancelled)
            self.assertIn("result", s.call("ping"))  # Messages are handled in order, so the cancellation has been.
            self.assertEqual([(r["id"], r["status"]) for r in chain(self.log)[1:]], [(cancelled, "cancelled")])
            # The client goes away while two calls are waiting.
            waiting = [s.start("find_in_manual", topic="hang2", query="x"), s.start("read_manual", topic="hang3")]
            pids += wait_pids(self.manuals, "pids-2") + wait_pids(self.manuals, "pids-3")
        records = chain(self.log)
        self.assertEqual([r["event"] for r in records], ["start", "call", "call", "call", "stop"])
        self.call_record(records[1], pid, cancelled, "read_manual", {"topic": "hang1"}, "cancelled")
        self.call_record(records[2], pid, waiting[0], "find_in_manual", {"topic": "hang2", "query": "x"}, "cancelled")
        self.call_record(records[3], pid, waiting[1], "read_manual", {"topic": "hang3"}, "cancelled")
        self.assertEqual((records[4]["calls"], records[4]["unrecorded"]), (3, 0))
        assert_stopped(self, pids)
        # A signal ends the server in the same orderly way.
        s = self.serve("--manpath", str(self.manuals))
        try:
            interrupted = s.start("read_manual", topic="hang4")
            pids = wait_pids(self.manuals, "pids-4")
            s.process.terminate()
        finally:
            s.close()
        self.assertEqual([(r["event"], r.get("id"), r.get("status"), r.get("calls")) for r in chain(self.log)[5:]],
                         [("start", None, None, None), ("call", interrupted, "cancelled", None), ("stop", None, None, 1)])
        assert_stopped(self, pids)

    def test_a_call_that_times_out_is_recorded_with_its_duration(self):
        with self.serve("--manpath", str(self.manuals), "--timeout-ms", "400") as s:
            self.assertEqual(s.tool("read_manual", topic="hang")["structuredContent"]["code"], "timeout")
        start, call, stop = chain(self.log)
        self.assertEqual((start["timeout_ms"], call["status"], stop["calls"]), (400, "timeout", 1))
        self.assertTrue(400 <= call["duration_ms"] < 4000, call)

    def test_a_call_refused_as_busy_is_recorded(self):
        with self.serve("--manpath", str(self.manuals)) as s:
            held = [s.start("read_manual", topic=f"hang{n}") for n in range(16)]
            refused = s.tool("read_manual", topic="test")
            self.assertEqual(refused["structuredContent"]["code"], "busy")
        records = chain(self.log)
        # The calls that were still held are recorded when the server stops, in the order they began.
        self.assertEqual([(r["id"], r["status"]) for r in records[1:-1]], [(held[-1] + 1, "busy")] + [(i, "cancelled") for i in held])
        self.assertEqual(records[-1]["calls"], 17)

    def test_one_shot_calls_are_recorded(self):
        done = run("call", "read_manual", '{"topic": "demo", "limit": 2}', "--audit-log", self.log)
        failed = run("call", "read_manual", '{"topic": "missing"}', "--audit-log", self.log)
        self.assertEqual((done.returncode, failed.returncode), (0, 1), done.stderr + failed.stderr)
        real = run("call", "read_manual", '{"topic": "man", "section": "1", "limit": 5}', "--audit-log", self.log, binary="manwise")
        self.assertEqual(real.returncode, 0, real.stderr)
        records = chain(self.log)
        self.assertEqual([r["event"] for r in records], ["start", "call", "stop"] * 3)
        self.assertEqual(len({r["pid"] for r in records}), 3)
        self.call_record(records[1], records[0]["pid"], "call", "read_manual", {"topic": "demo", "limit": 2}, "ok", json.loads(done.stdout))
        self.call_record(records[4], records[3]["pid"], "call", "read_manual", {"topic": "missing"}, "not_found")
        served = json.loads(real.stdout)
        self.call_record(records[7], records[6]["pid"], "call", "read_manual", {"topic": "man", "section": "1", "limit": 5}, "ok", served)
        self.assertEqual(records[7]["source_sha256"], digest(Path(served["source"]).read_bytes()))
        self.assertEqual([r["calls"] for r in records[2::3]], [1, 1, 1])
        # The arguments are recorded as they were typed, not as a parser would print them again.
        run("call", "read_manual", '{"topic": "demo", "limit": 2e0, "start_line": 9007199254740993}', "--audit-log", self.log)
        self.assertIn('"arguments":{"topic":"demo","limit":2e0,"start_line":9007199254740993}', self.log.read_text())
        self.assertEqual(len(chain(self.log)), 12)
        # Interrupted, the call it was running is recorded as cancelled.
        process = subprocess.Popen([str(BUILD / "test-server"), "call", "read_manual", '{"topic": "hang"}', "--manpath", str(self.manuals),
                                    "--audit-log", str(self.log), *UNCONFINED], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        pids = wait_pids(self.manuals)
        process.terminate()
        self.assertEqual(process.communicate(timeout=5)[0], b"")
        self.assertEqual([(r["event"], r.get("status"), r.get("calls")) for r in chain(self.log)[12:]],
                         [("start", None, None), ("call", "cancelled", None), ("stop", None, 1)])
        assert_stopped(self, pids)

    def test_verification_names_the_damaged_line(self):
        with self.serve() as s:
            for topic in ("demo", "test", "missing", "demo"):
                s.tool("read_manual", topic=topic)
        lines = self.log.read_bytes().splitlines(keepends=True)
        self.assertEqual(len(lines), 6)
        last = digest(lines[5][:-1])
        self.assertEqual(verify(self.log), (0, {"status": "intact", "records": 6, "last_sha256": last}))
        edited = lines[2].replace(b'"tool":"read_manual"', b'"tool":"find_in_manual"')
        unreadable = lines[2].replace(b'"event"', b'event')
        self.assertNotIn(lines[2], (edited, unreadable))
        damaged = self.root / "damaged.jsonl"
        for name, content, line, reason in [
            ("edited", lines[:2] + [edited] + lines[3:], 3, CHANGED),
            ("removed", lines[:2] + lines[3:], 3, "seq is not the line number"),
            ("reordered", lines[:2] + [lines[3], lines[2]] + lines[4:], 3, "seq is not the line number"),
            ("truncated", lines[:5] + [lines[5][:len(lines[5]) // 2]], 6, "the file ends before the line's newline"),
            ("unterminated", lines[:5] + [lines[5][:-1]], 6, "the file ends before the line's newline"),
            ("unreadable", lines[:2] + [unreadable] + lines[3:], 3, "the line is not a valid record"),
            ("repeated", lines[:3] + lines[2:], 4, "seq is not the line number"),
            ("first removed", lines[1:], 1, "seq is not the line number"),
        ]:
            damaged.write_bytes(b"".join(content))
            expected = {"status": "damaged", "records": line - 1, "last_sha256": digest(lines[line - 2][:-1]) if line > 1 else FIRST,
                        "line": line, "reason": reason}
            self.assertEqual(verify(damaged), (1, expected), name)
        # The chain protects every line but the last, and cannot show that whole lines were cut from the end.
        # Only the count and digest of an earlier check, kept somewhere else, show that.
        damaged.write_bytes(b"".join(lines[:4]))
        self.assertEqual(verify(damaged), (0, {"status": "intact", "records": 4, "last_sha256": digest(lines[3][:-1])}))
        damaged.write_bytes(b"".join(lines[:5]) + lines[5].replace(b'"calls":4', b'"calls":3'))
        status, report = verify(damaged)
        self.assertEqual((status, report["records"]), (0, 6))
        self.assertNotEqual(report["last_sha256"], last)
        damaged.write_bytes(b"")
        self.assertEqual(verify(damaged), (0, {"status": "intact", "records": 0, "last_sha256": FIRST}))
        for arguments in ([], [self.log, self.log], [self.root / "absent.jsonl"], [self.root], ["--audit-log", self.log]):
            done = run("audit-verify", *arguments, binary="manwise")
            self.assertEqual((done.returncode, done.stdout), (2, ""), arguments)
            self.assertTrue(done.stderr)

    def test_servers_sharing_one_file_keep_one_chain(self):
        count = 40
        done = ([], [])

        # Race on the audit log only. The fake viewer replaces the source
        # file for a generated topic on every lookup. demo is a fixed page.
        def work(session, results):
            for n in range(count):
                results.append(session.tool("read_manual", topic="demo", limit=1 + n % 5)["isError"])

        with self.serve() as a, self.serve() as b:
            pids = (a.process.pid, b.process.pid)
            threads = [threading.Thread(target=work, args=pair) for pair in zip((a, b), done)]
            for thread in threads:
                thread.start()
            once = [subprocess.Popen([str(BUILD / "test-server"), "call", "read_manual", '{"topic": "demo"}', "--audit-log", str(self.log)],
                                     stdout=subprocess.PIPE, stderr=subprocess.PIPE) for _ in range(4)]
            for thread in threads:
                thread.join()
            for process in once:
                output, error = process.communicate(timeout=20)
                self.assertEqual(process.returncode, 0, (output, error))
        self.assertEqual(done, ([False] * count, [False] * count))
        records = chain(self.log)
        self.assertEqual(len(records), 2 * (count + 2) + 4 * 3)
        for pid in pids:
            mine = [r for r in records if r["pid"] == pid]
            self.assertEqual([r["event"] for r in mine], ["start"] + ["call"] * count + ["stop"])
            self.assertEqual([r["id"] for r in mine[1:-1]], list(range(2, count + 2)))
            self.assertEqual([r["arguments"]["limit"] for r in mine[1:-1]], [1 + n % 5 for n in range(count)])
            self.assertEqual((mine[-1]["calls"], mine[-1]["unrecorded"]), (count, 0))
        for process in once:
            self.assertEqual([r["event"] for r in records if r["pid"] == process.pid], ["start", "call", "stop"])
        self.assertEqual(verify(self.log)[1]["records"], len(records))
        self.assertGreater(len({r["time"][20:23] for r in records}), 1)  # Times are kept to the millisecond.

    def test_a_log_that_cannot_be_used_stops_startup(self):
        target = self.root / "target"
        target.write_bytes(b"")
        (self.root / "link").symlink_to(target)
        os.mkfifo(self.root / "fifo")
        partial = self.root / "partial"
        partial.write_bytes(notes(2)[:-1])
        foreign = self.root / "foreign"
        foreign.write_bytes(b"something else\n")
        cases = [
            (self.root, "it is not a regular file"), (self.root / "link", "it is a symbolic link"),
            (self.root / "fifo", "it is not a regular file"), ("/dev/null", "it is not a regular file"),
            (self.root / "absent/audit.jsonl", "its directory does not exist"), (partial, "its last line is incomplete"),
            (foreign, "its last line is not a valid record"), ("audit.jsonl", "needs an absolute file path"),
        ]
        if os.geteuid():  # Root may write to any file.
            locked = self.root / "locked"
            locked.write_bytes(b"")
            locked.chmod(0o400)
            cases.append((locked, "this user may not write to it"))
        for path, reason in cases:
            for command in (["serve"], ["call", "read_manual", '{"topic": "test"}']):
                done = run(*command, "--audit-log", path)
                self.assertEqual((done.returncode, done.stdout), (2, ""), path)
                self.assertIn(reason, done.stderr)
                self.assertIn("audit-log" if path == "audit.jsonl" else f"audit log {path}", done.stderr)
        self.assertEqual((target.read_bytes(), partial.read_bytes(), foreign.read_bytes()), (b"", notes(2)[:-1], b"something else\n"))
        self.assertFalse((self.root / "absent").exists() or Path("audit.jsonl").exists())
        self.assertEqual(run("--audit-log").returncode, 2)

    def test_a_log_that_cannot_grow_refuses_calls(self):
        with self.serve():
            pass
        start = len(self.log.read_bytes().splitlines(keepends=True)[0])
        # Longer than any page the scripted viewer prints: a page is stored in a file under the same limit.
        self.log.write_bytes(notes(60))
        size = self.log.stat().st_size

        def limit():
            # Room for this server's start record, and for less than a call record after it.
            resource.setrlimit(resource.RLIMIT_FSIZE, (size + start + 64, size + start + 64))

        s = self.serve(preexec_fn=limit)
        try:
            for topic in ("test", "missing"):
                result = s.tool("read_manual", topic=topic)
                data = result["structuredContent"]
                self.assertEqual((result["isError"], data["status"], data["code"]), (True, "error", "audit_error"))
                self.assertEqual(sorted(data), ["code", "message", "status"])
                self.assertIn("Tell the user", data["message"])
                self.assertNotIn("TEST(1)", json.dumps(result))
            self.assertIn("result", s.call("ping"))  # The limit did not end the server.
        finally:
            error = s.close()
        self.assertEqual(s.process.returncode, 0)
        self.assertEqual((error.count("a tool call was refused"), error.count("the stop record was not written")), (2, 1))
        # The start record fitted. Nothing of the records that did not fit was left behind.
        records = chain(self.log)
        self.assertEqual((len(records), records[-1]["event"], records[-1]["pid"]), (61, "start", s.process.pid))
        self.assertEqual(verify(self.log)[1], {"status": "intact", "records": 61, "last_sha256": digest(self.log.read_bytes().splitlines()[-1])})

    def test_a_log_that_is_held_or_cut_refuses_calls(self):
        with self.serve() as s:
            self.assertFalse(s.tool("read_manual", topic="test")["isError"])
            holder = os.open(self.log, os.O_RDWR)
            try:
                fcntl.lockf(holder, fcntl.LOCK_EX | fcntl.LOCK_NB)
                began = time.monotonic()
                held = s.tool("read_manual", topic="test")["structuredContent"]
                waited = time.monotonic() - began
                # A check does not read a file that it cannot lock: it could see half a record.
                checked = run("audit-verify", self.log, binary="manwise")
            finally:
                os.close(holder)  # Which also gives the lock up.
            self.assertEqual((held["code"], "kept the file locked" in held["message"]), ("audit_error", True), held)
            self.assertTrue(0.2 < waited < 4, waited)  # The wait for the other process is bounded.
            self.assertEqual((checked.returncode, checked.stdout), (2, ""), checked)
            self.assertIn(f"cannot check the audit log {self.log}: another process kept it locked", checked.stderr)
            self.assertEqual(verify(self.log), (0, {"status": "intact", "records": 2, "last_sha256": digest(self.log.read_bytes().splitlines()[-1])}))
            self.assertFalse(s.tool("read_manual", topic="test")["isError"])
            # Records taken from the end of the file are missed by the server that wrote them.
            whole = self.log.read_bytes()
            self.log.write_bytes(b"".join(whole.splitlines(keepends=True)[:2]))
            cut = s.tool("read_manual", topic="test")["structuredContent"]
            self.assertEqual((cut["code"], "removed from the file" in cut["message"]), ("audit_error", True), cut)
            self.log.write_bytes(b"")
            self.assertEqual(s.tool("read_manual", topic="test")["structuredContent"]["code"], "audit_error")
            self.log.write_bytes(whole)
            self.assertFalse(s.tool("read_manual", topic="test")["isError"])
        records = chain(self.log)
        self.assertEqual([r.get("status", r["event"]) for r in records], ["start", "ok", "ok", "ok", "stop"])
        self.assertEqual((records[-1]["calls"], records[-1]["unrecorded"]), (3, 3))

    def test_a_log_that_was_deleted_refuses_calls_and_one_that_was_renamed_does_not(self):
        moved = self.root / "audit.1.jsonl"
        with self.serve() as s:
            self.log.rename(moved)
            self.assertFalse(s.tool("read_manual", topic="test")["isError"])
            moved.unlink()
            gone = s.tool("read_manual", topic="test")["structuredContent"]
            self.assertEqual((gone["code"], "deleted or replaced" in gone["message"]), ("audit_error", True), gone)
            moved.write_bytes(b"")  # Another file with the name is not the log that was opened.
            self.assertEqual(s.tool("read_manual", topic="test")["structuredContent"]["code"], "audit_error")
        self.assertEqual((moved.read_bytes(), self.log.exists()), (b"", False))

    def test_viewers_do_not_inherit_the_log(self):
        with self.serve(modern=True) as s:
            self.assertFalse(s.tool("read_manual", topic="descriptors")["isError"])
        self.assertEqual([r.get("status", r["event"]) for r in chain(self.log)], ["start", "ok", "stop"])

    def test_help_and_connection_settings_carry_the_option(self):
        text = run("--help", binary="manwise").stdout
        self.assertIn("--audit-log FILE", text)
        self.assertIn("audit-verify FILE", text)
        done = run("client-config", "--audit-log", self.log, "--timeout-ms", "300", binary="manwise")
        self.assertEqual(json.loads(done.stdout)["mcpServers"]["manwise"]["args"], ["serve", "--audit-log", str(self.log), "--timeout-ms", "300"])
        self.assertFalse(self.log.exists())  # Printing the settings starts no log.
        self.assertEqual(run("client-config", "--audit-log", "audit.jsonl", binary="manwise").returncode, 2)


if __name__ == "__main__":
    unittest.main(verbosity=2)
