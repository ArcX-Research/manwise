"""Exercise the terminal browser on a private pseudo-terminal."""
import fcntl
import json
import os
from pathlib import Path
import select
import signal
import struct
import subprocess
import tempfile
import termios
import time
import unittest

from harness import BUILD, Session, UNCONFINED, assert_none_running, assert_stopped, wait_pids


class TerminalTests(unittest.TestCase):
    def resize(self, rows, columns):
        fcntl.ioctl(self.slave, termios.TIOCSWINSZ, struct.pack("HHHH", rows, columns, 0, 0))

    def start(self, *args, size=(24, 100), env=None, color=False):
        self.master, self.slave = os.openpty()
        self.addCleanup(os.close, self.master)
        self.addCleanup(os.close, self.slave)
        self.resize(*size)
        self.original = termios.tcgetattr(self.slave)
        self.blocking = os.get_blocking(self.slave)
        self.color = color
        environment = dict(os.environ if env is None else env, TERM="xterm-256color")
        if color:
            environment.pop("NO_COLOR", None)
        else:
            environment["NO_COLOR"] = "1"
        self.process = subprocess.Popen(
            [str(BUILD / "test-server"), *args], stdin=self.slave, stdout=self.slave,
            stderr=subprocess.PIPE, env=environment,
        )
        self.addCleanup(self.cleanup_process)
        self.pending = b""
        self.expect(b"manwise")
        self.assertFalse(termios.tcgetattr(self.slave)[3] & (termios.ECHO | termios.ICANON))

    def cleanup_process(self):
        if self.process.poll() is None:
            self.process.terminate()
        try:
            _, errors = self.process.communicate(timeout=5)
        except subprocess.TimeoutExpired:
            self.process.kill()
            self.process.communicate(timeout=5)
            raise
        self.assertNotIn(b"Sanitizer", errors)
        self.assertNotIn(b"runtime error:", errors)

    def expect_exit(self):
        self.expect(b"\x1b[?1049l")  # Leave the alternate screen.
        self.assertEqual(self.process.wait(timeout=5), 0)
        self.assertEqual(termios.tcgetattr(self.slave), self.original)
        self.assertEqual(os.get_blocking(self.slave), self.blocking)

    def expect(self, text):
        """Wait for new output in order, even if a read splits a frame."""
        deadline = time.monotonic() + 10
        while text not in self.pending:
            left = deadline - time.monotonic()
            if left <= 0:
                self.fail(f"Waiting for {text!r}, last output {self.pending[-1000:]!r}")
            if not select.select([self.master], [], [], min(left, 0.5))[0]:
                self.assertIsNone(self.process.poll(), f"Exited before {text!r}, last output {self.pending[-1000:]!r}")
                continue
            self.pending += os.read(self.master, 65536)
            self.assertLess(len(self.pending), 1024 * 1024)
        # NO_COLOR permits emphasis but suppresses the terminal palette.
        if not self.color:
            self.assertNotRegex(self.pending, rb"\x1b\[[0-9;]*[34]8;[25];")
        before, _, self.pending = self.pending.partition(text)
        return before

    def press(self, keys, result):
        while keys:
            keys = keys[os.write(self.master, keys):]
        self.expect(result)

    def test_missing_task_manual_does_not_open_a_similar_name(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        root = Path(directory.name).resolve()
        (root / "whatis").write_text("lister(1) - list files\n")
        (root / "man1").mkdir()
        (root / "man1/lister.1").write_text("LISTER(1)\n\nNAME\n      lister - list files\n")
        self.start("browse", *UNCONFINED, "--manpath", str(root))
        self.expect(b"indexed")
        self.press(b"list files", b"^R review")
        self.press(b"\x1b[B\r", b"Manual unavailable")
        os.write(self.master, b"\x11")
        self.expect_exit()

    def test_explicit_check_accepts_an_absolute_program(self):
        self.start("browse", *UNCONFINED)
        self.press(b"\t", b"Check a command")
        self.press(b"/bin/test --beta", b"mentioned")
        os.write(self.master, b"\x11")
        self.expect_exit()

    def test_empty_command_check_offers_a_mode_switch(self):
        self.start("browse", *UNCONFINED, size=(10, 40))
        self.assertEqual(self.expect(b"(1)"), b"")  # Compact title is a single field.
        self.press(b"\t", b"Check a command")
        self.expect(b"Tab")
        self.expect(b"search")
        self.press(b"\x1b[<0;4;7M\x1b[<0;4;7m", b"Ask a question")
        self.press(b"/demo", b"Manuals")
        os.write(self.master, b"\x11")
        self.expect_exit()

    def test_task_suggestion_and_explicit_review(self):
        self.start("browse", *UNCONFINED)
        self.expect(b"indexed")
        self.press(b"show hidden files by size", b"ls -lahS")
        self.press(b"\x12", b"Review local command")
        self.expect(b"/bin/ls")
        self.press(b"\x1b", b"ls -lahS")
        self.press(b"\x0ewhere am I?", b"pwd")
        self.press(b"\x12", b"/bin/pwd")
        self.expect(b"Enter Run")
        self.press(b"\r", b"Esc back")
        self.press(b"\x1b", b"where am I?")
        os.write(self.master, b"\x11")
        self.expect_exit()

    def test_slash_and_contextual_commands(self):
        self.start("browse", *UNCONFINED)
        self.expect(b"indexed")
        self.press(b"/demo", b"Manuals")
        self.expect(b"a manual page for tests")
        self.press(b"\r", b"DEMO(1)")
        self.press(b"\x10source", b"Inspect source")
        self.press(b"\r", b"Manual source")
        self.expect(b"Text SHA256")
        os.write(self.master, b"\x11")
        self.expect_exit()

    def test_home_modes_and_browsing(self):
        self.start("browse", *UNCONFINED)
        home = self.expect(b"indexed")
        os.write(self.master, b"\t")
        # The catalogue stays hidden until the user asks to browse.
        self.assertNotIn(b"a manual page for tests", home + self.expect(b"Check a command"))
        self.press(b"\x1b", b"Ask a question or describe a task")
        for key in (b"\x1b[B", b"\r"):  # Down or Enter on an empty search.
            self.press(key, b"a manual page for tests")
            self.press(b"\x0e", b"Ask a question or describe a task")  # Ctrl+N
        os.write(self.master, b"\x11")
        self.expect_exit()

    def test_command_palette(self):
        self.start("browse", *UNCONFINED)
        self.expect(b"indexed")
        self.press(b"\x10", b"Commands")  # Ctrl+P
        for action in (b"New search", b"Check a command", b"Browse manuals",
                       b"Refresh index", b"Keyboard shortcuts", b"Quit"):
            self.expect(action)
        self.press(b"\x1b", b"Ask a question or describe a task")
        # Select Browse manuals with the arrows, then invoke actions by number.
        self.press(b"\x10", b"Browse manuals")
        self.press(b"\x1b[B\x1b[B\r", b"a manual page for tests")
        self.press(b"\x10", b"New search")
        self.press(b"1", b"Ask a question or describe a task")
        self.press(b"\x10", b"Quit")
        os.write(self.master, b"6")
        self.expect_exit()

    def test_short_terminal_shows_command_verdict(self):
        self.start("browse", *UNCONFINED, "test --beta", size=(10, 40))
        self.expect(b"mentioned")
        os.write(self.master, b"\x11")
        self.expect_exit()

    def test_catalogue_reader_resize_and_find(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        root = Path(directory.name).resolve()
        (root / "whatis").write_text("test(1) - catalogue entry\n")
        (root / "man1").mkdir()
        # One marker is below the initial viewport, the match below both.
        (root / "man1/test.1").write_text(
            "TEST(1)\n\nNAME\n  test - synthetic manual\n" + "  text\n" * 22 +
            "  taller window\n" + "  more text\n" * 50 +
            "\nOPTIONS\n  --beta   Second option\nEND\n"
        )
        self.start("browse", "--manpath", str(root), *UNCONFINED)
        self.expect(b"indexed")
        self.press(b"/test", b"catalogue entry")
        self.press(b"\r", b"TEST(1)")
        self.resize(40, 100)
        self.process.send_signal(signal.SIGWINCH)
        self.expect(b"taller window")
        self.press(b"/--beta\r", b"Match 1/1")
        self.expect(b"Second option")
        os.write(self.master, b"\x11")  # Ctrl+Q
        self.expect_exit()

    def test_initial_query_and_back(self):
        self.start("browse", *UNCONFINED, "/demo")
        self.expect(b"a manual page for tests")
        self.press(b"\r", b"DEMO(1)")
        self.press(b"\x1b", b"a manual page for tests")
        os.write(self.master, b"\x03")  # Ctrl+C
        self.expect_exit()

    def test_initial_command_opens_its_option(self):
        self.start("browse", *UNCONFINED, "test --beta")
        self.expect(b"--beta")
        self.expect(b"mentioned")
        self.press(b"\r", b"Line 7 of 9")
        self.expect(b"Second option")
        os.write(self.master, b"\x11")
        self.expect_exit()

    def test_reader_navigation_and_source(self):
        self.start("browse", *UNCONFINED, "fetchit(1)")
        self.press(b"\r", b"FETCHIT(1)")
        self.press(b"\x1b[6~", b"Write to file instead")  # Page down
        self.press(b"\x1b[5~", b"FETCHIT(1)")
        self.press(b"o", b"Sections")
        self.expect(b"SEE ALSO")
        self.press(b"G\r", b"Line 99 of 102")
        self.press(b"t", b"Options and terms")
        self.expect(b"--output=file")
        self.press(b"\x1b[B\r", b"Line 24 of 102")
        self.press(b"s", b"Manual source")
        self.expect(b"Source SHA256")
        self.expect(b"Text SHA256")
        self.press(b"\x1b", b"Line 24 of 102")
        os.write(self.master, b"\x11")
        self.expect_exit()

    def test_new_search_cancels_a_stalled_lookup(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.start("browse", *UNCONFINED, "--manpath", directory.name,
                   "--timeout-ms", "10000")
        self.expect(b"Index unavailable")
        self.press(b"/hang\r", b"Opening manual")
        self.expect(b"Quit")  # Drain the frame before waiting on the fixture.
        pids = wait_pids(directory.name)
        self.press(b"\x0e/test\r", b"test")  # Ctrl+N starts a new search.
        assert_stopped(self, pids)
        self.expect(b"TEST(1)")
        os.write(self.master, b"\x11")
        self.expect_exit()

    def test_paste_and_first_enter(self):
        self.start("browse", *UNCONFINED)
        # Pasted tabs separate arguments. A multi-line paste is rejected as
        # a whole and a return within it must never open a result.
        self.press(b"\x1b[200~foo\nbar\x1b[201~", b"Paste one line")
        self.press(b"\x1b[200~test\t--beta\x1b[201~\r", b"Line 7 of 9")
        self.expect(b"Second option")
        os.write(self.master, b"\x11")
        self.expect_exit()

    def test_rejected_paste_survives_background_index_and_resize(self):
        self.start()
        self.expect(b"Starting")
        os.write(self.master, b"\x1b[200~foo\nbar\x1b[201~")
        self.expect(b"indexed")
        self.expect(b"Paste one line")
        self.resize(28, 90)
        self.process.send_signal(signal.SIGWINCH)
        self.expect(b"Paste one line")
        self.press(b"demo\x0f", b"DEMO(1)")
        os.write(self.master, b"\x11")
        self.expect_exit()

    def test_paste_rejection_keeps_the_original_input(self):
        self.start("browse", *UNCONFINED)
        self.expect(b"indexed")
        query = b"kept"
        self.press(query, query)
        invalid = {
            "NUL": b"left\x00right",
            "malformed UTF-8": b"left\xc3right",
            "zero-width space": "left\u200bright".encode(),
            "bidi override": "left\u202eright".encode(),
            "line separator": "left\u2028right".encode(),
            "over limit": b"x" * 4097,
        }
        for number, (name, payload) in enumerate(invalid.items()):
            with self.subTest(name=name):
                self.press(b"\x1b[200~" + payload + b"\x1b[201~", b"Paste one line")
                # Neither half of the rejected text should change the input
                # or the position where the next typed character appears.
                suffix = str(number).encode()
                query += suffix
                self.press(suffix, query)
        os.write(self.master, b"\x11")
        self.expect_exit()

    def test_interrupted_paste_expires_and_unicode_still_works(self):
        self.start("browse", *UNCONFINED)
        self.expect(b"indexed")
        self.press(b"caf", b"caf")
        # Wait for recovery from a partial end marker, without timing a sleep.
        self.press(b"\x1b[200~discard\x1b[20", b"Paste one line")
        self.press("é".encode(), "café".encode())
        self.press("\x1b[200~ 東京\x1b[201~".encode(), "café 東京".encode())
        os.write(self.master, b"\x11")
        self.expect_exit()

    def test_pending_enter_does_not_open_a_result_during_paste(self):
        self.start("browse", *UNCONFINED)
        self.expect(b"indexed")
        os.write(self.master, b"test --beta\r\x1b[200~alpha")
        # Let the original command check finish while the paste is pending.
        time.sleep(0.4)
        self.press(b"\x1b[201~", b"test --betaalpha")
        self.expect(b"--betaalpha")
        os.write(self.master, b"\x11")
        self.expect_exit()

    def test_terminal_options_and_audit(self):
        with tempfile.TemporaryDirectory() as directory:
            log = Path(directory).resolve() / "browser.jsonl"
            self.start("browse", *UNCONFINED, "--audit-log", str(log), "demo")
            self.press(b"\x0f", b"DEMO(1)")  # Ctrl-O bypasses the ranking.
            os.write(self.master, b"\x11")
            self.expect_exit()
            done = subprocess.run([BUILD / "test-server", "audit-verify", log], text=True,
                                  capture_output=True, check=True, timeout=10)
            self.assertEqual(json.loads(done.stdout)["status"], "intact")
            self.assertIn("read_manual", log.read_text())

    def test_auto_startup_accepts_edits_and_preserves_the_first_action(self):
        self.start()
        # The first frame precedes viewer selection. Type an edit and ask
        # for a direct lookup in one burst, without waiting for the index.
        self.expect(b"Starting")
        self.press(b"demx\x7fo\x0f", b"DEMO(1)")
        os.write(self.master, b"\x11")
        self.expect_exit()

    def test_quit_during_auto_startup_restores_terminal(self):
        self.start()
        self.expect(b"Starting")
        os.write(self.master, b"\x11")
        self.expect_exit()

    def test_startup_keeps_pasted_controls_in_their_delimiters(self):
        self.start()
        self.expect(b"Starting")
        # Tab defers the action. Ctrl-C and Ctrl-Q inside the rejected
        # paste must not quit or change the surrounding text.
        self.press(b"\tA\x1b[200~bad\x03\x11\x1b[201~B", b"Check a command")
        self.expect(b"AB")
        os.write(self.master, b"\x11")
        self.expect_exit()

    def test_startup_mouse_press_keeps_its_own_position(self):
        self.start("browse", "--source-trust", "user", "/demo")
        self.expect(b"Starting")
        # The initial field starts at column 19 and moves to the top as
        # results appear. Suspend in the same burst to identify which
        # frame received the click, even on hosts with no sandbox trials.
        os.write(self.master, b"\x1b[<0;20;11M\x1b[<0;25;11m\x1a")
        try:
            before = self.expect(b"\x1b[?1049l")
            deadline = time.monotonic() + 5
            while True:
                pid, status = os.waitpid(self.process.pid, os.WUNTRACED | os.WNOHANG)
                if pid:
                    self.assertTrue(os.WIFSTOPPED(status))
                    break
                self.assertLess(time.monotonic(), deadline)
                os.sched_yield()
        finally:
            self.process.send_signal(signal.SIGCONT)
        if b"Manuals" in before:
            self.skipTest("Sandbox selection finished before the startup click")
        # The displaced release selects 'demo'. Left collapses that
        # selection to the original press, even after the field moves.
        self.assertIn(b"\x1b]52;c;ZGVtbw==\x07", before)
        self.expect(b"Manuals")
        self.press(b"\x1b[DX", b"/Xdemo")
        os.write(self.master, b"\x11")
        self.expect_exit()

    def test_bare_terminal_help_and_signal(self):
        self.start()
        self.press(b"\x1bOP", b"Keyboard shortcuts")  # F1
        self.process.terminate()
        self.expect_exit()

    def test_redirected_stdio(self):
        done = subprocess.run([str(BUILD / "test-server"), "browse"], input=b"",
                              capture_output=True, timeout=5)
        self.assertEqual((done.returncode, done.stdout), (2, b""))
        self.assertIn(b"terminal", done.stderr.lower())
        with Session() as server:
            self.assertIn("result", server.call("ping"))

    def test_function_keys_load_editable_examples(self):
        self.start("browse", *UNCONFINED)
        self.expect(b"indexed")
        for key, example in ((b"\x1bOQ", b"copy files"), (b"\x1bOR", b"printf(3)"),
                             (b"\x1bOS", b"curl --max-tiem 10")):
            with self.subTest(example=example):
                # An edit distinguishes the loaded query from the home screen hint.
                self.press(key + b"!", example + b"!")
                self.press(b"\x0e", b"Ask a question or describe a task")
        os.write(self.master, b"\x11")
        self.expect_exit()

    def test_end_scrolls_help_and_source_in_a_short_terminal(self):
        self.start("browse", *UNCONFINED, "demo(5)", size=(10, 40))
        self.press(b"\r", b"DEMO(5)")
        self.press(b"\x1bOP", b"Keyboard shortcuts")
        self.press(b"\x1b[F", b"Quit and return to the shell")
        self.press(b"\x1b", b"Line 1 of 9")
        self.press(b"s", b"Host")
        self.press(b"\x1b[F", b"Footer")
        self.expect(b"Manwise")  # Original footer of the demo(5) fixture.
        self.press(b"\x1bOP", b"Keyboard shortcuts")
        self.press(b"\x1b", b"Footer")
        self.press(b"\x1b[H", b"Host")
        os.write(self.master, b"\x11")
        self.expect_exit()

    def test_find_preserves_reader_position_and_back_is_clickable(self):
        self.start("browse", *UNCONFINED, "fetchit(1)")
        self.press(b"\r", b"Line 1 of 102")
        self.press(b"/", b"Esc Cancel")
        # The reader track is inactive while editing a search.
        self.press(b"\x1b[<0;99;17M\x1b[<0;99;17m", b"Esc Cancel")
        self.press(b"\x1b", b"Line 1 of 102")
        self.expect(b"Esc Back")
        self.press(b"\x1b[<0;50;24M\x1b[<0;50;24m", b"Manuals")
        os.write(self.master, b"\x11")
        self.expect_exit()

    def test_escape_cancels_lookup_without_starting_a_preview(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.start("browse", *UNCONFINED, "--manpath", directory.name,
                   "--timeout-ms", "10000")
        self.expect(b"Index unavailable")
        self.press(b"/hang\r", b"Opening manual")
        self.expect(b"Quit")
        pids = wait_pids(directory.name)
        self.press(b"\x1b", b"No preview available")
        self.expect(b"Quit")
        assert_stopped(self, pids)
        assert_none_running(self, directory.name, self)
        self.assertEqual(wait_pids(directory.name), pids)
        os.write(self.master, b"\x11")
        self.expect_exit()

    def test_closing_pins_preserves_search_selection(self):
        self.start("browse", *UNCONFINED, "/demo")
        self.expect(b"a manual page for tests")
        self.press(b"\x1b[B", b"2 / 2")
        self.press(b"\x07", b"No pinned lines")
        self.press(b"\x1b", b"2 / 2")
        os.write(self.master, b"\x11")
        self.expect_exit()

    def test_section_prefix_opens_the_ranked_manual(self):
        root = Path("tests/fixtures").resolve()
        self.start("browse", *UNCONFINED, "--manpath", str(root))
        self.expect(b"indexed")
        self.press(b"5 dem", b"configuration for the test page")
        self.press(b"\r", b"DEMO(5)")
        self.expect(b"One key=value pair on each line.")
        os.write(self.master, b"\x11")
        self.expect_exit()

    def test_related_manual_and_back_preserve_reader_and_find(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        root = Path(directory.name).resolve()
        (root / "whatis").write_text("origin(1) - starting page\nother(1) - linked page\n")
        (root / "man1").mkdir()
        # The only reference is beyond the first 200 lines fetched by the reader.
        (root / "man1/origin.1").write_text(
            "ORIGIN(1)\n\nNAME\n       origin - starting page\n\nDESCRIPTION\n" +
            "       Introduction.\n" * 32 +
            "       Earlier context.\n       Return here.\n       A compass points north.\n" +
            "       More details.\n" * 170 +
            "\nSEE ALSO\n       other(1)\n\nORIGIN(1)\n"
        )
        (root / "man1/other.1").write_text("OTHER(1)\n\nNAME\n       other - linked page\n")
        self.start("browse", *UNCONFINED, "--manpath", str(root), "origin(1)")
        self.expect(b"indexed")
        self.press(b"\r", b"Line 1 of 216")
        self.expect(b"ORIGIN(1)")
        self.press(b"/compass\r", b"Line 39 of 216")
        self.expect(b"Match 1/1")
        self.expect(b"A compass points north.")
        # Move off the initial find position, so repeating the search cannot pass.
        self.press(b"j", b"Line 40 of 216")
        self.expect(b"Return here.")
        self.press(b"r", b"Related manuals")
        self.expect(b"other(1)")
        self.press(b"\r", b"Line 1 of 4")
        self.expect(b"OTHER(1)")
        self.expect(b"other - linked page")
        self.press(b"\x1b", b"Line 40 of 216")
        self.expect(b"Match 1/1")
        self.assertIn(b"compass", self.expect(b"Return here."))
        self.expect(b"A compass points north.")
        self.press(b"n", b"Line 39 of 216")
        self.expect(b"Earlier context.")
        os.write(self.master, b"\x11")
        self.expect_exit()

    def test_pinned_line_survives_new_search_and_can_be_removed(self):
        self.start("browse", *UNCONFINED, "fetchit(1)")
        self.press(b"\r", b"FETCHIT(1)")
        self.press(b"o", b"Sections")
        self.expect(b"SEE ALSO")
        self.press(b"G\r", b"Line 99 of 102")
        self.expect(b"listit(1)")
        self.press(b"m", b"Line 99 of 102")
        self.expect(b"Pinned")
        self.press(b"\x0e", b"Ask a question or describe a task")
        self.press(b"\x07", b"Pinned lines")
        self.expect(b"fetchit(1)")
        self.press(b"\r", b"Line 99 of 102")
        self.expect(b"SEE ALSO")
        self.expect(b"listit(1)")
        self.press(b"\x07", b"Pinned lines")
        self.expect(b"fetchit(1)")
        self.press(b"d", b"No pinned lines")
        self.press(b"\x1b", b"Line 99 of 102")
        self.expect(b"listit(1)")
        self.press(b"t", b"Options and terms")
        self.expect(b"--output=file")
        self.press(b"\x1b[B\r", b"Line 24 of 102")
        self.expect(b"Write to file instead")
        os.write(self.master, b"\x11")
        self.expect_exit()

    def test_changed_pin_reopens_revised_manual_from_the_start(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        root = Path(directory.name).resolve()
        (root / "whatis").write_text("edition(1) - changing manual\n")
        (root / "man1").mkdir()
        page = root / "man1/edition.1"
        original = ("EDITION(1)\n\nNAME\n       edition - old version\n" +
                    "       Details.\n" * 27 + "       old closing line\n")
        page.write_text(original)
        self.start("browse", *UNCONFINED, "--manpath", str(root), "edition(1)")
        self.expect(b"indexed")
        self.press(b"\r", b"Line 1 of 32")
        self.expect(b"edition - old version")
        self.press(b"G", b"Line 32 of 32")
        self.expect(b"old closing line")
        self.press(b"m", b"Pinned line 32")
        self.press(b"\x0e", b"Ask a question or describe a task")
        # Keep the path, byte length and line count identical within the cache lifetime.
        page.write_text(original.replace("old", "new"))
        self.press(b"\x07", b"Pinned lines")
        self.expect(b"old closing line")
        os.write(self.master, b"\r")
        self.assertNotIn(b"Line 32 of 32", self.expect(b"Line 1 of 32"))
        self.expect(b"edition - new version")
        self.expect(b"Manual changed. Check the pinned line again.")
        os.write(self.master, b"\x11")
        self.expect_exit()

    def test_escape_returns_from_a_missing_related_manual(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        root = Path(directory.name).resolve()
        (root / "whatis").write_text("origin(1) - starting manual\n")
        (root / "man1").mkdir()
        (root / "man1/origin.1").write_text(
            "ORIGIN(1)\n\nNAME\n       origin - starting manual\n\nSEE ALSO\n       absent(1)\n"
        )
        self.start("browse", *UNCONFINED, "--manpath", str(root), "origin(1)")
        self.expect(b"indexed")
        self.press(b"\r", b"Line 1 of 7")
        self.press(b"G", b"Line 7 of 7")
        self.expect(b"absent(1)")
        self.press(b"r", b"Related manuals")
        self.expect(b"absent(1)")
        self.press(b"\r", b"Manual unavailable")
        self.press(b"\x1b", b"Line 7 of 7")
        self.expect(b"absent(1)")
        self.press(b"g", b"Line 1 of 7")
        self.expect(b"origin - starting manual")
        os.write(self.master, b"\x11")
        self.expect_exit()



if __name__ == "__main__":
    unittest.main(verbosity=2)
