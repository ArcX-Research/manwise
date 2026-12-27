"""Offline terminal tests with both agent commands replaced by local fixtures."""
import json
import os
from pathlib import Path
import re
import select
import shlex
import shutil
import signal
import sys
import tempfile
import time
import unittest

from harness import BUILD, UNCONFINED, Session, assert_stopped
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
if mode == "slow":
    time.sleep(0.7)
if mode == "large":
    print("First reply line")
    print(("x" * 49 + "\n") * 1024, end="")
    print("Last reply line", flush=True)
    (root / "completed").touch()
    sys.exit(0)
if mode in ("stall", "inherited"):
    if mode == "stall":
        print("incomplete " * 4096, flush=True)
    child = os.fork()
    if child:
        (root / "pids").write_text(f"{os.getpid()} {child}")
        if mode == "inherited":
            print("Complete reply", flush=True)
            sys.exit(0)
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
if mode in ("long", "oversize"):
    print("printf '%s' '" + "x" * (4000 if mode == "long" else 5000) + "' --end")
    sys.exit(0)
if mode == "check":
    print("test --beta")
    sys.exit(0)
print("\x1b]2;UNTRUSTED TITLE\x07SCRIPTED ACTIVE " + provider)
"""


def click_label(case, label, frame=None):
    """Click the last word of a label using the field's actual terminal position."""
    before = case.expect(label) if frame is None else frame[:frame.index(label)]
    positions = list(re.finditer(rb"\x1b\[(\d+);(\d+)H", before))
    case.assertTrue(positions, label)
    last = positions[-1]
    row, col = map(int, last.groups())
    # These labels and their prefixes use one cell per character.
    prefix = re.sub(rb"\x1b\[[0-9;]*m", b"", before[last.end():])
    col += len(prefix.decode()) + len(label) - 2
    return f"\x1b[<0;{col};{row}M\x1b[<0;{col};{row}m".encode()


def fixture_failure(case, reason):
    starts = case.starts.read_text().splitlines() if case.starts.exists() else []
    case.fail(f"{reason} before the fixture reported its process IDs. "
              f"Started providers {starts}, prompt received {(case.root / 'turn').exists()}, "
              f"browser exit {case.process.poll()}. Check fixture startup and fork under load.")


def wait_for_agent(case):
    """Drain progress redraws so a full PTY cannot block the browser."""
    marker = case.root / "pids"
    deadline = time.monotonic() + 10
    output, case.pending = case.pending, b""
    while True:
        if b"Agent failed" in output:
            fixture_failure(case, "Agent failed")
        if marker.exists():
            pids = marker.read_text().split()
            if len(pids) == 2:
                return [int(pid) for pid in pids]
        if case.process.poll() is not None:
            fixture_failure(case, "Browser exited")
        left = deadline - time.monotonic()
        if left <= 0:
            fixture_failure(case, "Timed out")
        if select.select([case.master], [], [], min(left, 0.05))[0]:
            output = output[-32:] + os.read(case.master, 65536)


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
        self.server_args = ["serve", *UNCONFINED]
        for i in range(0, len(args), 2):
            if not args[i].startswith("--") or args[i] == "--":
                break
            self.server_args.extend(args[i:i + 2])
        (self.root / "mode").write_text(mode)
        script = self.root / "stub.py"
        script.write_text(STUB)
        # Use absolute paths for the interpreter. Never inherit a real
        # provider, home directory, configuration or account variables.
        command = shlex.join([sys.executable, "-I", "-S", str(script)])
        self.env = {"PATH": str(self.root), "HOME": str(self.root), "LANG": "C.UTF-8"}
        for name in ("codex", "claude"):
            program = self.root / name
            program.write_text(f'#!/bin/sh\nexec {command} "$0" "$@"\n')
            program.chmod(0o700)
            self.assertEqual(shutil.which(name, path=self.env["PATH"]), str(program))
        self.start("browse", *UNCONFINED, *args, env=self.env)
        self.expect(b"indexed")

    def choose(self, keys=b"\r\r"):
        self.press(b"@", b"Choose an agent")
        os.write(self.master, keys)
        picker = self.expect(b"Ask a question")
        self.assertFalse(self.starts.exists())
        return picker

    def picker(self, keys):
        """Read a single picker redraw so hidden rows cannot match an old frame."""
        self.press(keys, b"Choose an agent")
        return self.expect(b"\x1b[?2026l")

    def review(self, provider, text, model=None):
        # Start with a short summary. A second Ctrl-V shows the exact prompt.
        self.press(text.encode() + b"\x16", b"Review before sending")
        executable = os.fsencode(self.root / provider)
        summary = self.expect(b"^V Full prompt")
        self.assertIn(b"History", summary)
        self.assertNotIn(executable, summary)
        self.press(b"\x16", b"Review before sending")
        review = self.expect(executable)
        if model:
            review += self.expect(b"Enter Send")
            self.assertIn(model.encode(), review)
        self.assertEqual(self.starts.read_text().splitlines() if self.starts.exists() else [], self.sent)

    def registration(self, provider, args, model, effort):
        # Check the entire invocation so tool restrictions or permission
        # overrides cannot silently creep in alongside model preferences.
        expected = (["exec", "--ephemeral", "--skip-git-repo-check", "--color", "never", "-c"]
                    if provider == "codex" else
                    ["-p", "--no-session-persistence", "--input-format", "text",
                     "--output-format", "text", "--mcp-config"])
        self.assertEqual(args[:len(expected)], expected)
        self.assertGreater(len(args), len(expected))
        config = args[len(expected)]
        expected.append(config)
        if provider == "codex":
            # The inline TOML table uses a JSON string and string array.
            match = re.fullmatch(r'mcp_servers\.manwise_local=\{command=(.*),args=(\[.*\])\}', config)
            self.assertIsNotNone(match, config)
            server = {"command": json.loads(match[1]), "args": json.loads(match[2])}
        else:
            parsed = json.loads(config)
            server = parsed["mcpServers"]["manwise_local"]
            self.assertEqual(parsed, {"mcpServers": {"manwise_local": server}})
            expected.extend(["--allowedTools", "mcp__manwise_local__*"])
        if model:
            expected.extend(["--model", model])
        if effort:
            expected.extend(["-c", f'model_reasoning_effort="{effort}"'] if provider == "codex"
                            else ["--effort", effort])
        if provider == "codex":
            expected.append("-")
        self.assertEqual(args, expected)
        self.assertEqual(server, {"command": str(BUILD / "test-server"), "args": self.server_args})
        return server

    def send(self, provider, question, model=None, *, keys=b"\r", effort=None, marker=None):
        os.write(self.master, keys)
        # An earlier answer remains visible while editing. Only accept a
        # reply after the new send has cleared the field.
        self.assertNotIn(b"Review before sending", self.expect(b"Waiting for reply"))
        marker = marker or b"SCRIPTED ACTIVE " + provider.encode()
        before = self.expect(marker)
        self.reply = before.rsplit(b"\x1b[?2026h", 1)[-1] + marker + self.expect(b"\x1b[?2026l")
        self.assertNotIn(b"UNTRUSTED TITLE", self.reply)
        self.assertIn(b"Follow up", self.reply)
        self.sent.append(provider)
        self.assertEqual(self.starts.read_text().splitlines(), self.sent)
        turn = json.loads((self.root / "turn").read_text())
        turn["server"] = self.registration(provider, turn["args"], model, effort)
        self.assertIn(question, turn["prompt"])
        self.assertTrue(turn["prompt"].startswith("Help with a terminal task. Use manwise"))
        self.assertIn("manwise_local", turn["prompt"])
        self.assertNotIn("Do not use tools", turn["prompt"])
        self.assertLessEqual(len(turn["prompt"].encode()), 16384)
        self.assertEqual(Path(turn["cwd"]), Path.cwd())
        return turn

    def quit_browser(self):
        os.write(self.master, b"\x11")
        self.expect_exit()

    def cache_models(self, models=None):
        cache = self.root / ".codex" / "models_cache.json"
        cache.parent.mkdir(mode=0o700)
        if models is None:
            models = [
                {"slug": "shadow-v1", "display_name": "Shadow", "visibility": "hide", "priority": 0},
                {"slug": "night-astra-v2", "display_name": "Astra", "visibility": "list", "priority": 2},
                {"slug": "nova-v3", "display_name": "Nova", "visibility": "list", "priority": 1},
            ]
        cache.write_text(json.dumps({"models": models}))
        cache.chmod(0o600)
        return cache

    def test_typing_on_answer_starts_follow_up_without_an_extra_enter(self):
        self.launch()
        self.choose()
        self.send("codex", "First message", keys=b"First message\r")
        os.write(self.master, b"Can you clarify?")
        draft = self.expect(b"Can you clarify?") + self.expect(b"\x1b[?2026l")
        self.assertIn(b"SCRIPTED ACTIVE codex", draft)
        self.assertEqual(self.starts.read_text().splitlines(), ["codex"])
        turn = self.send("codex", "Can you clarify?")
        self.assertIn("Can you clarify?", turn["prompt"].splitlines())
        self.assertIn("First message", turn["prompt"])
        self.assertIn("SCRIPTED ACTIVE codex", turn["prompt"])
        self.quit_browser()

    def test_run_it_yourself_sends_command_context_to_the_same_agent(self):
        self.launch(mode="pwd")
        self.choose()
        self.send("codex", "Show my working directory", keys=b"Show my working directory\r", marker=b"^R Review")
        self.assertIn(b"pwd", self.reply)
        (self.root / "mode").write_text("answer")
        turn = self.send("codex", "run it yourself", keys=b"run it yourself\r")
        prompt = turn["prompt"]
        self.assertIn("User: Show my working directory\nAI agent: pwd\n", prompt)
        self.assertTrue(prompt.endswith("Question\nrun it yourself\n"))
        self.quit_browser()

    def follow_up_on_code(self, mode):
        self.launch(mode=mode)
        self.choose()
        self.send("codex", "Make a command", keys=b"Make a command\r", marker=b"^Y Copy")
        (self.root / "mode").write_text("answer")
        prompt = self.send("codex", "run it", keys=b"run it\r")["prompt"]
        self.quit_browser()
        return prompt

    def test_run_follow_up_receives_the_complete_command(self):
        prompt = self.follow_up_on_code("long")
        self.assertIn("printf '%s' '" + "x" * 4000 + "' --end\n", prompt)

    def test_run_follow_up_omits_oversize_code_instead_of_truncating(self):
        prompt = self.follow_up_on_code("oversize")
        self.assertIn("Reply omitted", prompt)
        self.assertNotIn("printf '%s'", prompt)

    def test_both_agents_receive_working_manwise_registration_with_host_options(self):
        with tempfile.TemporaryDirectory() as tmp:
            manuals = Path(tmp).resolve() / 'Local "quoted" manuals'
            (manuals / "man1").mkdir(parents=True)
            (manuals / "whatis").write_text("orbit(1) - offline fixture\n")
            (manuals / "man1/orbit.1").write_text("ORBIT(1)\n\nNAME\n    orbit - offline fixture\n")
            self.launch("--manpath", str(manuals), "--source-trust", "any", "--timeout-ms", "4000")
            self.choose()
            for provider in ("codex", "claude"):
                with self.subTest(provider=provider):
                    if provider == "claude":
                        self.press(b"\x10claude\r", b"Ask a question")
                    turn = self.send(provider, "Hello", keys=b"Hello\r")
                    server = turn["server"]
                    with Session(binary=server["command"], args=server["args"], env=self.env) as session:
                        page = session.tool("read_manual", topic="orbit", section="1")
                        self.assertFalse(page["isError"], page)
                        self.assertIn("orbit - offline fixture", page["structuredContent"]["text"])
            self.quit_browser()

    def test_explain_topic_includes_its_local_manual_without_paths_or_command_list(self):
        self.launch()
        self.choose()
        turn = self.send("codex", "explain demo", keys=b"explain demo\r")
        prompt = turn["prompt"]
        self.assertIn("Local reference", prompt)
        self.assertIn("demo(1)", prompt)
        self.assertIn("Reads each file and prints a summary.", prompt)
        for private in (str(Path.cwd()), str(self.root), "man1/demo.1"):
            self.assertNotIn(private, prompt)
        self.assertNotIn("Prefer these commands", prompt)
        self.quit_browser()

    def launch_search_manuals(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        manuals = Path(directory.name).resolve()
        (manuals / "whatis").write_text(
            "find(1) - walk a file hierarchy\n"
            "grep(1) - print lines matching a pattern\n"
            "snmptable(1) - retrieve a table and display it\n"
        )
        pages = manuals / "man1"
        pages.mkdir()
        # A mention in the synopsis cannot supply the definition. Put it
        # beyond the opening twelve lines returned by a plain page lookup.
        definition = "Match the last component of the pathname against the supplied pattern."
        (pages / "find.1").write_text(
            "FIND(1)\n\nNAME\n       find - walk a file hierarchy\n\n"
            "SYNOPSIS\n       find path -name pattern\n\nDESCRIPTION\n"
            "       Visit every entry below the starting path.\n"
            "       Evaluate each expression for every entry.\n"
            "       Print matching entries by default.\n\nOPTIONS\n"
            f"       -name pattern\n              {definition}\n"
        )
        (pages / "grep.1").write_text(
            "GREP(1)\n\nNAME\n       grep - print lines matching a pattern\n\n"
            "DESCRIPTION\n       Read each input file and print matching lines.\n"
        )
        self.launch("--manpath", str(manuals))
        self.choose()
        return manuals, definition

    def test_pronoun_follow_up_reuses_the_option_instead_of_searching_for_it(self):
        _, definition = self.launch_search_manuals()
        self.send("codex", "hello", keys=b"hello\r")
        question = "what does it do?"
        prompt = self.send("codex", question, keys=question.encode() + b"\r")["prompt"]
        self.assertNotIn("Local reference", prompt)
        self.send("codex", "find -name", keys=b"find -name\r")
        prompt = self.send("codex", question, keys=question.encode() + b"\r")["prompt"]
        self.assertIn(definition, prompt)
        self.assertNotIn("snmptable", prompt)
        prompt = self.send("codex", "what does grep do?", keys=b"what does grep do?\r")["prompt"]
        self.assertIn("grep(1)", prompt)
        self.assertNotIn(definition, prompt)
        self.quit_browser()

    def test_cancelled_preview_does_not_replace_the_previous_manual_or_option(self):
        _, definition = self.launch_search_manuals()
        prompt = self.send("codex", "find -name", keys=b"find -name\r")["prompt"]
        self.assertIn(definition, prompt)
        self.press(b"grep\x16", b"Review before sending")
        self.assertIn(b"grep(1)", self.expect(b"Esc Edit"))
        os.write(self.master, b"\x1b")
        restored = self.expect(b"Enter Send").rsplit(b"\x1b[?2026h", 1)[-1]
        self.assertIn(b"grep", restored)
        self.assertIn(b"find(1)", restored)
        self.assertIn(b"SCRIPTED ACTIVE codex", restored)
        self.assertNotIn(b"grep(1)", restored)
        follow_up = self.send("codex", "why?", keys=b"\x15why?\r")["prompt"]
        self.assertIn("find(1)", follow_up)
        self.assertIn(definition, follow_up)
        self.assertNotIn("grep(1)", follow_up)
        self.quit_browser()

    def test_search_clarifications_keep_the_option_definition_until_the_task_changes(self):
        manuals, definition = self.launch_search_manuals()
        for question in ("command to search files", "by filename",
                         "just share the command, do not worry about text"):
            with self.subTest(question=question):
                prompt = self.send("codex", question, keys=question.encode() + b"\r")["prompt"]
                self.assertIn("Local reference", prompt)
                self.assertIn("find(1)", prompt)
                self.assertIn("-name pattern", prompt)
                self.assertIn(definition, prompt)
                self.assertNotIn(str(manuals), prompt)
        question = "search file contents for ALERT"
        prompt = self.send("codex", question, keys=question.encode() + b"\r")["prompt"]
        self.assertIn("grep(1)", prompt)
        self.assertIn("Read each input file and print matching lines.", prompt)
        self.assertNotIn(definition, prompt)
        question = "command to search in a file"
        prompt = self.send("codex", question, keys=question.encode() + b"\r")["prompt"]
        self.assertIn("grep(1)", prompt)
        self.assertNotIn(definition, prompt)
        greeting = self.send("codex", "hello", keys=b"hello\r")
        self.assertNotIn("Local reference", greeting["prompt"])
        self.press(b"\t", b"Excerpt off")
        off = self.send("codex", "command to search files", keys=b"command to search files\r")
        self.assertNotIn("Local reference", off["prompt"])
        self.assertNotIn(definition, off["prompt"])
        self.quit_browser()

    def test_follow_up_keeps_the_last_three_exchanges(self):
        self.launch()
        self.choose()
        messages = ("Turn alpha", "Turn beta", "Turn gamma", "Turn delta", "Turn epsilon")
        for i, message in enumerate(messages):
            turn = self.send("codex", message, keys=message.encode() + b"\r")
            for earlier in messages[max(0, i - 3):i]:
                self.assertIn(earlier, turn["prompt"])
            for expired in messages[:max(0, i - 3)]:
                self.assertNotIn(expired, turn["prompt"])
        self.quit_browser()

    def test_empty_enter_and_paste_keep_answer_without_submitting(self):
        self.launch()
        self.choose()
        self.send("codex", "Original", keys=b"Original\r")
        os.write(self.master, b"\r")
        empty = self.expect(b"\x1b[?2026l")
        self.assertIn(b"Edit", empty)
        self.assertIn(b"SCRIPTED ACTIVE codex", empty)
        self.assertIn(b"Follow up", empty)
        os.write(self.master, b"\x1b[D\x1b[C\x1b[200~Pasted draft\x1b[201~")
        draft = self.expect(b"Pasted draft") + self.expect(b"\x1b[?2026l")
        self.assertIn(b"SCRIPTED ACTIVE codex", draft)
        self.assertEqual(self.starts.read_text().splitlines(), ["codex"])
        turn = self.send("codex", "Pasted draft")
        self.assertIn("Pasted draft", turn["prompt"].splitlines())
        self.quit_browser()

    def test_click_on_answer_prompt_edits_original_at_a_wide_character(self):
        self.launch()
        self.choose()
        self.send("codex", "te漢st", keys="te漢st\r".encode())
        os.write(self.master, click_label(self, b"You", self.reply))
        recalled = self.expect(b"\x1b[?2026l")
        self.assertIn("te漢st".encode(), recalled)
        # The prompt starts at column 19. Its third character spans 21–22.
        self.press(b"\x1b[<0;23;11M\x1b[<0;23;11mX", "te漢Xst".encode())
        turn = self.send("codex", "te漢Xst")
        self.assertNotIn("SCRIPTED ACTIVE codex", turn["prompt"])
        self.quit_browser()

    def test_drag_copies_then_replaces_text_in_scrolled_question(self):
        self.launch()
        self.choose()
        prefix = "abc " * 35
        self.press(b"\x1b[200~" + prefix.encode() + b"foo end\x1b[201~", b"foo end")
        # The cursor sits immediately after the visible suffix, even when scrolled.
        tail = self.expect(b"\x1b[?2026l")
        row, cursor = map(int, re.findall(rb"\x1b\[(\d+);(\d+)H", tail)[-1])
        start = cursor - len("foo end")
        stop = start + len("foo")
        drag = (f"\x1b[<0;{start};{row}M\x1b[<32;{stop};{row}M"
                f"\x1b[<0;{stop};{row}m").encode()
        self.press(drag, b"\x1b]52;c;Zm9v\x07")  # Only "foo".
        self.press(b"bar", b"bar end")
        self.send("codex", prefix + "bar end")
        self.quit_browser()

    def test_shift_left_copies_question_selection_and_typing_replaces_it(self):
        self.launch()
        self.choose()
        self.press(b"Replace foo", b"Replace foo")
        os.write(self.master, b"\x1b[1;2D" * 3)
        self.expect(b"\x1b]52;c;Zm9v\x07")  # Only "foo".
        self.press(b"bar", b"Replace bar")
        self.send("codex", "Replace bar")
        self.quit_browser()

    def test_rejected_paste_preserves_question_selection_for_next_paste(self):
        self.launch()
        self.choose()
        self.press(b"Keep old text", b"Keep old text")
        os.write(self.master, b"\x1b[D" * 5 + b"\x1b[1;2D" * 3)
        self.press(b"\x1b[200~two\nlines\x1b[201~", b"Paste one line")
        self.press(b"\x1b[200~new\x1b[201~", b"Keep new text")
        self.send("codex", "Keep new text")
        self.quit_browser()

    def test_wrapped_row_arrows_and_deletion_preserve_the_question(self):
        self.launch()
        self.choose()
        draft = b"a" * 65 + b"b" * 65 + b"tail"
        self.press(b"\x1b[200~" + draft + b"\x1b[201~", b"tail")
        self.press(b"\x1b[AX", b"bbbbXbbb")
        self.press(b"\x1b[B\x1b[D\x1b[D\x1b[1;2F", b"Esc Deselect")
        self.press(b"\x7f", b"bta")
        expected = "a" * 65 + "bbbbX" + "b" * 61 + "ta"
        self.assertIn(expected, self.send("codex", expected)["prompt"].splitlines())
        self.quit_browser()

    def test_shift_selection_treats_combining_marks_and_wide_text_as_units(self):
        self.launch()
        self.choose()
        self.press("Start 界e\u0301".encode(), "界e\u0301".encode())
        self.press(b"\x1b[1;2D\x1b[1;2D", b"Esc Deselect")
        self.press(b"\x1b[3~", b"Start ")
        self.press(b"again", b"Start again")
        self.send("codex", "Start again")
        self.quit_browser()

    def test_up_recalls_original_prompt_for_left_and_ctrl_a_edits(self):
        self.launch()
        self.choose()
        self.send("codex", "Plan?", keys=b"Plan?\r")
        self.press(b"\x1b[A\x1b[Ds", b"Plans?")
        self.send("codex", "Plans?")
        self.press(b"\x1b[A\x01Any ", b"Any Plans?")
        self.send("codex", "Any Plans?")
        self.quit_browser()

    def test_effort_is_preserved_for_a_model_and_reset_when_switching(self):
        self.launch()
        self.cache_models([{"slug": slug, "visibility": "list", "supported_reasoning_levels":
                            [{"effort": "low"}, {"effort": "high"}]} for slug in ("nova-v3", "astra-v2")])
        self.choose(b"nova\t\r")
        self.send("codex", "First message", "nova-v3", keys=b"First message\r", effort="low")
        self.press(b"\x0e", b"Ask a question or describe a task")
        self.send("codex", "Another message", "nova-v3", keys=b"Another message\r", effort="low")
        self.press(b"\x0e", b"Ask a question or describe a task")
        self.press(b"@", b"Choose an agent")
        self.press(b"astra\r", b"Ask a question")
        self.send("codex", "New model", "astra-v2", keys=b"New model\r")
        self.quit_browser()

    def test_empty_question_shortcuts_change_model_and_search_manuals(self):
        self.launch()
        self.cache_models()
        self.choose()
        self.press(b"@", b"Choose an agent")
        os.write(self.master, b"astra\r")
        editor = self.expect(b"Ask a question").rsplit(b"\x1b[?2026h", 1)[-1]
        self.assertIn(b"night-astra-v2", editor)
        self.press(b"/demo", b"a manual page for tests")
        self.press(b"\r", b"DEMO(1)")
        self.quit_browser()
        self.assertFalse(self.starts.exists())

    def test_pasted_id_selects_a_model_deep_in_a_large_catalog(self):
        self.launch()
        self.cache_models([{"slug": f"orbit-{i:04}", "display_name": f"Orbit {i}",
                            "visibility": "list", "priority": i} for i in range(2500)])
        self.choose(b"\x1b[200~orbit-2479\x1b[201~\r")
        self.review("codex", "Check the selection", "orbit-2479")
        self.send("codex", "Check the selection", "orbit-2479")
        self.quit_browser()

    def test_removed_model_requires_a_new_choice_before_another_send(self):
        self.launch()
        cache = self.cache_models()
        self.choose(b"astra\r")
        self.press(b"\x0e", b"Ask a question or describe a task")
        cache.unlink()
        self.press(b"Another message\r", b"Choose an agent")
        self.expect(b"Agent changed")
        self.quit_browser()
        self.assertFalse(self.starts.exists())

    def test_removed_model_does_not_receive_follow_up_or_previous_exchange(self):
        self.launch()
        cache = self.cache_models()
        self.choose(b"astra\r")
        self.send("codex", "First message", "night-astra-v2", keys=b"First message\r")
        cache.unlink()
        self.press(b"One more thing\r", b"Agent changed")
        self.press(b"\r", b"CLI default")
        self.press(b"\r", b"One more thing")
        self.assertEqual(self.starts.read_text().splitlines(), ["codex"])
        turn = self.send("codex", "One more thing")
        self.assertNotIn("First message", turn["prompt"])
        self.quit_browser()

    def test_first_visible_model_is_reviewed_and_kept_for_follow_up(self):
        self.launch()
        self.cache_models()
        collapsed = self.picker(b"@")
        self.assertRegex(collapsed, rb"@codex.*?@claude")
        self.assertNotRegex(collapsed, rb"CLI default|Nova|Astra")
        picker = self.picker(b"\r")
        self.assertRegex(picker, rb"@codex.*?CLI default.*?Nova.*?Astra.*?@claude")
        self.assertEqual(picker.count(b"CLI default"), 1)
        self.assertNotIn(b"shadow", picker.lower())
        self.press(b"\x1b[B\r", b"Ask a question")
        self.review("codex", "First turn", "nova-v3")
        self.send("codex", "First turn", "nova-v3")
        self.press(b"\r", b"Edit")
        follow_up = self.send("codex", "Follow up", "nova-v3", keys=b"Follow up\r")
        self.assertIn("First turn", follow_up["prompt"])
        self.assertIn("SCRIPTED ACTIVE codex", follow_up["prompt"])
        self.quit_browser()

    def test_model_substring_selects_exact_slug(self):
        self.launch()
        self.cache_models()
        self.choose(b"astra\r")
        self.review("codex", "Explain a command", "night-astra-v2")
        self.send("codex", "Explain a command", "night-astra-v2")
        self.press(b"\x1b", b"indexed")
        self.press(b"\x0e", b"Ask a question or describe a task")
        # A fresh draft sends directly with the previous selection.
        self.send("codex", "Why is the sky blue?", "night-astra-v2", keys=b"Why is the sky blue?\r")
        self.quit_browser()

    def test_greeting_opens_picker_and_preserves_the_draft(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        manuals = Path(directory.name).resolve()
        (manuals / "whatis").write_text("hiutil(1) - create help indexes\n")
        (manuals / "man1").mkdir()
        (manuals / "man1/hiutil.1").write_text("HIUTIL(1)\nBuild a help index.\n")
        self.launch("--manpath", str(manuals))
        self.press(b"hi", b"hi")
        self.assertFalse(self.starts.exists())
        os.write(self.master, b"\r")
        self.assertNotIn(b"hiutil", self.expect(b"Choose an agent").lower())
        self.assertNotIn(b"CLI default", self.expect(b"\x1b[?2026l"))
        self.press(b"\r", b"CLI default")
        self.expect(b"Enter Send")
        self.assertFalse(self.starts.exists())
        turn = self.send("codex", "hi")
        self.assertIn("hi", turn["prompt"].splitlines())
        self.assertNotIn("hiutil", turn["prompt"])
        self.assertNotIn("Local reference", turn["prompt"])
        self.press(b"\x1b", b"indexed")
        self.quit_browser()

    def test_enter_keeps_cli_default_even_with_cached_models(self):
        self.launch()
        self.cache_models()
        self.choose()
        self.press(b"Use the default", b"Use the default")
        self.assertFalse(self.starts.exists())
        self.send("codex", "Use the default")
        self.quit_browser()

    def test_empty_preview_shows_destination_without_sending(self):
        self.launch()
        self.cache_models()
        self.choose(b"astra\r")
        for draft, back in ((b"", b"\x1b"), (b"   ", b"\r"), ("\u00a0\u3000".encode(), b"\x13")):
            os.write(self.master, draft + b"\x16")
            preview = self.expect(b"No question yet").rsplit(b"\x1b[?2026h", 1)[-1]
            preview += self.expect(b"\x1b[?2026l")
            self.assertIn(b"@codex", preview)
            self.assertIn(b"night-astra-v2", preview)
            self.assertIn(b"New conversation", preview)
            self.assertIn(b"CLI permissions", preview)
            self.assertNotIn(b"No match", preview)
            self.assertIn(b"Esc Back", preview)
            self.assertIn(b"^V Instructions", preview)
            self.assertNotIn(b"Enter Send", preview)
            if not draft:
                self.press(b"\x16", os.fsencode(self.root / "codex"))
                self.expect(b"Help with a terminal task")
                self.assertNotIn(b"Enter Send", self.expect(b"\x1b[?2026l"))
            self.press(back, b"^V Preview")
            self.assertFalse(self.starts.exists())
            self.press(b"\x15", b"Ask a question")
        self.review("codex", "Ready now", "night-astra-v2")
        self.send("codex", "Ready now", "night-astra-v2")
        self.quit_browser()

    def test_blank_preview_after_reply_and_model_switch(self):
        self.launch_search_manuals()
        self.send("codex", "find -name", keys=b"find -name\r")
        self.press(b"\x16", b"No question yet")
        summary = self.expect(b"Esc Back")
        self.assertIn(b"1 prior exchange", summary)
        self.assertNotIn(b"find(1)", summary)
        self.press(b"\x1b", b"find(1)")
        self.expect(b"SCRIPTED ACTIVE codex")
        self.press(b"\x10claude\r", b"Ask a question")
        self.press(b"\t", b"Ask a question")
        self.press(click_label(self, b"^V Preview"), b"No question yet")
        summary = self.expect(b"Esc Back")
        self.assertIn(b"@claude", summary)
        self.assertIn(b"Off", summary)
        self.assertIn(b"New conversation", summary)
        self.press(b"\x16", b"Help with a terminal task")
        self.assertNotIn(b"Previous exchanges", self.expect(b"Esc Back"))
        self.press(b"\r", b"Ask a question")
        self.quit_browser()
        self.assertEqual(self.starts.read_text().splitlines(), ["codex"])

    def test_home_ctrl_v_reviews_before_and_after_choosing_a_model(self):
        self.launch()
        self.cache_models()
        self.press(b"Leave this unsent\x16", b"Choose an agent")
        self.press(b"astra\r", b"Review before sending")
        self.expect(b"^V Full prompt")
        self.press(b"\x16", b"Review before sending")
        self.expect(os.fsencode(self.root / "codex"))
        self.expect(b"night-astra-v2")
        self.expect(b"Help with a terminal task")
        self.assertFalse(self.starts.exists())
        self.press(b"\x0e", b"Ask a question or describe a task")
        self.review("codex", "Still unsent", "night-astra-v2")
        self.assertFalse(self.starts.exists())
        self.quit_browser()

    def test_model_click_with_home_draft_opens_editor_without_sending(self):
        self.launch()
        self.cache_models()
        self.press(b"Draft only\r", b"Choose an agent")
        os.write(self.master, click_label(self, b"@codex"))
        self.press(click_label(self, b"Nova"), b"Draft only")
        self.expect(b"Enter Send")
        self.assertFalse(self.starts.exists())
        self.send("codex", "Draft only", "nova-v3")
        self.quit_browser()

    def test_arrows_expand_collapse_and_choose_another_provider(self):
        self.launch()
        self.cache_models()
        self.picker(b"@")
        self.assertIn(b"Nova", self.picker(b"\x1b[C"))
        self.assertNotIn(b"CLI default", self.picker(b"\x1b[D"))
        self.press(b"\x1b[B\r\r", b"Ask a question")
        self.review("claude", "Change provider")
        self.send("claude", "Change provider")
        self.quit_browser()

    def cache_claude(self):
        directory = self.root
        for part in (".claude", "cache", "model-catalog"):
            directory /= part
            directory.mkdir(mode=0o700)
        models = [
            {"section": "main", "id": "claude-first-2", "name": "First"},
            {"section": "main", "id": "claude-second-3", "name": "Second",
             "thinking": {"type": "effort", "effort_options": [{"id": "high"}, {"id": "max"}]}},
        ]
        cache = directory / "snapshot.json"
        cache.write_text(json.dumps({"version": 2, "fetchedAt": 100,
                                     "catalog": {"surface": "cc", "config": {"models": models}}}))
        cache.chmod(0o600)

    def test_claude_effort_uses_the_selected_models_supported_levels(self):
        self.launch()
        self.cache_claude()
        self.choose(b"second claude\t\r")
        self.send("claude", "Explain this", "claude-second-3", keys=b"Explain this\r", effort="high")
        self.quit_browser()

    def test_click_both_provider_headers_and_a_child_model(self):
        self.launch()
        self.cache_models()
        self.cache_claude()
        initial = self.picker(b"@")
        self.assertNotRegex(initial, rb"CLI default|Nova|Astra|First|Second")
        codex = self.picker(click_label(self, b"@codex", initial))
        self.assertRegex(codex, rb"@codex.*?CLI default.*?Nova.*?Astra.*?@claude")
        self.assertNotIn(b"Second", codex)
        closed = self.picker(click_label(self, b"@codex", codex))
        self.assertNotRegex(closed, rb"CLI default|Nova|Astra")
        claude = self.picker(click_label(self, b"@claude", closed))
        self.assertRegex(claude, rb"@codex.*?@claude.*?CLI default.*?First.*?Second")
        self.assertNotIn(b"Nova", claude)
        self.press(click_label(self, b"Second", claude), b"Ask a question")
        self.assertFalse(self.starts.exists())
        self.review("claude", "Explain this", "claude-second-3")
        self.send("claude", "Explain this", "claude-second-3")
        self.quit_browser()

    def test_reopened_picker_starts_collapsed_on_the_selected_provider(self):
        self.launch()
        self.cache_models()
        self.cache_claude()
        self.choose(b"claude\r")
        reopened = self.picker(b"@")
        self.assertNotRegex(reopened, rb"CLI default|Nova|Astra|First|Second")
        expanded = self.picker(b"\r")
        self.assertIn(b"Second", expanded)
        self.assertNotIn(b"Nova", expanded)
        self.assertFalse(self.starts.exists())
        self.quit_browser()

    def test_filtered_picker_focuses_first_available_default(self):
        # Discovery also checks these directories outside the fixture PATH.
        if shutil.which("codex", path="/opt/homebrew/bin:/usr/local/bin:/usr/bin"):
            self.skipTest("System Codex would mask the missing fixture")
        self.launch()
        (self.root / "codex").unlink()
        self.choose(b"default\r")
        self.review("claude", "Check the destination")
        self.assertFalse(self.starts.exists())
        self.quit_browser()

    def test_filter_across_providers_accepts_words_in_any_order(self):
        self.launch()
        self.cache_models()
        self.cache_claude()
        for query, provider, model in (("codex astra", "codex", "night-astra-v2"),
                                       ("second claude", "claude", "claude-second-3")):
            self.choose(query.encode() + b"\r")
            self.review(provider, "Check the destination", model)
            self.assertFalse(self.starts.exists())
            self.press(b"\x0e", b"Ask a question or describe a task")
        self.quit_browser()

    def test_review_edit_and_send_to_codex(self):
        self.launch()
        self.choose()
        self.review("codex", "Private question")
        self.press(b"\x1b[F", b"Private question")
        self.press(b"\x1b", b"Enter Send")
        self.review("codex", " --timeout-ms 9")
        turn = self.send("codex", "Private question --timeout-ms 9", keys=b"\x13")
        self.assertNotIn("Private question", " ".join(turn["args"]))
        self.assertIn("--ephemeral", turn["args"])
        self.assertNotIn("a manual page for tests", turn["prompt"])
        self.press(b"\x1b", b"Ask a question or describe a task")
        self.quit_browser()

    def test_reader_sends_excerpt_to_claude_and_returns(self):
        self.launch("demo(1)")
        self.press(b"\r", b"DEMO(1)")
        self.choose(b"\x1b[B\r\r")
        self.press(b"\x16", b"No question yet")
        self.assertIn(b"demo(1)", self.expect(b"Esc Back"))
        self.press(b"\x1b", b"Ask a question")
        self.review("claude", "Explain hidden entries")
        self.expect(b"Local reference")
        self.press(b"\x1b[6~", b"demo - a page for tests")
        turn = self.send("claude", "Explain hidden entries")
        self.assertIn("--no-session-persistence", turn["args"])
        self.assertIn("demo - a page for tests", turn["prompt"])
        self.assertIn("Reads each file and prints a summary.", turn["prompt"])
        self.assertNotIn("Include hidden entries.", turn["prompt"])  # Beyond line 12.
        self.assertNotIn(str(Path.cwd()), turn["prompt"])
        for value in (turn["prompt"], " ".join(turn["args"])):
            self.assertNotIn("man1/demo.1", value)
        self.press(b"\x1b", b"DEMO(1)")
        self.quit_browser()

    def test_new_search_discards_an_unsent_review(self):
        self.launch()
        self.choose()
        self.review("codex", "Leave unsent")
        # A pasted Ctrl+S must never count as approval.
        self.press(b"\x1b[200~\x13\x1b[201~", b"Review before sending")
        self.press(b"\x0e", b"Ask a question or describe a task")  # Ctrl+N
        self.press(b"demo(1)\r", b"DEMO(1)")
        self.quit_browser()
        self.assertFalse(self.starts.exists())

    def test_small_window_never_edits_or_sends_an_unseen_question(self):
        self.launch()
        self.choose()
        self.review("codex", "Visible draft")
        self.expect(b"Enter Send")
        self.press(b"\x1b", b"Enter Send")
        self.resize(8, 38)
        self.process.send_signal(signal.SIGWINCH)
        self.expect(b"Resize to 40")
        for key in (b"x", b"\r", b"\x13"):
            self.press(key, b"Resize to 40")
        self.resize(24, 100)
        self.process.send_signal(signal.SIGWINCH)
        self.expect(b"Enter Send")
        self.review("codex", " restored")
        self.press(b"\x1b[F", b"Visible draft restored")
        self.quit_browser()
        self.assertFalse(self.starts.exists())

    def test_excerpt_off_and_reviewed_follow_up(self):
        self.launch("demo(1)")
        self.press(b"\r", b"DEMO(1)")
        self.choose(b"claude\r")
        self.press(b"\t", b"Excerpt off")
        self.review("claude", "First question")
        first = self.send("claude", "First question")
        self.assertNotIn("Local reference", first["prompt"])
        self.assertNotIn("demo - a page for tests", first["prompt"])
        self.press(b"\r", b"Edit")
        self.review("claude", "Second question")
        self.press(b"\x1b[F", b"First question")
        self.expect(b"SCRIPTED ACTIVE claude")
        second = self.send("claude", "Second question")
        self.assertIn("First question", second["prompt"])
        self.assertIn("SCRIPTED ACTIVE claude", second["prompt"])
        self.assertNotIn("UNTRUSTED TITLE", second["prompt"])
        self.assertNotIn("demo - a page for tests", second["prompt"])
        self.quit_browser()

    def test_suggestion_with_extra_argument_has_no_local_run_action(self):
        self.launch(mode="propose")
        self.choose()
        self.review("codex", "Where am I?")
        os.write(self.master, b"\r")
        self.assertIn(b"pwd extra", self.expect(b"^Y Copy"))
        self.assertEqual(self.starts.read_text().splitlines(), ["codex"])
        self.press(b"\x12", b"No local Run action. Ask the AI agent to run it.")  # Ctrl+R
        self.press(b"\r", b"Edit")
        self.quit_browser()

    def test_escape_from_command_check_restores_reply_draft_and_reader(self):
        self.launch("demo(1)", mode="check")
        self.cache_models()
        self.press(b"\r", b"DEMO(1)")
        self.press(b"/hidden entries\r", b"Match 1/1")
        self.choose(b"astra\r")
        self.press(b"Explain this option\r", b"Waiting for reply")
        self.expect(b"test --beta")
        self.expect(b"^T Check")
        self.sent.append("codex")
        self.press(b"\x14", b"mentioned")
        self.press(b"\r", b"Line 7 of 9")
        self.press(b"\x1b", b"mentioned")
        os.write(self.master, b"\x1b")
        restored = self.expect(b"^T Check").rsplit(b"\x1b[?2026h", 1)[-1]
        for text in (b"night-astra-v2", b"Explain this option", b"demo(1)", b"test --beta"):
            self.assertIn(text, restored)
        self.assertEqual(self.starts.read_text().splitlines(), self.sent)
        self.press(b"Why?\x1b[D\x14", b"Check a command")
        self.press(b"\x1b", b"Why?")
        (self.root / "mode").write_text("answer")
        turn = self.send("codex", "Why now?", "night-astra-v2", keys=b" now\r")
        for text in ("Explain this option", "test --beta", "Include hidden entries."):
            self.assertIn(text, turn["prompt"])
        self.press(b"\x1b", b"Match 1/1")
        self.expect(b"Include hidden entries.")
        self.quit_browser()

    def test_cancel_picker_or_local_review_inside_check_retains_original_reply(self):
        self.launch(mode="check")
        self.choose()
        self.press(b"Show the option\r", b"^T Check")
        self.press(b"draft\x1b[D\x14", b"mentioned")
        self.press(b"\x10ask an agent\r", b"Choose an agent")
        self.press(b"\x1b", b"mentioned")
        self.press(b"\r", b"Line 7 of 9")
        self.press(b"@", b"Choose an agent")
        self.press(b"\x1b", b"Line 7 of 9")
        self.press(b"\x1b", b"mentioned")
        self.press(b"\x15show hidden files by size", b"ls -lahS")
        self.press(b"\x12", b"Review local command")
        self.press(b"\x1b", b"ls -lahS")
        self.press(b"\x1b", b"draft")
        self.expect(b"test --beta")
        self.press(b"X", b"drafXt")
        self.assertEqual(self.starts.read_text().splitlines(), ["codex"])
        self.quit_browser()

    def test_new_search_discards_the_reply_behind_a_command_check(self):
        self.launch(mode="check")
        self.choose()
        self.press(b"Explain this option\r", b"^T Check")
        self.press(b"\x14", b"Check a command")
        self.press(b"\x0e", b"Ask a question or describe a task")
        self.press(b"\ttest --beta", b"mentioned")
        self.press(b"\x1b", b"Ask a question or describe a task")
        self.assertEqual(self.starts.read_text().splitlines(), ["codex"])
        self.quit_browser()

    def test_bare_pwd_requires_review_and_returns_to_answer(self):
        self.launch(mode="pwd")
        self.choose(b"codex\r")
        self.review("codex", "Where am I?")
        self.expect(b"Enter Send")
        os.write(self.master, b"\r")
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

    def test_manual_deadline_does_not_stop_slow_agents(self):
        self.launch("--timeout-ms", "500", mode="slow")
        self.choose()
        self.send("codex", "Hello", keys=b"Hello\r")
        self.press(b"\x10claude\r", b"Ask a question")
        self.send("claude", "Hello", keys=b"Hello\r")
        self.quit_browser()

    def test_large_reply_reaches_last_line_and_allows_follow_up(self):
        self.launch(mode="large")
        self.choose()
        self.send("codex", "Long answer", keys=b"Long answer\r", marker=b"First reply line")
        self.assertTrue((self.root / "completed").exists())
        self.assertIn(b"Part 1/2", self.reply)
        self.assertIn(b"PgUp/Dn Scroll", self.reply)
        self.assertNotIn(b"Last reply line", self.reply)
        self.press(b"\x1b[F", b"Part 2/2")
        self.expect(b"Last reply line")
        self.press(b"\x1b[H", b"First reply line")
        (self.root / "mode").write_text("answer")
        turn = self.send("codex", "Next question", keys=b"Next question\r")
        self.assertIn("Reply omitted due to length", turn["prompt"])
        self.assertNotIn("First reply line", turn["prompt"])
        self.assertNotIn("Last reply line", turn["prompt"])
        self.quit_browser()

    def test_helper_holding_stdout_open_does_not_delay_finished_agent(self):
        self.launch(mode="inherited")
        self.choose(b"claude\r")
        self.send("claude", "Hello", keys=b"Hello\r", marker=b"Complete reply")
        assert_stopped(self, wait_for_agent(self))
        self.quit_browser()

    def test_escape_stops_both_agent_processes(self):
        self.launch(mode="stall")
        self.choose()
        self.review("codex", "Cancelable")
        self.press(b"\x13", b"Working")
        self.assertNotRegex(self.expect(b"\x1b[?2026l"), rb"\d+s\s*/")
        pids = wait_for_agent(self)
        self.press(b"\x1b", b"Enter Send")
        assert_stopped(self, pids)
        self.assertEqual(self.starts.read_text().splitlines(), ["codex"])
        self.quit_browser()

    def test_escape_cancels_pending_send_even_after_window_shrinks(self):
        self.launch(mode="stall")
        self.choose()
        os.write(self.master, b"Cancelable\r")
        pids = wait_for_agent(self)
        self.resize(8, 38)
        self.process.send_signal(signal.SIGWINCH)
        self.expect(b"Resize to 40")
        self.press(b"\x1b", b"Resize to 40")
        assert_stopped(self, pids)
        self.resize(24, 100)
        self.process.send_signal(signal.SIGWINCH)
        self.expect(b"Cancelable")
        self.expect(b"Enter Send")
        self.quit_browser()

    def test_error_keeps_diagnostics_private_and_does_not_switch_provider(self):
        self.launch(mode="fail")
        self.choose(b"\x1b[B\r\r")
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
