"""Compact views retain their actions and a clickable way to quit."""
import os
import re
import signal
import unittest

from harness import assert_stopped
import test_agents


class FooterTests(unittest.TestCase):
    resize = test_agents.AgentTests.resize
    cleanup_process = test_agents.AgentTests.cleanup_process
    expect = test_agents.AgentTests.expect
    expect_exit = test_agents.AgentTests.expect_exit

    start = test_agents.AgentTests.start
    press = test_agents.AgentTests.press
    picker = test_agents.AgentTests.picker

    def long_picker(self):
        test_agents.AgentTests.launch(self)
        test_agents.AgentTests.cache_models(self, [
            {"slug": f"orbit-{i:02}", "display_name": f"Orbit {i:02}", "priority": i,
             "visibility": "list", "supported_reasoning_levels": [{"effort": "low"}]}
            for i in range(60)
        ])
        return self.picker(b"@")

    def row_of(self, frame, label):
        self.assertIn(label, frame)
        return int(re.findall(rb"\x1b\[(\d+);\d+H", frame[:frame.index(label)])[-1])

    def test_picker_footer_stays_in_place_while_expanding_and_paging(self):
        initial = self.long_picker()
        footer = self.row_of(initial, b"^Q Quit")
        self.assertEqual(self.row_of(initial, b"Enter Expand"), footer)
        expanded = self.picker(b"\r")
        self.assertEqual(self.row_of(expanded, b"^Q Quit"), footer)
        self.assertIn(b"CLI default", expanded)
        self.assertEqual(expanded.count(b"@codex"), 1)
        selected = []
        for key in (b"\x1b[6~", b"\x1b[6~", b"\x1b[5~"):
            page = self.picker(key)
            self.assertEqual(page.count(b"@codex"), 1)
            self.assertEqual(self.row_of(page, b"^Q Quit"), footer)
            self.assertEqual(self.row_of(page, b"Tab Effort"), footer)
            row = self.row_of(page, b"Effort  default")
            self.assertLess(row, footer)
            labels = [label for label in re.findall(rb"Orbit \d\d", page)
                      if self.row_of(page, label) == row]
            self.assertEqual(len(labels), 1)
            selected.append(labels[0])
        self.assertLess(selected[0], selected[1])
        self.assertEqual(selected[2], selected[0])
        closed = self.picker(b"\x1b[D")
        self.assertNotIn(b"Orbit ", closed)
        self.assertEqual(self.row_of(closed, b"Enter Expand"), footer)
        self.assertEqual(self.row_of(closed, b"^Q Quit"), footer)
        test_agents.AgentTests.quit_browser(self)

    def test_picker_effort_hint_and_model_label_are_clickable(self):
        self.long_picker()
        self.picker(b"\r")
        first = self.picker(b"\x1b[B")
        changed = self.picker(test_agents.click_label(self, b"Tab Effort", first))
        self.assertEqual(self.row_of(changed, b"Orbit 00"), self.row_of(changed, b"Effort  low"))
        os.write(self.master, test_agents.click_label(self, b"Orbit 00", changed))
        editor = self.expect(b"Ask a question").rsplit(b"\x1b[?2026h", 1)[-1]
        self.assertIn("orbit-00 · low".encode(), editor)
        self.assertFalse(self.starts.exists())
        test_agents.AgentTests.quit_browser(self)

    def test_effort_dots_focus_a_model_without_connecting(self):
        self.long_picker()
        frame = self.picker(b"\r")
        row = self.row_of(frame, b"Orbit 00")
        before = frame[:frame.index("···".encode())]
        col = int(re.findall(rb"\x1b\[\d+;(\d+)H", before)[-1]) + 1
        changed = self.picker(f"\x1b[<0;{col};{row}M\x1b[<0;{col};{row}m".encode())
        self.assertEqual(self.row_of(changed, b"Orbit 00"), self.row_of(changed, b"Effort  low"))
        filtered = self.picker(b"\x1b[200~Orbit 42\x1b[201~")
        self.assertIn(b"1 match", filtered)
        self.assertNotIn(b"Orbit 00", filtered)
        self.assertFalse(self.starts.exists())
        test_agents.AgentTests.quit_browser(self)

    def frame(self, keys, label, action):
        os.write(self.master, keys)
        frame = self.expect(label) + label + self.expect(b"\x1b[?2026l")
        frame = frame.rsplit(b"\x1b[?2026h", 1)[-1]

        def position(text):
            self.assertIn(text, frame)
            return tuple(map(int, re.findall(rb"\x1b\[(\d+);(\d+)H", frame[:frame.index(text)])[-1]))

        row, col = position(b"^Q Quit")
        self.assertLessEqual(row, 10)
        self.assertEqual(col, 31)
        self.assertEqual(position(action)[0], row)
        self.assertNotIn("…".encode(), frame[frame.index(action):])
        return frame

    def test_minimum_size_footer_and_mouse_cancellation(self):
        test_agents.AgentTests.launch(self, mode="stall")
        self.expect(b"\x1b[?2026l")
        self.resize(10, 40)
        self.process.send_signal(signal.SIGWINCH)
        self.frame(b"", b"Ask a question", b"/ search")
        self.frame(b"\x10", b"Commands", b"Enter Choose")
        self.frame(b"\x1b", b"Ask a question", b"/ search")
        self.frame(b"@", b"Choose an agent", b"Enter Expand")
        self.frame(b"\r", b"CLI default", b"Enter Choose")
        self.frame(b"\r", b"Ask a question", b"Enter Send")
        self.frame(b"Wait here\x16", b"Review before sending", b"Esc Edit")
        waiting = self.frame(b"\r", b"Waiting for reply", b"Esc Cancel")
        self.assertIn(b"\x1b[8;4H\x1b[0m" + ("─" * 34).encode(), waiting)
        pids = test_agents.wait_for_agent(self)
        draft = self.frame(test_agents.click_label(self, b"Esc Cancel", waiting), b"Wait here", b"Enter Send")
        assert_stopped(self, pids)
        os.write(self.master, test_agents.click_label(self, b"^Q Quit", draft))
        self.expect_exit()


if __name__ == "__main__":
    unittest.main(verbosity=2)
