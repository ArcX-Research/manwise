"""Mouse and keyboard scrolling in the results, preview and manual reader."""
import os
from pathlib import Path
import re
import signal
import tempfile
import time
import unittest

from harness import UNCONFINED
import test_agents
import test_terminal


class ScrollTests(unittest.TestCase):
    resize = test_terminal.TerminalTests.resize
    start = test_terminal.TerminalTests.start
    cleanup_process = test_terminal.TerminalTests.cleanup_process
    expect = test_terminal.TerminalTests.expect
    expect_exit = test_terminal.TerminalTests.expect_exit
    press = test_terminal.TerminalTests.press

    def launch(self, size=(24, 100), extra=0):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        root = Path(directory.name).resolve()
        names = ["test", "testa", "testb"] + [f"test{i:02}" for i in range(extra)]
        (root / "whatis").write_text("".join(f"{name}(1) - scroll fixture\n" for name in names))
        (root / "man1").mkdir()
        for name in names:
            lines = [f"{name.upper()}(1)"] + [f"{name} row {i:03}" for i in range(2, 111)]
            lines[8] += " wrapped text" * 13 + " end of wrap"
            if name == "testb":
                lines = lines[:6]
            (root / "man1" / f"{name}.1").write_text("\n".join(lines) + "\n")
        self.start("browse", *UNCONFINED, "--manpath", str(root), size=size)
        self.expect(b"indexed")
        return self.frame(b"/test", b"test row 002")

    def frame(self, keys, wait_for=None):
        """Collect a whole redraw, skipping interim loading frames."""
        footer = b"F1 Help  ^Q Quit"
        os.write(self.master, keys)
        before = b""
        if wait_for:
            before = self.expect(wait_for).rsplit(footer, 1)[-1] + wait_for
        return before + self.expect(footer)

    def rows(self, frame):
        rows = [int(n) for n in re.findall(rb"test row (\d{3})", frame)]
        self.assertTrue(rows, frame)
        self.assertEqual(rows, list(range(rows[0], rows[-1] + 1)))
        return rows

    def quit_browser(self):
        os.write(self.master, b"\x11")
        self.expect(b"\x1b[?1002l")
        self.expect(b"\x1b[?1006l")
        self.expect_exit()

    def test_preview_wheel_and_reader_keep_position(self):
        first = self.rows(self.launch())
        preview = self.frame(b"\x1b[<65;80;10M")
        moved = self.rows(preview)
        self.assertGreater(moved[-1], first[-1])
        self.assertIn(f"Line {moved[0]} / 110".encode(), preview)
        self.assertEqual(self.rows(self.frame(b"\x1b[<64;80;10M")), first)
        self.assertEqual(self.rows(self.frame(b"\x1b[<65;80;10M")), moved)
        # A right click on the second result must not change the selection or query.
        reader = self.frame(b"\x1b[<2;5;8M\x1b[<2;5;8m\r", b" of 110")
        self.assertIn(f"Line {moved[0]} of 110".encode(), reader)
        self.assertEqual(self.rows(reader)[0], moved[0])
        self.assertGreater(self.rows(self.frame(b"\x1b[<65;80;10M"))[0], moved[0])
        self.assertEqual(self.rows(self.frame(b"\x1b[<64;80;10M"))[0], moved[0])
        self.quit_browser()

    def test_click_result_description_then_open_selection(self):
        self.launch()
        # The second result occupies rows 8 (topic) and 9 (description).
        click = b"\x1b[<0;5;9M\x1b[<0;5;9m"
        preview = self.frame(click, b"testa row 002")
        self.assertIn(b"2 / 3", preview)
        self.assertNotIn(b"test row 002", preview)
        reader = self.frame(click, b"Line 1 of 110")
        self.assertIn(b"testa row 002", reader)
        self.quit_browser()

    def test_sidebar_thumb_tracks_selection_when_several_results_share_a_cell(self):
        first = self.launch(extra=28)
        self.assertIn(b"1 / 31", first)
        self.assertIn(b"\x1b[6;28H\x1b[7m (1)", first)
        self.assertIn(b"\x1b[6;33H\x1b[1m" + "█".encode(), first)
        # The first two results share the top cell in the 17-row track.
        self.frame(b"\x1b[B", b"2 / 31")
        held = self.frame(b"\x1b[<0;33;6M\x1b[<0;33;6m", b"2 / 31")
        self.assertIn(b"2 / 31", held)
        last = self.frame(b"\x1b[<0;33;22M\x1b[<0;33;22m", b"31 / 31")
        self.assertIn(b"\x1b[22;33H\x1b[1m" + "█".encode(), last)
        self.quit_browser()

    def test_click_input_uses_terminal_cells(self):
        self.launch()
        # /test starts at column 6. Insert a two-cell character before s,
        # then click between s and t in the displayed query.
        edit = self.frame(b"\x1b[<0;9;2M\x1b[<0;9;2m" + "漢".encode(), "漢".encode())
        self.assertIn("/te漢st".encode(), edit)
        edit = self.frame(b"\x1b[<0;12;2M\x1b[<0;12;2mX", b"X")
        self.assertIn("/te漢sXt".encode(), edit)
        self.quit_browser()

    def test_click_wrapped_preview_opens_its_logical_line(self):
        preview = self.launch()
        # Row 15 continues manual line 9, which started on row 14.
        self.assertIn(b"test row 009 wrapped text", preview)
        reader = self.frame(b"\x1b[<0;40;15M\x1b[<0;40;15m", b" of 110")
        self.assertIn(b"Line 9 of 110", reader)
        self.assertEqual(self.rows(reader)[0], 9)
        self.quit_browser()

    def test_click_preview_track_and_drag_to_top(self):
        first = self.rows(self.launch())
        bottom = self.frame(b"\x1b[<0;99;22M", b"test row 110")
        self.assertEqual(self.rows(bottom)[-1], 110)
        self.assertEqual(self.preview_track(bottom)[22], "█")
        top = self.frame(b"\x1b[<32;99;6M", b"test row 002")
        self.assertEqual(self.rows(top), first)
        self.assertEqual(self.preview_track(top)[6], "█")
        # The release and preceding reports must not insert query characters.
        self.frame(b"\x1b[<0;99;6mb", b"testb row 006")
        self.quit_browser()

    def test_press_on_thumb_keeps_wrapped_position_until_drag(self):
        self.launch()
        for view, top, label in (("preview", 6, b"Line 9 / 110"), ("reader", 5, b"Line 9 of 110")):
            with self.subTest(view=view):
                if view == "reader":
                    self.frame(b"\r", b"Line 1 of 110")
                # One row into line 9, the visible thumb represents several possible positions.
                for _ in range(9):
                    frame = self.frame(b"\x1b[<65;80;10M")
                self.assertIn(label, frame)
                self.assertNotIn(b"test row 009", frame)
                self.assertIn(b"end of wrap", frame)
                thumb = next(y for y, cell in self.preview_track(frame).items() if cell == "█")
                self.assertTrue(top < thumb < 22)
                held = self.frame(f"\x1b[<0;99;{thumb}M".encode())
                dragged = self.frame(f"\x1b[<32;99;{top}M".encode(), b"test row 002")
                os.write(self.master, f"\x1b[<0;99;{top}m".encode())
                self.assertEqual(self.rows(dragged)[0], 2)
                self.assertEqual(self.rows(held), self.rows(frame))
                self.assertIn(label, held)
                self.assertIn(b"end of wrap", held)
        self.quit_browser()

    def test_clicks_cannot_approve_send_or_run(self):
        # Isolate PATH and HOME with the same fake agents used for keyboard tests.
        test_agents.AgentTests.launch(self)
        self.press(b"Leave this draft unsent\r", b"Choose an agent")
        picker = test_agents.AgentTests.picker(self, b"\r")
        # Clicking the pending send hint and a model must still leave an editable draft.
        send_hint = test_agents.click_label(self, b"Enter Send", picker)
        model = test_agents.click_label(self, b"CLI default", picker)
        self.press(send_hint + model, b"Leave this draft unsent")
        self.press(test_agents.click_label(self, b"Enter Send") + b"\x16", b"Review before sending")
        self.expect(b"History")
        self.press(test_agents.click_label(self, b"Enter Send") + b"\x16", b"Review before sending")
        self.expect(os.fsencode(self.root / "codex"))
        self.press(test_agents.click_label(self, b"Enter Send") + b"\x16", b"Review before sending")
        self.assertFalse(self.starts.exists())
        self.press(b"\x0e", b"Ask a question or describe a task")
        self.press(b"where am I?", b"pwd")
        self.press(b"\x12", b"Review local command")
        os.write(self.master, test_agents.click_label(self, b"Enter Run") + b"\x1b")
        self.assertNotIn(b"Running locally", self.expect(b"where am I?"))
        self.quit_browser()
        self.assertFalse(self.starts.exists())

    def test_fragmented_sgr_and_legacy_mouse_reports(self):
        first = self.rows(self.launch(size=(54, 200)))
        # A cursor-left redraw separates the two writes without a sleep.
        pending = self.frame(b"\x1b[D\x1b[<65;15")
        self.assertEqual(self.rows(pending), first)
        moved = self.rows(self.frame(b"0;20M"))
        self.assertGreater(moved[-1], first[-1])
        # X10 encodes coordinates as raw bytes, including values above ASCII.
        up = b"\x1b[M" + bytes((64 + 32, 150 + 32, 20 + 32))
        self.assertEqual(self.rows(self.frame(up)), first)
        self.quit_browser()

    def test_suspend_releases_and_resume_restores_mouse_reporting(self):
        first = self.rows(self.launch())
        os.write(self.master, b"\x1a")
        try:
            self.expect(b"\x1b[?1002l")
            self.expect(b"\x1b[?1006l")
            self.expect(b"\x1b[?1049l")
            # Wait for the actual stop so SIGCONT cannot arrive too early.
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
        self.expect(b"\x1b[?1002h")
        self.expect(b"\x1b[?1006h")
        self.assertEqual(self.rows(self.expect(b"F1 Help  ^Q Quit")), first)
        self.assertGreater(self.rows(self.frame(b"\x1b[<65;80;10M"))[-1], first[-1])
        self.quit_browser()

    def test_page_keys_scroll_wrapped_preview_and_list_wheel_resets_it(self):
        preview = self.launch()
        self.assertIn(b"end of wrap", preview)
        first = self.rows(preview)
        second = self.rows(self.frame(b"\x1b[6~"))
        self.assertGreater(second[-1], first[-1])
        self.assertLessEqual(second[0], first[-1] + 1)
        self.assertEqual(self.rows(self.frame(b"\x1b[5~")), first)
        self.assertEqual(self.rows(self.frame(b"\x1b[6~")), second)
        next_item = self.frame(b"\x1b[<65;5;10M", b"testa row 002")
        self.assertIn(b"2 / 3", next_item)
        previous = self.frame(b"\x1b[<64;5;10M", b"test row 002")
        self.assertIn(b"1 / 3", previous)
        self.assertEqual(self.rows(previous), first)
        self.quit_browser()

    def test_centered_panes_use_terminal_coordinates(self):
        first = self.rows(self.launch(size=(54, 200)))
        moved = self.rows(self.frame(b"\x1b[<65;150;20M"))
        self.assertGreater(moved[-1], first[-1])
        # Column 60 lies in the list once the centered pane offset is applied.
        next_item = self.frame(b"\x1b[<65;60;20M", b"testa row 002")
        self.assertIn(b"2 / 3", next_item)
        self.quit_browser()

    def preview_track(self, frame):
        # At 100x24 the preview occupies rows 6-22. Its ASCII body must
        # leave column 99 free even where the long line wraps.
        track = {}
        for row, col, text in re.findall(r"\x1b\[(\d+);(\d+)H\x1b\[[0-9;]*m([^\x1b]*)", frame.decode()):
            y, x = int(row), int(col)
            if 6 <= y <= 22:
                if x == 99:
                    track[y] = text
                else:
                    self.assertLessEqual(x + len(text), 99)
        return track

    def test_preview_indicator_moves_to_bottom_and_disappears_on_short_pages(self):
        frame = self.launch()
        previous = 0
        for _ in range(10):
            track = self.preview_track(frame)
            self.assertEqual(sorted(track), list(range(6, 23)))
            self.assertCountEqual(track.values(), ["█"] + ["│"] * 16)
            thumb = next(y for y in track if track[y] == "█")
            if not previous:
                self.assertEqual(thumb, 6)
            self.assertGreater(thumb, previous)
            if self.rows(frame)[-1] == 110:
                self.assertEqual(thumb, 22)
                break
            self.assertLess(thumb, 22)
            previous = thumb
            frame = self.frame(b"\x1b[6~")
        else:
            self.fail("Page Down did not reach the end of the preview")
        short = self.frame(b"b", b"testb row 006")
        self.assertEqual(self.preview_track(short), {})
        # A wheel event cannot shift a short page out of its viewport.
        reader = self.frame(b"\x1b[<65;80;10M\r", b" of 6")
        self.assertIn(b"Line 1 of 6", reader)
        self.assertNotIn("█".encode(), reader)
        self.quit_browser()


if __name__ == "__main__":
    unittest.main(verbosity=2)
