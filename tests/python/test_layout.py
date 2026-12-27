"""The composer and book stay in place as terminal views change."""
import base64
import os
import re
import unittest

from harness import assert_stopped
import test_agents


class LayoutTests(unittest.TestCase):
    color = False
    resize = test_agents.AgentTests.resize
    cleanup_process = test_agents.AgentTests.cleanup_process
    expect = test_agents.AgentTests.expect
    expect_exit = test_agents.AgentTests.expect_exit
    quit_browser = test_agents.AgentTests.quit_browser

    def start(self, *args, **kwargs):
        test_agents.AgentTests.start(self, *args, size=self.size, color=self.color, **kwargs)

    def launch(self, mode, size=(24, 100)):
        self.size = size
        self.origin = None
        test_agents.AgentTests.launch(self, mode=mode)
        test_agents.AgentTests.cache_models(self)
        self.expect(b"\x1b[?2026l")  # Finish the indexed home redraw.
        self.frame(b"\x0e", b"Ask a question or describe a task")

    def frame(self, keys, label, *, no_copy=False):
        """Check complete synchronized redraws, including transient states."""
        while keys:
            keys = keys[os.write(self.master, keys):]
        output = self.expect(label) + label + self.expect(b"\x1b[?2026l")
        if no_copy:
            self.assertNotIn(b"]52;", output)
        frames = output.split(b"\x1b[?2026h")[1:]
        self.assertTrue(frames, label)
        for frame in frames:
            plain = re.sub(r"\x1b\[[0-9;]*m", "", frame.decode())
            if "Working" in plain and "Manwise" not in plain:
                self.assertNotIn("\x1b[2K", plain)
                self.assertLess(len(frame), 180)
                continue
            self.assertIn("Manwise", plain)
            self.assertIn("(1)", plain)
            borders = re.findall(r"\x1b\[(\d+);(\d+)H(╭─+╮)", plain)
            self.assertEqual(len(borders), 1, label)
            row, col, border = borders[0]
            pos = int(row), int(col), len(border)
            if self.origin is None:
                # The 74-column composer reserves one cell at either edge.
                self.assertEqual(pos[1:], ((self.size[1] - 74) // 2 + 2, 72))
                self.origin = pos
            self.assertEqual(pos, self.origin, label)
        return frames[-1]

    def assert_draft_height(self, frame, rows, footer):
        def row_of(label):
            self.assertIn(label, frame)
            return int(re.findall(rb"\x1b\[(\d+);\d+H", frame[:frame.index(label)])[-1])

        bottom = row_of("╰".encode())
        self.assertEqual(bottom, self.origin[0] + rows + 1)
        self.assertGreater(row_of(footer), bottom)
        self.assertLessEqual(row_of(footer), self.size[0])

    def test_home_draft_grows_to_six_rows_then_shrinks_on_clear(self):
        self.launch("answer")
        draft = b"a" * 65 + b"b" * 65 + b"third"
        frame = self.frame(b"\x1b[200~" + draft + b"\x1b[201~", b"third")
        self.assertIn(b"a" * 65, frame)
        self.assertIn(b"b" * 65, frame)
        self.assert_draft_height(frame, 3, b"Enter Choose an agent")
        frame = self.frame(b"\x1b[200~" + b"c" * 300 + b"tail\x1b[201~", b"tail")
        self.assert_draft_height(frame, 6, b"Enter Choose an agent")
        self.assertNotIn(b"a" * 65, frame)
        cleared = self.frame(b"\x15", b"Ask a question or describe a task")
        self.assert_draft_height(cleared, 1, b"commands")
        self.quit_browser()

    def test_double_click_home_word_copies_and_selects_for_replacement(self):
        self.launch("answer")
        word = "界e\u0301".encode()
        draft = b"keep " + word + b" here"
        frame = self.frame(b"\x1b[200~" + draft + b"\x1b[201~", draft)
        click = self.point(frame, draft, 6) + self.point(frame, draft, 6, "release")
        copied = self.clipboard(click * 2, word)
        self.assertIn(b"\x1b[7m" + word, copied)
        self.frame(b"this", b"keep this here")
        self.quit_browser()

    def test_double_press_drag_selects_whole_words_across_wrap_and_reverses(self):
        self.launch("answer")
        first = b"x" * 53 + b" left pivot "
        second = b"right tail"
        frame = self.frame(b"\x1b[200~" + first + second + b"\x1b[201~", second)
        self.double_press(frame, first, first.index(b"pivot") + 2, b"pivot")
        drag = self.frame(self.point(frame, second, 2, "drag"), b"\x1b[7mright", no_copy=True)
        self.assertIn(b"\x1b[7mpivot ", drag)
        # Crossing the original word must retain the entire anchor word.
        left = first.index(b"left") + 1
        drag = self.frame(self.point(frame, first, left, "drag"), b"\x1b[7mleft pivot", no_copy=True)
        self.assertNotIn(b"\x1b[7mright", drag)
        self.clipboard(self.point(frame, first, left, "release"), b"left pivot")
        self.frame(b"Z", b"x" * 53 + b" Z right")
        self.quit_browser()

    def test_triple_click_selects_and_copies_the_entire_draft(self):
        self.launch("answer")
        draft = b"keep this and the rest"
        frame = self.frame(draft, draft)
        self.double_press(frame, draft, 6, b"this")
        release = self.point(frame, draft, 6, "release")
        self.clipboard(release, b"this")
        self.frame(self.point(frame, draft, 6), b"\x1b[7m" + draft, no_copy=True)
        self.clipboard(release, draft)
        self.frame(b"\x7f", b"Ask a question or describe a task")
        self.quit_browser()

    def test_double_click_question_selects_word_across_soft_wrap(self):
        self.launch("answer")
        self.frame(b"@\r", b"CLI default")
        self.frame(b"\r", b"Ask a question")
        # Force a mid-word break after 65 cells. Click the continuation.
        word = b"a" * 60 + b"ped"
        draft = b"keep " + word + b" text"
        frame = self.frame(b"\x1b[200~" + draft + b"\x1b[201~", b"ped text")
        click = self.point(frame, b"ped text", 1) + self.point(frame, b"ped text", 1, "release")
        self.clipboard(click * 2, word)
        self.frame(b"\x1b[200~new\x1b[201~", b"keep new text")
        self.assertFalse(self.starts.exists())
        self.quit_browser()

    def test_click_and_replace_across_wrapped_question_rows(self):
        self.launch("answer")
        self.frame(b"@\r", b"CLI default")
        self.frame(b"\r", b"Ask a question")
        first = b"a" * 65
        frame = self.frame(b"\x1b[200~" + first + b"second\x1b[201~", b"second")
        self.assert_draft_height(frame, 2, b"^V Preview")
        click = self.point(frame, b"second", 3) + self.point(frame, b"second", 3, "release")
        frame = self.frame(click + b"X", b"secXond", no_copy=True)
        drag = self.point(frame, first, 4) + self.point(frame, b"secXond", 4, "drag")
        self.frame(drag, b"\x1b[7msecX", no_copy=True)
        self.clipboard(self.point(frame, b"secXond", 4, "release"), first[4:] + b"secX")
        replaced = self.frame(b"Z", b"aaaaZond")
        self.assert_draft_height(replaced, 1, b"^V Preview")
        grown = self.frame(b"\x1b[200~" + b"x" * 140 + b"\x1b[201~", b"xxxxond")
        self.assert_draft_height(grown, 3, b"^V Preview")
        cleared = self.frame(b"\x15", b"Ask a question")
        self.assert_draft_height(cleared, 1, b"^V Preview")
        self.assertFalse(self.starts.exists())
        self.quit_browser()

    def test_commands_agent_review_answer_and_local_output(self):
        self.launch("pwd")
        self.frame(b"\x10", b"Commands")
        self.frame(b"\x1b", b"Ask a question or describe a task")
        picker = self.frame(b"@", b"Choose an agent")
        for text in (b"Choose an agent", b"@codex", b"@claude"):
            self.assertIn(text, picker)
        self.assertNotIn(b"CLI default", picker)
        self.frame(b"\r", b"CLI default")
        question = self.frame(b"\x1b[B\r", b"Ask a question")
        self.assertIn(b"nova-v3", question)
        review = self.frame(b"Where am I?\x16", b"Review before sending")
        self.assertIn(b"Review before sending", review)
        self.assertNotIn(os.fsencode(self.root / "codex"), review)
        self.assertIn(b"History", review)
        self.assertIn(b"^V Full prompt", review)
        review = self.frame(b"\x16", b"^V Summary")
        self.assertIn(os.fsencode(self.root / "codex"), review)
        self.assertIn(b"nova-v3", review)
        self.assertFalse(self.starts.exists())
        answer = self.frame(b"\r", b"^R Review")
        self.assertIn(b"pwd", answer)
        self.assertIn(b"Follow up", answer)
        run = self.frame(b"\x12", b"Enter Run")
        self.assertIn(b"/bin/pwd", run)
        self.frame(b"\r", b"Esc back")
        self.frame(b"\x0e", b"Ask a question or describe a task")
        self.assertEqual(self.starts.read_text().splitlines(), ["codex"])
        self.quit_browser()

    def test_copy_feedback_stays_on_the_reply_footer(self):
        self.launch("pwd")
        self.frame(b"@\r", b"CLI default")
        self.frame(b"\r", b"Ask a question")
        answer = self.frame(b"Where am I?\r", b"^R Review")
        copied = self.frame(b"\x19", b"Copy requested")
        self.assertNotIn(b"OSC 52", copied)

        def position(frame, label):
            prefix = frame[:frame.index(label)]
            return re.findall(rb"\x1b\[(\d+);(\d+)H", prefix)[-1]

        for label in (b"^Y Copy", b"^T Check", b"^R Review"):
            self.assertEqual(position(answer, label), position(copied, label))
        self.assertEqual(position(copied, b"^Y Copy")[0], position(copied, b"Copy requested")[0])
        self.frame(b"\x10", b"Choose an agent")
        self.frame(b"\x1b", b"^R Review")
        self.assertEqual(self.starts.read_text().splitlines(), ["codex"])
        self.quit_browser()

    def reply(self, text, label=b"^T Check"):
        self.launch("answer")
        # Keep the fixture source ASCII even for long multibyte replies.
        (self.root / "stub.py").write_text(f"import sys\nsys.stdin.read()\nsys.stdout.write({text!a})\n")
        self.frame(b"@\r", b"CLI default")
        self.frame(b"\r", b"Ask a question")
        return self.frame(b"Show matching lines\r", label)

    def point(self, frame, label, offset, event="press", dy=0):
        prefix = frame[:frame.index(label)]
        row, col = map(int, re.findall(rb"\x1b\[(\d+);(\d+)H", prefix)[-1])
        button = 32 if event == "drag" else 0
        return f"\x1b[<{button};{col + offset};{row + dy}{'m' if event == 'release' else 'M'}".encode()

    def double_press(self, frame, label, offset, word):
        press = self.point(frame, label, offset)
        release = self.point(frame, label, offset, "release")
        self.frame(press + release + press, b"\x1b[7m" + word + b"\x1b[", no_copy=True)

    def clipboard(self, event, expected):
        os.write(self.master, event)
        return self.expect_copy(expected)

    def expect_copy(self, expected):
        before, copied = self.copy_result()
        self.assertEqual(copied, expected)
        return before

    def copy_result(self):
        before = self.expect(b"Copy requested")
        payloads = re.findall(rb"\x1b\]52;c;([a-zA-Z0-9+/=]+)\x07", before)
        self.assertEqual(len(payloads), 1)
        self.expect(b"\x1b[?2026l")
        return before, base64.b64decode(payloads[0], validate=True)

    def test_click_copies_exact_command_on_release_and_highlights_it(self):
        command = b"grep -RInF -- 'specific text' ./data"
        frame = self.reply("COMMAND " + command.decode())
        self.frame(self.point(frame, command, 5), b"^T Check", no_copy=True)
        copied = self.clipboard(self.point(frame, command, 5, "release"), command)
        self.assertIn(b"\x1b[7m" + command, copied)
        self.frame(b"more", b"Enter Send")
        self.clipboard(self.point(frame, command, 0) + self.point(frame, command, 0, "release"), command)
        self.quit_browser()

    def check_script_reply(self, reply, script, line):
        frame = self.reply(reply, b"^Y Copy")
        self.assertNotIn(b"^T Check", frame)
        self.assertNotIn(b"^R Review", frame)
        self.assertNotIn(b"```", frame)
        # Ctrl-R must leave the follow-up editable, without opening a run review.
        self.frame(b"\x12unfinished", b"unfinished")
        copied = self.clipboard(b"\x19", script.encode())
        self.assertIn(b"\x1b[7m" + script.split()[0].encode(), copied)
        draft = self.frame(b" draft", b"unfinished draft")
        click = self.point(draft, line, 3) + self.point(draft, line, 3, "release")
        copied = self.clipboard(click, script.encode())
        self.assertIn(b"\x1b[7m" + script.split()[0].encode(), copied)
        self.assertIn(b"unfinished draft", copied)
        self.quit_browser()

    def test_plain_shell_function_is_copyable_across_soft_wraps(self):
        script = ('showlines() { local -a opts=(-F); if [[ $1 == --number ]]; then opts+=(-n); '
                  'shift; fi; (( $# >= 2 )) || { echo "Usage: showlines [--number] text file ..." '
                  '>&2; return 2; }; grep "${opts[@]}" -e "$1" -- "${@:2}"; }')
        self.check_script_reply(script, script, b"Usage:")

    def test_fenced_shell_function_copies_lines_and_indentation_without_fences(self):
        script = 'foo() {\n  local value="$1"\n  echo "$value"\n}'
        self.check_script_reply(f"```bash\n{script}\n```", script, b"  echo")

    def test_formatted_prose_uses_visible_text_for_copy_and_selection_in_both_views(self):
        self.color = True
        source = ("### How it works\nUse **strong** words.\n- **`less -i`**\n"
                  "```text\n  keep **literal**\n```")
        visible = "How it works\nUse strong words.\n• less -i\n  keep **literal**".encode()
        live = self.reply(source, b"^Y Copy")
        for view in ("live", "history"):
            with self.subTest(view=view):
                frame = live if view == "live" else self.frame(b"\x0c", b"Replies")
                plain = re.sub(rb"\x1b\[[0-9;]*m", b"", frame)
                for line in visible.splitlines():
                    self.assertIn(line, plain)
                self.assertNotIn(b"###", plain)
                self.assertNotIn(b"`", plain)

                def style(token):
                    return re.findall(rb"\x1b\[([0-9;]*)m", frame[:frame.index(token)])[-1]

                self.assertIn(b"38;5;", style(b"How it works"))
                self.assertNotEqual(style(b"Use"), style(b"strong"))
                self.assertNotEqual(style(b"Use"), style(b"less -i"))
                self.clipboard(b"\x19", visible)
                # Drag from the first bold letter to the last cell of the inline code.
                drag = self.point(frame, b"Use", 4) + self.point(frame, b"Use", 8, "drag", dy=1)
                self.clipboard(drag + self.point(frame, b"Use", 8, "release", dy=1),
                               "strong words.\n• less -i".encode())
        self.quit_browser()

    def test_mono_inline_command_has_a_visible_selection(self):
        frame = self.reply("Try `grep` here.", b"^Y Copy")
        self.assertNotIn(b"\x1b[7mgrep", frame)
        click = self.point(frame, b"Try", 5) + self.point(frame, b"Try", 5, "release")
        copied = self.clipboard(click * 2, b"grep")
        self.assertIn(b"\x1b[7mgrep\x1b[0m", copied)
        self.quit_browser()

    def test_mixed_prose_and_shell_fence_stay_one_non_actionable_answer(self):
        script = "pwd\nprintf '%s' '**literal**'"
        frame = self.reply(f"Example\n```sh\n{script}\n```\nFinished.", b"^Y Copy")
        self.assertNotIn(b"```", frame)
        self.assertNotIn(b"^T Check", frame)
        self.assertNotIn(b"^R Review", frame)
        self.clipboard(b"\x19", f"Example\n{script}\nFinished.".encode())
        self.frame(b"\x14\x12still editing", b"still editing")
        self.quit_browser()

    def test_markdown_delimiters_in_a_raw_shell_command_remain_literal(self):
        command = "grep -F '**literal**' 'file`v2`.txt'"
        frame = self.reply(command)
        self.assertIn(command.encode(), frame)
        self.clipboard(b"\x19", command.encode())
        history = self.frame(b"\x0c", b"Replies")
        self.assertIn(command.encode(), history)
        self.clipboard(b"\x19", command.encode())
        self.quit_browser()

    def check_full_script(self, suffix):
        self.color = True
        start, end = 'show() { echo "', '";\n  grep -n \'match\' sample.txt\n}'
        script = start + 'x' * (32768 - len(start) - len(end)) + end
        self.reply(script + suffix, b"^Y Copy")
        last = self.frame(b"\x1b[F", b"sample.txt")
        # Program, option and string must have distinct colors even at the end.
        colors = [re.search(rb"\x1b\[[0-9;]*38;5;(\d+)m" + word, last)
                  for word in (b"grep", b"-n", b"'match'")]
        self.assertTrue(all(colors))
        self.assertEqual(len({match[1] for match in colors}), 3)
        self.clipboard(b"\x19", script.encode())
        self.quit_browser()

    def test_copy_and_highlight_at_the_reply_limit(self):
        self.check_full_script("")

    def test_copy_and_highlight_when_only_the_trailing_newline_spills(self):
        self.check_full_script("\n")

    @staticmethod
    def fields(frame):
        plain = re.sub(r"\x1b\[[0-9;]*m", "", frame.decode())
        return [(int(y), int(x), text) for y, x, text in re.findall(r"\x1b\[(\d+);(\d+)H([^\x1b]+)", plain)]

    def click_track_end(self, fields, right, row, marker):
        self.assertIn((row, right, "│"), fields)
        cell = f"{right};{row}"
        last = self.frame(f"\x1b[<0;{cell}M\x1b[<0;{cell}m".encode(), marker, no_copy=True)
        self.assertIn((row, right, "█"), self.fields(last))

    def test_reply_rails_align_with_footer_and_click_through_to_last_line(self):
        live = self.reply("x" * 160 + "\n" + "middle\n" * 24 + "Last line", b"^Y Copy")
        for view in ("live", "history"):
            with self.subTest(view=view):
                frame = live if view == "live" else self.frame(b"\x0c", b"Replies")
                fields = self.fields(frame)
                footer, left, rule = next(f for f in reversed(fields) if f[2].startswith("╰─"))
                self.assertEqual(rule, "╰" + "─" * 66 + "╯")
                right = left + len(rule) - 1
                top = next(y for y, _, text in fields if text == "◆")
                for y in range(top, footer):
                    self.assertIn((y, left, "◆" if y == top else "│"), fields)
                    self.assertIn((y, right, "█" if y == top else "│"), fields)
                for y, x, text in fields:
                    if top <= y < footer and x != right:
                        self.assertLess(x + len(text), right)  # Leave a gap before the track.
                self.click_track_end(fields, right, footer - 1, b"Last line")
        self.quit_browser()

    def test_compact_menu_tracks_stay_clickable_beside_selectable_rows(self):
        self.launch("answer", size=(13, 100))
        for keys, first, last in ((b"\x10", b"1 / 8", b"8 / 8"), (b"@\r", b"CLI default", b"5 / 5")):
            with self.subTest(first=first):
                fields = self.fields(self.frame(keys, first))
                right = next(x + len(text) - 1 for _, x, text in fields if text == "^Q Quit")
                top = next(y for y, x, text in fields if x == right and text == "█")
                bottom = max(y for y, x, text in fields if x == right and text == "│")
                for y, x, text in fields:
                    if top <= y <= bottom and x != right:
                        self.assertLessEqual(x + len(text), right)
                self.click_track_end(fields, right, bottom, last)
                self.frame(b"\x1b", b"Ask a question or describe a task")
        self.quit_browser()

    def test_paged_reply_scrolls_without_offering_to_run_a_fragment(self):
        lines = "".join(f"Line {i:05d}\n" for i in range(6000))
        frame = self.reply("COMMAND pwd\n" + lines + "Final result", b"Part 1/3")
        self.assertNotIn(b"^T Check", frame)
        self.assertNotIn(b"^R Review", frame)
        # Click the last cell of the scroll track, then cross the part boundary.
        plain = re.sub(r"\x1b\[[0-9;]*m", "", frame.decode())
        col = re.findall(r"\x1b\[\d+;(\d+)H█", plain)[-1]
        row = re.findall(rf"\x1b\[(\d+);{col}H│", plain)[-1]
        bottom = self.frame(f"\x1b[<0;{col};{row}M\x1b[<0;{col};{row}m".encode(), b"Part 1/3")
        last = int(re.findall(rb"Line (\d+)", bottom)[-1])
        second = self.frame(b"\x1b[6~", b"Part 2/3")
        self.assertEqual(int(re.findall(rb"Line (\d+)", second)[0]), last + 1)
        self.frame(b"\x1b[5~", b"Part 1/3")
        self.frame(b"\x1b[<65;40;18M", b"Part 2/3")
        self.frame(b"\x1b[<64;40;18M", b"Part 1/3")
        end = self.frame(b"\x1b[F", b"Final result")
        self.assertIn(b"Part 3/3", end)
        click = self.point(end, b"Final", 8) + self.point(end, b"Final", 8, "release")
        self.clipboard(click * 2, b"result")
        self.quit_browser()

    def test_second_command_click_narrows_copy_to_word(self):
        command = b"grep pattern file"
        frame = self.reply("COMMAND " + command.decode())
        click = self.point(frame, command, 7) + self.point(frame, command, 7, "release")
        self.clipboard(click * 2, command)
        copied = self.expect_copy(b"pattern")
        self.assertIn(b"\x1b[7mpattern", copied)
        self.quit_browser()

    def test_copy_follows_selection_between_draft_and_reply(self):
        self.reply("COMMAND grep -F text sample")
        draft = self.frame(b"old name\x1b[1;2H", b"Esc Deselect")
        self.assertIn(b"\x1b[7mold name", draft)
        self.clipboard(b"\x19", b"old name")
        self.clipboard(self.point(draft, b"grep", 0) + self.point(draft, b"grep", 3, "drag") +
                       self.point(draft, b"grep", 3, "release"), b"grep")
        self.clipboard(b"\x19", b"grep")
        self.quit_browser()

    def test_reverse_drag_includes_wide_and_combining_characters(self):
        command = "grep '界e\u0301' data"
        frame = self.reply("COMMAND " + command)
        self.frame(self.point(frame, b"grep", 8), b"^T Check")
        drag = self.frame(self.point(frame, b"grep", 7, "drag"), b"^T Check")
        selection = "界e\u0301".encode()
        self.assertIn(b"\x1b[7m" + selection, drag)
        self.clipboard(self.point(frame, b"grep", 7, "release"), selection)
        self.quit_browser()

    def test_drag_within_one_glyph_and_repeat_copy(self):
        frame = self.reply("COMMAND grep '界' data")
        wide = "界".encode()
        events = self.point(frame, b"grep", 6) + self.point(frame, b"grep", 7, "drag")
        self.clipboard(events + self.point(frame, b"grep", 7, "release"), wide)
        self.clipboard(b"\x19", wide)
        self.clipboard(self.point(frame, b"^Y Copy", 3) + self.point(frame, b"^Y Copy", 3, "release"), wide)
        # A drag back to the starting cell is still a selection.
        events = self.point(frame, b"grep", 0) + self.point(frame, b"grep", 2, "drag")
        self.clipboard(events + self.point(frame, b"grep", 0, "release"), b"g")
        self.quit_browser()

    def test_blank_line_is_a_selection_boundary_in_both_directions(self):
        frame = self.reply("First.\n\nSecond.", b"Esc Back")
        blank = self.point(frame, b"First", 3, "drag", dy=1) + self.point(frame, b"First", 3, "release", dy=1)
        self.clipboard(self.point(frame, b"First", 0) + blank, b"First.\n")
        self.clipboard(self.point(frame, b"Second", 5) + blank, b"\nSecond")
        self.quit_browser()

    def test_drag_across_soft_wrap_does_not_insert_a_newline(self):
        text = "grep " + "a" * 52 + " " + "b" * 21
        frame = self.reply("COMMAND " + text)
        events = self.point(frame, b"grep", 55) + self.point(frame, b"bbbb", 2, "drag")
        self.clipboard(events + self.point(frame, b"bbbb", 2, "release"), b"aa bbb")
        self.quit_browser()

    def test_double_click_reply_copies_just_the_highlighted_word(self):
        frame = self.reply("Read the manual, then retry.", b"Esc Back")
        click = self.point(frame, b"Read", 11) + self.point(frame, b"Read", 11, "release")
        copied = self.clipboard(click * 2, b"manual")
        self.assertIn(b"\x1b[7mmanual", copied)
        self.clipboard(b"\x19", b"manual")
        self.quit_browser()

    def test_double_press_drag_in_reply_copies_whole_words_on_release(self):
        frame = self.reply("Read the manual.\nThen retry once.", b"Esc Back")
        self.double_press(frame, b"Read", 11, b"manual")
        drag = self.frame(self.point(frame, b"Then", 7, "drag"), b"\x1b[7mThen retry", no_copy=True)
        self.assertIn(b"\x1b[7mmanual.", drag)
        self.clipboard(self.point(frame, b"Then", 7, "release"), b"manual.\nThen retry")
        self.quit_browser()

    def test_prose_copy_preserves_line_breaks_and_prefers_a_selection(self):
        frame = self.reply("First sentence.\nSecond sentence.", b"Esc Back")
        events = self.point(frame, b"First", 1) + self.point(frame, b"First", 1, "release")
        os.write(self.master, events)
        self.expect(b"\x1b[?2026l")
        self.assertNotIn(b"]52;", self.expect(b"\x1b[?2026l"))
        self.clipboard(b"\x19", b"First sentence.\nSecond sentence.")
        events = self.point(frame, b"First", 6) + self.point(frame, b"Second", 5, "drag")
        self.clipboard(events + self.point(frame, b"Second", 5, "release"), b"sentence.\nSecond")
        self.clipboard(b"\x19", b"sentence.\nSecond")
        self.quit_browser()

    def test_replies_browse_and_copy_without_disturbing_the_live_draft(self):
        self.launch("pwd")
        self.frame(b"@\r", b"CLI default")
        self.frame(b"\r", b"Ask a question")
        self.frame(b"Where am I?\r", b"^R Review")
        (self.root / "mode").write_text("answer")
        answer = self.frame(b"Explain that\r", b"SCRIPTED ACTIVE codex")
        self.assertIn(b"^L Replies", answer)
        self.frame(b"next", b"Enter Send")
        self.frame(b"\x1b[D", b"next")
        latest = self.frame(b"\x0c", b"Replies", no_copy=True)
        self.assertIn(b"SCRIPTED ACTIVE codex", latest)
        self.clipboard(b"\x19", b"SCRIPTED ACTIVE codex")
        older = self.frame(b"\x1b[A", b"pwd", no_copy=True)
        self.assertIn(b"Where am I?", older)
        self.assertNotIn(b"^R Review", older)
        self.clipboard(b"\x19", b"pwd")
        self.frame(b"\x1b[B", b"SCRIPTED ACTIVE codex", no_copy=True)
        self.frame(b"\x1b[D", b"pwd", no_copy=True)
        live = self.frame(b"\x1b", b"next", no_copy=True)
        self.assertIn(b"SCRIPTED ACTIVE codex", live)
        self.frame(b"X", b"nexXt")
        self.assertEqual(self.starts.read_text().splitlines(), ["codex", "codex"])
        self.quit_browser()

    def test_replies_from_home_scroll_select_and_copy_offscreen_text(self):
        text = "\n".join(f"Line {i:03d}" for i in range(60))
        self.reply(text, b"Line 000")
        self.frame(b"\x1b", b"Ask a question or describe a task")
        top = self.frame(b"\x0c", b"Replies", no_copy=True)
        self.assertIn(b"Line 000", top)
        self.assertNotIn(b"Line 059", top)
        page = self.frame(b"\x1b[6~", b"Replies", no_copy=True)
        self.assertNotIn(b"Line 000", page)
        self.frame(b"\x1b[5~", b"Line 000")
        wheel = self.frame(b"\x1b[<65;40;18M", b"Replies", no_copy=True)
        self.assertNotIn(b"Line 000", wheel)
        self.clipboard(test_agents.click_label(self, b"^Y Copy", wheel), text.encode())
        frame = self.frame(b"\x1b[<64;40;18M", b"Line 000")
        drag = self.point(frame, b"Line 000", 5) + self.point(frame, b"Line 001", 3, "drag")
        self.clipboard(drag + self.point(frame, b"Line 001", 3, "release"), b"000\nLine")
        self.frame(b"\x1b", b"Ask a question or describe a task")
        self.quit_browser()

    def test_replies_retain_paged_answer_outside_the_next_conversation(self):
        self.launch("large")
        self.frame(b"@\r", b"CLI default")
        self.frame(b"\r", b"Ask a question")
        self.frame(b"Describe everything\r", b"First reply line")
        self.frame(b"\x1b", b"Ask a question or describe a task")
        (self.root / "mode").write_text("answer")
        answer = self.frame(b"Start again\r", b"SCRIPTED ACTIVE codex")
        self.assertNotIn(b"Describe everything", (self.root / "turn").read_bytes())
        self.frame(test_agents.click_label(self, b"^L Replies", answer), b"Replies", no_copy=True)
        self.frame(b"\x1b[D", b"First reply line")
        end = self.frame(b"\x1b[F", b"Last reply line")
        self.assertIn(b"^Y Copy part", end)
        os.write(self.master, b"\x19")
        _, part = self.copy_result()
        self.assertNotIn(b"First reply line", part)
        self.assertTrue(part.endswith(b"\nLast reply line"))
        self.frame(b"\x1b[C", b"SCRIPTED ACTIVE codex", no_copy=True)
        self.assertEqual(self.starts.read_text().splitlines(), ["codex", "codex"])
        self.quit_browser()

    def test_commands_filter_matches_tasks_and_keys(self):
        self.launch("answer")
        menu = self.frame(b"\x10", b"Enter Choose")
        self.assertIn(b"1 / 8", menu)
        self.assertIn(b"^N", menu)
        found = self.frame(b"flag check", b"Enter Choose")
        self.assertIn(b"1 / 1", found)
        self.assertIn(b"Check a command", found)
        self.assertNotIn(b"Browse manuals", found)
        empty = self.frame(b"X", b"No matching commands")
        self.assertIn(b"^U Clear", empty)
        self.frame(b"\x15", b"1 / 8")
        self.frame(b"f5", b"Reload the list")
        self.frame(b"\x1b", b"Ask a question")
        self.quit_browser()

    def test_review_page_keys_do_not_skip_question_text(self):
        self.launch("answer")
        self.frame(b"@\r", b"CLI default")
        self.frame(b"\r", b"Ask a question")
        # At this size each 66-cell token fills exactly one review row.
        text = "".join(f"row{i:02}" + "x" * 61 for i in range(36))
        self.frame(b"\x1b[200~" + text.encode() + b"\x1b[201~\x16", b"Review before sending")
        review = self.frame(b"\x16", b"Enter Send")
        # Exclude the fixed draft summary, which displays a truncated token.
        token = rb"row(\d+)x{61}"
        first = re.findall(token, review)
        if not first:  # The instructions may fill a short first page.
            first = re.findall(token, self.frame(b"\x1b[6~", b"Enter Send"))
        self.assertTrue(first)
        self.assertEqual(int(first[0]), 0)
        second = re.findall(token, self.frame(b"\x1b[6~", b"Enter Send"))
        self.assertTrue(first and second)
        self.assertEqual(int(second[0]), int(first[-1]) + 1)
        self.assertEqual(re.findall(token, self.frame(b"\x1b[5~", b"Enter Send")), first)
        self.assertFalse(self.starts.exists())
        self.quit_browser()

    def test_wait_animation_elapsed_time_and_cancel_in_short_terminal(self):
        self.launch("stall", size=(18, 80))
        self.frame(b"@\r", b"CLI default")
        self.frame(b"\r", b"Ask a question")
        waiting = self.frame(b"Wait here\r", b"Esc Cancel")
        self.assertIn(b"Working", waiting)
        self.assertIn(b"Waiting for reply", waiting)
        # Read actual redraws until the displayed clock advances. A busy
        # terminal may skip animation steps, so accept any distinct pulses.
        pulses = set()
        for _ in range(20):
            plain = re.sub(r"\x1b\[[0-9;]*m", "", waiting.decode())
            status = re.search(r"([▁-█]+)\s+Working[^\d\x1b]*(\d+)s", plain)
            self.assertIsNotNone(status)
            pulses.add(status[1])
            if int(status[2]) >= 1 and len(pulses) > 1:
                break
            waiting = self.expect(b"\x1b[?2026l")
            if b"Agent failed" in waiting:
                test_agents.fixture_failure(self, "Agent failed")
            self.assertNotIn(b"\x1b[2K", waiting)
            self.assertLess(len(waiting), 180)
        else:
            self.fail("The waiting indicator did not animate and advance its timer")
        pids = test_agents.wait_for_agent(self)
        restored = self.frame(b"\x1b", b"Enter Send")
        self.assertIn(b"Wait here", restored)
        assert_stopped(self, pids)
        self.quit_browser()


if __name__ == "__main__":
    unittest.main(verbosity=2)
