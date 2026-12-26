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

from harness import BUILD, Session, UNCONFINED, assert_stopped, wait_pids


class TerminalTests(unittest.TestCase):
    def resize(self, rows, columns):
        fcntl.ioctl(self.slave, termios.TIOCSWINSZ, struct.pack("HHHH", rows, columns, 0, 0))

    def start(self, *args, size=(24, 100)):
        self.master, self.slave = os.openpty()
        self.addCleanup(os.close, self.master)
        self.addCleanup(os.close, self.slave)
        self.resize(*size)
        self.original = termios.tcgetattr(self.slave)
        self.blocking = os.get_blocking(self.slave)
        self.process = subprocess.Popen(
            [str(BUILD / "test-server"), *args], stdin=self.slave, stdout=self.slave,
            stderr=subprocess.PIPE, env=dict(os.environ, TERM="xterm-256color", NO_COLOR="1"),
        )
        self.addCleanup(self.cleanup_process)
        self.pending = b""
        self.expect(b"Manwise")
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
        self.assertNotRegex(self.pending, rb"\x1b\[[0-9;]*[34]8;[25];")
        before, _, self.pending = self.pending.partition(text)
        return before

    def press(self, keys, result):
        while keys:
            keys = keys[os.write(self.master, keys):]
        self.expect(result)

    def test_home_modes_and_browsing(self):
        self.start("browse", *UNCONFINED)
        home = self.expect(b"indexed")
        os.write(self.master, b"\t")
        # The catalogue stays hidden until the user asks to browse.
        self.assertNotIn(b"a manual page for tests", home + self.expect(b"Check a command"))
        self.press(b"\x1b", b"Search manuals")
        for key in (b"\x1b[B", b"\r"):  # Down or Enter on an empty search.
            self.press(key, b"a manual page for tests")
            self.press(b"\x0e", b"Search manuals")  # Ctrl+N
        os.write(self.master, b"\x11")
        self.expect_exit()

    def test_command_palette(self):
        self.start("browse", *UNCONFINED)
        self.expect(b"indexed")
        self.press(b"\x10", b"Commands")  # Ctrl+P
        for action in (b"New search", b"Check a command", b"Browse manuals",
                       b"Refresh index", b"Keyboard shortcuts", b"Quit"):
            self.expect(action)
        self.press(b"\x1b", b"Search manuals")
        # Select Browse manuals with the arrows, then invoke actions by number.
        self.press(b"\x10", b"Browse manuals")
        self.press(b"\x1b[B\x1b[B\r", b"a manual page for tests")
        self.press(b"\x10", b"New search")
        self.press(b"1", b"Search manuals")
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
        self.press(b"test", b"catalogue entry")
        self.press(b"\r", b"TEST(1)")
        self.resize(40, 100)
        self.process.send_signal(signal.SIGWINCH)
        self.expect(b"taller window")
        self.press(b"/--beta\r", b"Match 1/1")
        self.expect(b"Second option")
        os.write(self.master, b"\x11")  # Ctrl+Q
        self.expect_exit()

    def test_initial_query_and_back(self):
        self.start("browse", *UNCONFINED, "demo")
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
        self.press(b"hang\r", b"Opening manual")
        self.expect(b"Quit")  # Drain the frame before waiting on the fixture.
        pids = wait_pids(directory.name)
        self.press(b"\x0etest\r", b"test")  # Ctrl+N starts a new search.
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


if __name__ == "__main__":
    unittest.main(verbosity=2)
