"""The one-shot command: one tool call per process, for scripts and hooks."""
import json
import signal
import subprocess
import tempfile
import unittest

from harness import BUILD, UNCONFINED, assert_stopped, wait_pids


def call(*args, binary="test-server", timeout=10):
    return subprocess.run([str(BUILD / binary), "call", *args], capture_output=True, text=True, timeout=timeout)


class CallTests(unittest.TestCase):
    def test_prints_the_structured_result(self):
        done = call("read_manual", '{"topic": "test", "limit": 3}')
        self.assertEqual(done.returncode, 0, done.stderr)
        data = json.loads(done.stdout)
        self.assertEqual((data["status"], data["start_line"], data["next_start_line"]), ("ok", 1, 4))
        self.assertIn("TEST(1)", data["text"])
        found = json.loads(call("find_in_manual", '{"topic":"test","query":"--beta"}').stdout)
        self.assertEqual(found["matches"][0]["line"], 7)

    def test_tool_errors_exit_one_and_misuse_exits_two(self):
        missing = call("read_manual", '{"topic": "missing"}')
        self.assertEqual((missing.returncode, json.loads(missing.stdout)["code"]), (1, "not_found"))
        invalid = call("read_manual", '{"topic": "../x"}')
        self.assertEqual((invalid.returncode, json.loads(invalid.stdout)["code"]), (1, "invalid_arguments"))
        required = call("read_manual")
        self.assertEqual((required.returncode, json.loads(required.stdout)["code"]), (1, "invalid_arguments"))
        for args in [["no_such_tool"], ["read_manual", "[]"], ["read_manual", "{"], ["read_manual", "{}", "extra"], []]:
            done = call(*args)
            self.assertEqual((done.returncode, done.stdout), (2, ""), args)
            self.assertTrue(done.stderr)

    def test_options_apply(self):
        with tempfile.TemporaryDirectory() as d:
            slow = call("read_manual", '{"topic": "hang"}', "--timeout-ms", "1000", "--manpath", d, *UNCONFINED)
            self.assertEqual((slow.returncode, json.loads(slow.stdout)["code"]), (1, "timeout"))
            assert_stopped(self, wait_pids(d))

    def test_real_manual(self):
        done = call("read_manual", '{"topic": "man", "section": "1", "limit": 5}', binary="manwise")
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertIn("man1", json.loads(done.stdout)["source"])

    def test_interrupt_stops_the_viewer(self):
        with tempfile.TemporaryDirectory() as d:
            process = subprocess.Popen([str(BUILD / "test-server"), "call", "read_manual", '{"topic": "hang"}', "--manpath", d, *UNCONFINED],
                                       stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            pids = wait_pids(d)
            process.send_signal(signal.SIGTERM)
            out, err = process.communicate(timeout=5)
            self.assertEqual((process.returncode, out), (2, b""))
            self.assertIn(b"interrupted", err)
            assert_stopped(self, pids)


if __name__ == "__main__":
    unittest.main(verbosity=2)
