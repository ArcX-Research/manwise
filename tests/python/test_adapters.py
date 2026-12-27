"""Failure feedback and SSH configuration stay local and data-only."""
import json
from pathlib import Path
import subprocess
import tempfile
import time
import unittest

from harness import BUILD, UNCONFINED


def run(*args, data=None):
    return subprocess.run([BUILD / "test-server", *args], input=data, capture_output=True, text=True, timeout=12)


class AdapterTests(unittest.TestCase):
    def test_remote_settings(self):
        options = ["--manpath", "/srv/remote-only/manuals", "--sandbox", "require", "--source-trust", "system"]
        done = run("client-config", "--ssh", "reader@docs", *options)
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual(json.loads(done.stdout)["mcpServers"]["manwise"], {
            "command": "ssh", "args": ["-T", "-oBatchMode=yes", "--", "reader@docs", "manwise", "serve", *options]})

    def test_rejects_unsafe_remote_arguments(self):
        for args in (["-p22"], ["-oProxyCommand=x"], ["x@-h"], ["a@b@c"], ["a b"], ["a\nb"], ["x;id"],
                     ["docs", "--audit-log", "/tmp/$(date)"], ["docs", "--manpath", "/srv/$HOME"],
                     ["docs", "--manpath", "relative"], ["docs", "--timeout-ms", " 123"]):
            with self.subTest(args=args):
                done = run("client-config", "--ssh", *args)
                self.assertEqual((done.returncode, done.stdout), (2, ""))
        self.assertEqual(run("serve", "--ssh", "docs").returncode, 2)

    def test_feedback_never_echoes_operands_or_errors(self):
        # Keep host sandbox probes and per-viewer setup out of this short hook test.
        # test_sandbox.py exercises confinement separately.
        options = (*UNCONFINED, "--manpath", str(Path(__file__).resolve().parents[1] / "fixtures"))
        for client, event, tool, response in (
            ("claude-code", "PostToolUseFailure", "Bash", None),
            ("codex", "PostToolUse", "Bash", {"exit_code": 2}),
            ("gemini", "AfterTool", "run_shell_command", {"error": "secret"}),
        ):
            with self.subTest(client=client), tempfile.TemporaryDirectory() as tmp:
                marker = Path(tmp) / "marker"
                data = {"hook_event_name": event, "tool_name": tool, "tool_response": response, "error": "secret",
                        "tool_input": {"command": f"fetchit --max-tiem 3 secret > {marker}"}}
                start = time.monotonic()
                done = run("hook", "--client", client, *options, data=json.dumps(data))
                self.assertEqual(done.returncode, 0)
                self.assertFalse(marker.exists())
                self.assertNotIn("secret", done.stdout + done.stderr)
                self.assertTrue(done.stdout, f"No hook feedback after {time.monotonic() - start:.3f}s")
                reply = json.loads(done.stdout)["hookSpecificOutput"]
                self.assertEqual(reply["hookEventName"], event)
                note = reply["additionalContext"]
                self.assertIn("fetchit(1)", note)
                self.assertIn("--max-tiem", note)
                self.assertIn("--max-time", note)
                self.assertLess(len(note), 1500)

    def test_abstains_on_ambiguous_and_unrelated_events(self):
        base = {"hook_event_name": "PostToolUseFailure", "tool_name": "Bash",
                "tool_input": {"command": "fetchit --max-tiem 3"}}
        for data in ["[]", "{", '{"a":1,"a":2}', " " * 66000,
                     json.dumps(dict(base, hook_event_name="PreToolUse")),
                     json.dumps(dict(base, tool_name="Read")), json.dumps(dict(base, is_interrupt=True)),
                     json.dumps(dict(base, tool_input={"command": "fetchit --max-time 2"})),
                     json.dumps(dict(base, tool_input={"command": "fetchit " + "x" * 4096}))]:
            done = run("hook", "--client", "claude-code", data=data)
            self.assertEqual((done.returncode, done.stdout), (0, ""))
        for response in ({"exit_code": 0}, "exit code 1", None):
            data = json.dumps(dict(base, hook_event_name="PostToolUse", tool_response=response))
            self.assertEqual(run("hook", "--client", "codex", data=data).stdout, "")
