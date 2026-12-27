"""Viewer processes run in the operating system's sandbox, at the strongest level the host offers.

A host without a sandbox, or one where these tests already run inside one,
serves manuals at a lower level. Each test checks what that level promises and
says so when a check could not run.
"""
import fcntl
import json
import os
from pathlib import Path
import pty
import re
import subprocess
import sys
import tempfile
import termios
import time
import unittest

from harness import BUILD, UNCONFINED, Session, assert_stopped

OUTSIDE = "OUTSIDE-THE-MANUALS-4711"
INSIDE = "INSIDE-THE-MANUALS-2718"
NOTICE = re.compile(r"manwise: sandbox: manuals are (?:loaded and )?formatted(?: and found)? at level (\w+), not full: (.+)")
NESTED = ["/usr/bin/sandbox-exec", "-p", "(version 1)(allow default)"]


def doctor(*options, binary="manwise", prefix=()):
    done = subprocess.run([*prefix, str(BUILD / binary), "doctor", *options], capture_output=True, text=True, timeout=30)
    assert done.returncode == 0, done.stderr
    return json.loads(done.stdout)


def served(log):
    """The level one server formatted manuals at, and why it was not full, from what it logged at startup."""
    found = NOTICE.search(log)
    return (found.group(1), found.group(2)) if found else ("full", "")


def read(root, *options, binary="manwise", **arguments):
    """One read_manual call in a server of its own: the result, and the level that server used."""
    session = Session(binary=binary, args=["--manpath", str(root), *options])
    try:
        result = session.tool("read_manual", **arguments)
    finally:
        log = session.close()
    return result, served(log)


def page(name, body):
    return f".TH {name.upper()} 1\n.SH NAME\n{name} \\- sandbox test page\n.SH DESCRIPTION\n{body}\n"


class Manuals(unittest.TestCase):
    """A manual directory, and beside it files that are not manuals."""

    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.base = Path(self.directory.name).resolve()
        self.root = self.base / "man"
        (self.root / "man1").mkdir(parents=True)
        (self.base / "outside").write_text(OUTSIDE + "\n")

    def full(self, level):
        """Skips a check that needs reads to be limited where this host does not limit them."""
        if level[0] != "full":
            self.skipTest(f"not checked: manuals are formatted at level {level[0]} here ({level[1]})")

    def formatted(self, result):
        """The text of a page that is a link out of the manual directories, where such a page gets as far as a formatter."""
        data = result["structuredContent"]
        if data.get("code") == "unsafe_source":
            # man-db names the file a link points to, and that file is in no man<section> directory.
            self.skipTest("not checked: the server refused the linked page before formatting it (unsafe_source), "
                          "as it does where the host's viewer names the file a link points to")
        self.assertFalse(result["isError"], result)
        return data["text"]


class DoctorTests(unittest.TestCase):
    def test_report_describes_the_host(self):
        report = doctor()
        version = subprocess.run([str(BUILD / "manwise"), "--version"], capture_output=True, text=True, check=True).stdout.split()[1]
        self.assertEqual(report["version"], version)
        for program in (report["viewer"], report["formatter"]):
            self.assertTrue(os.path.isabs(program) and os.access(program, os.X_OK), program)
        sandbox = report["sandbox"]
        self.assertEqual(sandbox["mode"], "auto")
        self.assertIn(sandbox["mechanism"], ("seatbelt", "none") if sys.platform == "darwin" else ("landlock", "none"))
        levels = [sandbox[role]["level"] for role in ("formatter", "resolver", "loader")]
        self.assertEqual(sandbox["mechanism"] == "none", levels == ["none"] * 3, sandbox)
        if sandbox["mechanism"] == "landlock":
            self.assertGreaterEqual(sandbox["landlock_abi"], 1)
        for role in ("formatter", "resolver", "loader"):
            self.assertIn(sandbox[role]["level"], ("full", "writes", "none"))
            if sandbox[role]["level"] != "full":
                self.assertTrue(sandbox[role]["reason"], sandbox)  # A level below full always says why.
        self.assertIs(type(sandbox["require_met"]), bool)
        self.assertEqual(sandbox["require_met"], "require_unmet" not in sandbox)

    def test_off_confines_nothing_and_says_so(self):
        sandbox = doctor("--sandbox", "off")["sandbox"]
        self.assertEqual((sandbox["mode"], sandbox["mechanism"]), ("off", "none"))
        for role in ("formatter", "resolver", "loader"):
            self.assertEqual(sandbox[role]["level"], "none")
            self.assertIn("--sandbox off", sandbox[role]["reason"])
        self.assertFalse(sandbox["require_met"])
        quiet = subprocess.run([str(BUILD / "manwise"), "call", "read_manual", '{"topic": "man", "section": "1", "limit": 1}',
                                "--sandbox", "off"], capture_output=True, text=True, timeout=30)
        self.assertEqual((quiet.returncode, quiet.stderr), (0, ""))

    def test_auto_says_once_where_viewers_are_confined_less_than_they_could_be(self):
        sandbox = doctor()["sandbox"]
        level, notices = sandbox["formatter"]["level"], sandbox.get("notices", [])
        done = subprocess.run([str(BUILD / "manwise"), "call", "read_manual", '{"topic": "man", "section": "1", "limit": 1}'],
                              capture_output=True, text=True, timeout=30)
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual(served(done.stderr)[0], level)
        # A line for each thing to say, and none on a host that confines every viewer as far as Manwise can.
        self.assertEqual(done.stderr, "".join(f"manwise: sandbox: {notice}\n" for notice in notices))
        if not sandbox["require_met"]:
            self.assertTrue(notices)
        if level != "full":
            self.assertIn(sandbox["formatter"]["reason"], served(done.stderr)[1])
        for quiet in ("off", "require"):
            self.assertNotIn("notices", doctor("--sandbox", quiet)["sandbox"])
        # The scripted viewer cannot be confined when it finds manuals, and that is said as well.
        scripted = doctor(binary="test-server")["sandbox"]
        self.assertEqual(scripted["resolver"]["level"], "none")
        self.assertTrue(any("found at level none, not " in notice for notice in scripted["notices"]), scripted)

    def test_require_starts_only_with_the_strongest_confinement(self):
        for binary in ("manwise", "test-server"):
            sandbox = doctor("--sandbox", "require", binary=binary)["sandbox"]
            done = subprocess.run([str(BUILD / binary), "--sandbox", "require"], input="", capture_output=True, text=True, timeout=30)
            with self.subTest(binary=binary, met=sandbox["require_met"]):
                if sandbox["require_met"]:
                    self.assertEqual((done.returncode, done.stderr), (0, ""))
                else:
                    self.assertEqual((done.returncode, done.stdout), (2, ""))
                    self.assertIn("--sandbox require is not met", done.stderr)
                    self.assertIn(sandbox["require_unmet"], done.stderr)
        # The scripted viewer writes a file to resolve a topic, so it can never be confined.
        self.assertFalse(sandbox["require_met"])
        self.assertEqual(sandbox["resolver"]["level"], "none")

    def test_unknown_mode_is_refused(self):
        for arguments in (["--sandbox", "maybe"], ["--sandbox"], ["doctor", "--sandbox", "on"], ["doctor", "extra"]):
            done = subprocess.run([str(BUILD / "manwise"), *arguments], stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=30)
            self.assertEqual((done.returncode, done.stdout), (2, ""), arguments)
            self.assertTrue(done.stderr)

    def test_selection_leaves_nothing_behind(self):
        with tempfile.TemporaryDirectory() as d:
            environment = dict(os.environ, TMPDIR=d)
            for arguments in (["doctor"], ["call", "read_manual", '{"topic": "man", "section": "1", "limit": 1}']):
                subprocess.run([str(BUILD / "manwise"), *arguments], env=environment, capture_output=True, check=True, timeout=30)
                self.assertEqual(os.listdir(d), [])


class IncludeTests(Manuals):
    """What a page can pull into its text with .so, using the host's own viewer."""

    def test_include_inside_the_manual_directory_is_shown(self):
        (self.root / "man1/part.1").write_text(INSIDE + "\n")
        (self.root / "man1/whole.1").write_text(page("whole", "Before.\n.so man1/part.1\nAfter."))
        confined, _ = read(self.root, topic="whole")
        unconfined, _ = read(self.root, "--sandbox", "off", topic="whole")
        self.assertIn(INSIDE, confined["structuredContent"]["text"])
        self.assertEqual(confined["structuredContent"]["text_sha256"], unconfined["structuredContent"]["text_sha256"])

    def test_absolute_include_outside_manual_directories_is_not_shown(self):
        (self.root / "man1/reach.1").write_text(page("reach", f"Before.\n.so {self.base}/outside\nAfter."))
        result, level = read(self.root, topic="reach")
        self.full(level)
        self.assertNotIn(OUTSIDE, json.dumps(result))

    @unittest.skipUnless(sys.platform == "linux", "requires the groff formatter")
    def test_computed_include_cannot_read_another_file_even_inside_the_manual_tree(self):
        sandbox = doctor("--manpath", str(self.root))["sandbox"]
        self.full((sandbox["formatter"]["level"], sandbox["formatter"].get("reason", "")))
        path = self.root / "man1/reach.1"
        neighbour = self.root / "man1/separate.1"
        neighbour.write_text(OUTSIDE + "\n")
        with Session(binary="manwise", args=["--manpath", str(self.root)]) as s:
            for request in (".do so", ".if 1 .so", ".mso", ".nx"):
                with self.subTest(request=request):
                    path.write_text(page("reach", f"Before.\n{request} {neighbour}\nAfter."))
                    answer = s.tool("read_manual", topic="reach", refresh=True)
                    self.assertNotIn(OUTSIDE, json.dumps(answer))
                    if answer["isError"]:
                        self.assertEqual(answer["structuredContent"]["code"], "backend_error")
                    else:
                        self.assertIn("Before.", answer["structuredContent"]["text"])

    def test_include_through_a_link_out_of_the_manual_directories_is_not_shown(self):
        # The link is in the manual directory, so no rule about the include's name catches it.
        (self.root / "man1/link.1").symlink_to(self.base / "outside")
        (self.root / "man1/reach.1").write_text(page("reach", "Before.\n.so man1/link.1\nAfter."))
        result, level = read(self.root, topic="reach")
        self.full(level)
        self.assertNotIn(OUTSIDE, json.dumps(result))
        self.assertTrue(result["isError"])

    def test_page_that_is_a_link_to_a_file_beside_the_manual_directories_is_formatted(self):
        # Homebrew installs its own page this way: man1/brew.1 -> ../../../Homebrew/manpages/brew.1
        (self.root / "pages").mkdir()
        (self.root / "pages/wise.1").write_text(page("wise", INSIDE))
        (self.root / "man1/wise.1").symlink_to("../pages/wise.1")
        result, level = read(self.root, topic="wise")
        self.assertIn(INSIDE, self.formatted(result))
        self.full(level)

    def test_link_out_of_the_manual_directory_allows_that_file_and_not_its_neighbours(self):
        (self.base / "pages").mkdir()
        (self.base / "pages/wise.1").write_text(page("wise", INSIDE + "\n.so man1/neighbour.1"))
        (self.base / "pages/private").write_text(OUTSIDE + "\n")
        (self.root / "man1/wise.1").symlink_to("../../pages/wise.1")
        (self.root / "man1/neighbour.1").symlink_to("../../pages/private")
        result, level = read(self.root, topic="wise")
        self.full(level)
        self.assertTrue(result["isError"])  # A disallowed include rejects the whole page before formatting.
        self.assertNotIn(OUTSIDE, json.dumps(result))


class LinkedManualTests(Manuals):
    """Where manuals are links to files kept elsewhere, finding them takes reading those files."""

    def test_linked_section_directory_keeps_its_pages_readable(self):
        before = doctor("--manpath", str(self.root))["sandbox"]
        if before["resolver"]["level"] != "full":
            self.skipTest("requires a resolver with restricted reads")
        store = self.base / "store/share/man/man1"
        store.mkdir(parents=True)
        (store / "kept.1").write_text(page("kept", INSIDE))
        (self.root / "man1").rmdir()
        (self.root / "man1").symlink_to(store, target_is_directory=True)
        after = doctor("--manpath", str(self.root))["sandbox"]
        self.assertEqual([after[role]["level"] for role in ("resolver", "loader", "formatter")],
                         ["writes", "full", "full"], after)
        self.assertIn("man1", after["resolver"]["reason"])
        self.assertEqual(after["require_met"], before["require_met"])
        result, _ = read(self.root, topic="kept")
        self.assertFalse(result["isError"], result)
        self.assertIn(INSIDE, result["structuredContent"]["text"])

    def test_resolver_reads_are_limited_only_where_no_manual_links_elsewhere(self):
        (self.root / "man1/plain.1").write_text(page("plain", INSIDE))
        (self.root / "man1/alias.1").symlink_to("plain.1")
        before = doctor("--manpath", str(self.root))["sandbox"]
        if before["resolver"]["level"] != "full":
            self.skipTest("not checked: only a viewer that finds manuals at level full is limited in what it reads, and here it "
                          f"runs at level {before['resolver']['level']} ({before['resolver']['reason']})")
        # As Nix, Homebrew and stow install a manual: a link to a manual directory that is kept elsewhere.
        store = self.base / "store/share/man/man1"
        store.mkdir(parents=True)
        (store / "kept.1").write_text(page("kept", INSIDE))
        (self.root / "man1/kept.1").symlink_to(store / "kept.1")
        after = doctor("--manpath", str(self.root))["sandbox"]
        self.assertEqual((after["resolver"]["level"], after["formatter"]["level"]), ("writes", "full"), after)
        self.assertIn("man1/kept.1", after["resolver"]["reason"])
        self.assertEqual(after["require_met"], before["require_met"])
        result, level = read(self.root, topic="kept")
        self.assertIn(INSIDE, result["structuredContent"]["text"])
        self.assertEqual(level[0], "full")


class ReachTests(Manuals):
    """The scripted formatter reports what it may still do; doctor says what it must not."""

    def reach(self, *options):
        result, level = read(self.root, *options, binary="test-server", topic="reach")
        self.assertFalse(result["isError"], result)
        lines = result["structuredContent"]["text"].split("\n")
        self.assertEqual(lines[0], "REACH")
        return dict(line.split() for line in lines[1:] if line), level

    def test_formatter_is_denied_what_doctor_says_it_is(self):
        sandbox = doctor("--manpath", str(self.root), binary="test-server")["sandbox"]
        report, level = self.reach()
        self.assertEqual(level[0], sandbox["formatter"]["level"])
        if level[0] == "none":
            self.skipTest(f"not checked: viewer processes are not confined here ({level[1]})")
        left_open = " ".join(sandbox.get("not_denied", []))
        also = sandbox["formatter"].get("also_denied", [])
        denied = {"create"}
        if "all networking" not in left_open:
            denied.add("tcp")
            if "UDP" not in left_open:
                denied.add("udp")
        if level[0] == "full":
            denied.add("read")
        if sandbox["mechanism"] == "landlock":
            if level[0] == "full":
                denied.add("environment")  # It is a file there, and not a manual.
            if "signals" not in left_open:
                denied.add("signal")
        if "system services" in also:
            denied |= {"services", "signal", "environment"}
        if "starting any program" in also:
            denied |= {"fork", "run"}
        self.assertEqual({name: report[name] for name in sorted(denied)}, dict.fromkeys(sorted(denied), "denied"), (report, sandbox))
        self.assertEqual(list(self.root.rglob("created")), [])

    def test_unconfined_formatter_reaches_everything(self):
        # The control: every attempt the scripted formatter makes succeeds when Manwise denies nothing.
        report, _ = self.reach("--sandbox", "off")
        self.assertEqual(report["create"], "allowed", report)
        self.assertEqual(report.pop("terminal"), "denied")  # A viewer never has one: see TerminalTests.
        stopped = sorted(name for name, outcome in report.items() if outcome != "allowed")
        if stopped:
            self.skipTest(f"no comparison: something other than Manwise already denies its viewers {', '.join(stopped)} on this host")

    def test_formatter_cannot_create_a_file(self):
        result, level = read(self.root, binary="test-server", topic="cached")
        if level[0] == "none":
            self.skipTest(f"not checked: viewer processes are not confined here ({level[1]})")
        # The scripted formatter keeps a count in the manual directory, and fails when it cannot.
        self.assertEqual(result["structuredContent"]["code"], "backend_error")
        self.assertFalse((self.root / "count").exists())

    def test_timeout_stops_a_confined_viewer_and_its_children(self):
        session = Session(binary="test-server", args=["--manpath", str(self.root), "--timeout-ms", "4000"])
        try:
            session.start("read_manual", topic="hang")
            deadline, pids = time.monotonic() + 3.5, []
            while not pids and time.monotonic() < deadline:
                # Avoid collecting every process's full argument list on a busy runner.
                listing = subprocess.run(["pgrep", "-P", str(session.process.pid), "-x", "fake-man"],
                                         capture_output=True, text=True, timeout=3)
                pids = [int(pid) for pid in listing.stdout.split()]
                time.sleep(0.02)
            self.assertTrue(pids, "the scripted viewer did not start")
            self.assertEqual(session.read()["result"]["structuredContent"]["code"], "timeout")
            assert_stopped(self, pids)
            self.assertFalse(session.tool("read_manual", topic="test")["isError"])
        finally:
            session.close()

    def test_child_that_cannot_enter_its_sandbox_is_a_tool_error(self):
        session = Session(binary="test-server", args=["--manpath", str(self.root)])
        try:
            result = session.tool("read_manual", topic="refused")
        finally:
            log = session.close()
        self.assertTrue(result["isError"])
        self.assertEqual(result["structuredContent"]["code"], "sandbox_error")
        self.assertIn("was not run", result["structuredContent"]["message"])
        self.assertIn("manwise: sandbox: a viewer was not run: scripted refusal", log)


class TerminalTests(Manuals):
    """A process that can open the user's terminal can type commands into it, so a viewer has none."""

    def terminal(self):
        """What makes a new pseudo-terminal the controlling terminal of a process about to start."""
        try:
            master, terminal = pty.openpty()
        except OSError as error:
            self.skipTest(f"not checked: this host has no pseudo-terminal to start the server from ({error})")
        self.addCleanup(os.close, master)
        self.addCleanup(os.close, terminal)

        def adopt():
            os.setsid()
            fcntl.ioctl(terminal, termios.TIOCSCTTY, 0)
        return {"preexec_fn": adopt, "pass_fds": (terminal,)}

    def test_viewer_cannot_open_the_terminal_the_server_was_started_from(self):
        # The control: started from a terminal itself, the scripted viewer opens it.
        (self.root / "man1/reach.1").write_text("")
        stub = f'.\\" fake-man topic reach\n.\\" fake-man root {self.root}\n'
        direct = subprocess.run([str(BUILD / "fake-man")], input=stub,
                                capture_output=True, text=True, timeout=10, **self.terminal())
        self.assertIn("terminal allowed", direct.stdout, direct.stderr)
        # Started by the server, it cannot, even with the sandbox off.
        session = Session(binary="test-server", args=["--manpath", str(self.root), *UNCONFINED], **self.terminal())
        try:
            text = session.tool("read_manual", topic="reach")["structuredContent"]["text"]
        finally:
            session.close()
        self.assertIn("terminal denied", text)
        self.assertIn("create allowed", text)


@unittest.skipUnless(sys.platform == "darwin", "not checked: only macOS has sandbox-exec to start the server inside a sandbox")
class NestedTests(unittest.TestCase):
    """A process that is already in a sandbox cannot enter another, so its viewers cannot be confined further."""

    def setUp(self):
        probe = subprocess.run([*NESTED, "/usr/bin/true"], capture_output=True, text=True)
        if probe.returncode:
            self.skipTest("not checked: sandbox-exec cannot start a sandbox here, as when these tests run inside one")
        if doctor()["sandbox"]["mechanism"] == "none":
            self.skipTest("not checked: viewer processes are not confined here even outside a sandbox")

    def test_auto_still_serves_manuals_and_says_they_are_not_confined(self):
        sandbox = doctor(prefix=NESTED)["sandbox"]
        self.assertEqual((sandbox["mechanism"], sandbox["formatter"]["level"], sandbox["resolver"]["level"]), ("none", "none", "none"))
        self.assertIn("already in a sandbox", sandbox["formatter"]["reason"])
        done = subprocess.run([*NESTED, str(BUILD / "manwise"), "call", "read_manual", '{"topic": "man", "section": "1", "limit": 3}'],
                              capture_output=True, text=True, timeout=30)
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertIn("man1", json.loads(done.stdout)["source"])
        self.assertEqual(served(done.stderr)[0], "none")

    def test_require_refuses_to_start(self):
        done = subprocess.run([*NESTED, str(BUILD / "manwise"), "call", "read_manual", '{"topic": "man", "section": "1"}', "--sandbox", "require"],
                              capture_output=True, text=True, timeout=30)
        self.assertEqual((done.returncode, done.stdout), (2, ""))
        self.assertIn("--sandbox require is not met", done.stderr)


if __name__ == "__main__":
    unittest.main(verbosity=2)
