"""Offline terminal tests with both agent commands replaced by local fixtures."""
import json
import os
from pathlib import Path
import re
import shlex
import signal
import sys
import tempfile
import unittest

from harness import UNCONFINED, assert_stopped, wait_pids
import test_terminal


STUB = r"""
import json
import os
from pathlib import Path
import sys
import time

root = Path(__file__).parent
provider = Path(sys.argv[1]).name
with (root / "starts").open("a") as starts:
    print(provider, file=starts)
prompt = sys.stdin.buffer.read().decode("utf-8")
(root / "turn").write_text(json.dumps({
    "args": sys.argv[2:], "prompt": prompt, "cwd": os.getcwd(),
}))
mode = (root / "mode").read_text()
if mode == "stall":
    child = os.fork()
    if child:
        (root / "pids").write_text(f"{os.getpid()} {child}")
    time.sleep(20)
    os._exit(3)
if mode == "fail":
    print("PRIVATE ERROR DETAILS", file=sys.stderr)
    print("UNFINISHED ANSWER")
    sys.exit(3)
if mode == "propose":
    print("COMMAND pwd extra")
if mode == "pwd":
    print("pwd")
    sys.exit(0)
print("\x1b]2;UNTRUSTED TITLE\x07SCRIPTED ACTIVE " + provider)
"""


class AgentTests(unittest.TestCase):
    # Reuse the PTY helpers without inheriting or collecting the browser tests.
    resize = test_terminal.TerminalTests.resize
    start = test_terminal.TerminalTests.start
    cleanup_process = test_terminal.TerminalTests.cleanup_process
    expect = test_terminal.TerminalTests.expect
    expect_exit = test_terminal.TerminalTests.expect_exit
    press = test_terminal.TerminalTests.press

    def launch(self, *args, mode="answer"):
        # Keep the complete executable path visible on the review screen.
        directory = tempfile.TemporaryDirectory(dir="/tmp")
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name).resolve()
        self.assertNotIn(":", str(self.root))
        self.starts = self.root / "starts"
        self.sent = []
        (self.root / "mode").write_text(mode)
        script = self.root / "stub.py"
        script.write_text(STUB)
        # Use absolute paths for the interpreter. Never inherit a real
        # provider, home directory, configuration or account variables.
        command = shlex.join([sys.executable, "-I", "-S", str(script)])
        for name in ("codex", "claude"):
            program = self.root / name
            program.write_text(f'#!/bin/sh\nexec {command} "$0" "$@"\n')
            program.chmod(0o700)
            self.assertTrue(os.access(program, os.X_OK))
        self.start("browse", *UNCONFINED, *args,
                   env={"PATH": str(self.root), "HOME": str(self.root), "LANG": "C.UTF-8"})
        self.expect(b"indexed")

    def choose(self, keys=b"\r"):
        self.press(b"@", b"Choose an agent")
        self.expect(b"@codex")
        self.expect(b"@claude")
        self.press(keys, b"Ask a question")
        self.assertFalse(self.starts.exists())

    def review(self, provider, text):
        self.press(text.encode() + b"\r", b"Review before sending")
        # Never send unless the UI resolved this exact fixture.
        self.expect(os.fsencode(self.root / provider))
        self.assertEqual(self.starts.read_text().splitlines() if self.starts.exists() else [], self.sent)

    def send(self, provider, question):
        os.write(self.master, b"\x13")  # Ctrl+S
        before = self.expect(b"SCRIPTED ACTIVE " + provider.encode())
        self.assertNotIn(b"UNTRUSTED TITLE", before)
        self.sent.append(provider)
        self.assertEqual(self.starts.read_text().splitlines(), self.sent)
        turn = json.loads((self.root / "turn").read_text())
        self.assertIn(question, turn["prompt"])
        self.assertNotIn(question, " ".join(turn["args"]))
        self.assertLessEqual(len(turn["prompt"].encode()), 16384)
        self.assertNotEqual(Path(turn["cwd"]), Path.cwd())
        self.assertFalse(Path(turn["cwd"]).exists())
        return turn

    def quit_browser(self):
        os.write(self.master, b"\x11")
        self.expect_exit()

    def test_review_edit_and_send_to_codex(self):
        self.launch()
        self.choose()
        self.review("codex", "Private question")
        self.expect(b"Private question")
        self.press(b"\x1b", b"Ask a question")
        self.review("codex", " --timeout-ms 9")
        turn = self.send("codex", "Private question --timeout-ms 9")
        self.assertNotIn("Private question", " ".join(turn["args"]))
        self.assertIn("--ephemeral", turn["args"])
        self.assertIn("read-only", turn["args"])
        self.assertNotIn("a manual page for tests", turn["prompt"])
        self.press(b"\x1b", b"Find a tool")
        self.quit_browser()

    def test_reader_sends_excerpt_to_claude_and_returns(self):
        self.launch("demo(1)")
        self.press(b"\r", b"DEMO(1)")
        self.choose(b"\x1b[B\t")
        self.review("claude", "Explain hidden entries")
        self.expect(b"demo - a page for tests")
        turn = self.send("claude", "Explain hidden entries")
        self.assertIn("--no-session-persistence", turn["args"])
        self.assertIn("demo - a page for tests", turn["prompt"])
        self.assertIn("Reads each file and prints a summary.", turn["prompt"])
        self.assertNotIn("Include hidden entries.", turn["prompt"])  # Beyond line 12.
        for value in (turn["prompt"], " ".join(turn["args"])):
            self.assertNotIn(str(Path.cwd()), value)
            self.assertNotIn("man1/demo.1", value)
        self.press(b"\x1b", b"DEMO(1)")
        self.quit_browser()

    def test_new_search_discards_an_unsent_review(self):
        self.launch()
        self.choose()
        self.review("codex", "Leave unsent")
        # A pasted Ctrl+S must never count as approval.
        self.press(b"\x1b[200~\x13\x1b[201~", b"Review before sending")
        self.press(b"\x0e", b"Find a tool")  # Ctrl+N
        self.press(b"demo(1)\r", b"DEMO(1)")
        self.quit_browser()
        self.assertFalse(self.starts.exists())

    def test_small_window_never_edits_or_sends_an_unseen_question(self):
        self.launch()
        self.choose()
        self.review("codex", "Visible draft")
        self.press(b"\x1b", b"Ask a question")
        self.resize(8, 38)
        self.process.send_signal(signal.SIGWINCH)
        self.expect(b"Resize to 40")
        for key in (b"x", b"\r", b"\x13"):
            self.press(key, b"Resize to 40")
        self.resize(24, 100)
        self.process.send_signal(signal.SIGWINCH)
        self.expect(b"Ask a question")
        self.review("codex", " restored")
        self.expect(b"Visible draft restored")
        self.quit_browser()
        self.assertFalse(self.starts.exists())

    def test_context_off_and_reviewed_follow_up(self):
        self.launch("demo(1)")
        self.press(b"\r", b"DEMO(1)")
        self.choose(b"claude\r")
        self.press(b"\t", b"Manual context off")
        self.review("claude", "First question")
        first = self.send("claude", "First question")
        self.assertNotIn("Local reference", first["prompt"])
        self.assertNotIn("demo - a page for tests", first["prompt"])
        self.press(b"\r", b"Ask a question")
        self.review("claude", "Second question")
        self.expect(b"First question")
        self.expect(b"SCRIPTED ACTIVE claude")
        second = self.send("claude", "Second question")
        self.assertIn("First question", second["prompt"])
        self.assertIn("SCRIPTED ACTIVE claude", second["prompt"])
        self.assertNotIn("UNTRUSTED TITLE", second["prompt"])
        self.assertNotIn("demo - a page for tests", second["prompt"])
        self.quit_browser()

    def test_suggestion_with_extra_argument_is_copy_only(self):
        self.launch(mode="propose")
        self.choose()
        self.review("codex", "Where am I?")
        self.send("codex", "Where am I?")
        self.press(b"\x12", b"Copy only")  # Ctrl+R
        self.press(b"\r", b"Ask a question")
        self.quit_browser()

    def test_bare_pwd_requires_review_and_returns_to_answer(self):
        self.launch(mode="pwd")
        self.choose(b"codex ")
        self.review("codex", "Where am I?")
        self.expect(b"^S Send")
        os.write(self.master, b"\x13")
        self.assertIn(b"pwd", self.expect(b"^R Review"))
        self.press(b"\x12", b"Review local command")
        self.expect(b"/bin/pwd")
        self.expect(b"Enter Run")
        os.write(self.master, b"\r")
        # The screen may wrap a long working directory across several rows.
        output = re.sub(rb"\x1b\[[0-9;]*[Hm]", b"", self.expect(b"Esc back"))
        self.assertIn(os.fsencode(Path.cwd()), output)
        self.press(b"\x1b", b"@codex")
        self.expect(b"pwd")
        self.expect(b"^R Review")
        self.assertEqual(self.starts.read_text().splitlines(), ["codex"])
        self.quit_browser()

    def test_escape_stops_both_agent_processes(self):
        self.launch(mode="stall")
        self.choose()
        self.review("codex", "Cancelable")
        os.write(self.master, b"\x13")
        pids = wait_pids(self.root)
        self.press(b"\x1b", b"Ask a question")
        assert_stopped(self, pids)
        self.assertEqual(self.starts.read_text().splitlines(), ["codex"])
        self.quit_browser()

    def test_error_keeps_diagnostics_private_and_does_not_switch_provider(self):
        self.launch(mode="fail")
        self.choose(b"\x1b[B\r")
        self.review("claude", "Unavailable")
        os.write(self.master, b"\x13")
        frame = self.expect(b"Agent failed")
        frame += self.expect(b"The AI agent did not return an answer.")
        self.assertNotIn(b"PRIVATE ERROR DETAILS", frame)
        self.assertNotIn(b"UNFINISHED ANSWER", frame)
        self.assertEqual(self.starts.read_text().splitlines(), ["claude"])
        self.quit_browser()


if __name__ == "__main__":
    unittest.main(verbosity=2)
