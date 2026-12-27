"""Cancel an offline AI agent while its registered Manwise viewer is busy."""
import os
from pathlib import Path
import signal
import tempfile
import unittest

from harness import BUILD, assert_stopped, wait_pids
import test_agents


class AgentCleanupTests(unittest.TestCase):
    resize = test_agents.AgentTests.resize
    start = test_agents.AgentTests.start
    cleanup_process = test_agents.AgentTests.cleanup_process
    expect = test_agents.AgentTests.expect
    expect_exit = test_agents.AgentTests.expect_exit
    press = test_agents.AgentTests.press
    launch = test_agents.AgentTests.launch
    choose = test_agents.AgentTests.choose
    quit_browser = test_agents.AgentTests.quit_browser

    def test_escape_stops_agent_server_and_nested_viewer(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        manuals = Path(directory.name).resolve()
        index = manuals / "whatis"
        index.write_text("demo(1) - offline fixture\n")
        self.launch("--manpath", str(manuals), "--timeout-ms", "10000")
        # With no index, fake-man synthesizes the requested hanging page.
        index.unlink()
        expected = {"command": str(BUILD / "test-server"), "args": self.server_args}
        (self.root / "stub.py").write_text(f"""
import json
import os
from pathlib import Path
import sys
sys.dont_write_bytecode = True
sys.path.insert(0, {str(Path(__file__).resolve().parent)!r})
from harness import Session, wait_pids

root = Path(__file__).parent
sys.stdin.buffer.read()
config = json.loads(sys.argv[sys.argv.index("--mcp-config") + 1])
server = config["mcpServers"]["manwise_local"]
assert server == {expected!r}
with Session(binary=server["command"], args=server["args"]) as session:
    session.start("read_manual", topic="hang")
    wait_pids({str(manuals)!r})
    (root / "pids").write_text("%d %d" % (os.getpid(), session.process.pid))
    session.read(timeout=12)
""")
        self.choose(b"claude\r")
        self.press(b"Hello\r", b"Waiting for reply")
        agent, server = test_agents.wait_for_agent(self)
        viewer, child = wait_pids(manuals)
        self.assertGreater(viewer, 1)
        try:
            self.assertGreater(child, 1)
            self.assertEqual(os.getpgid(viewer), viewer)
            self.assertNotEqual(os.getpgid(agent), viewer)
            self.press(b"\x1b", b"Enter Send")
            assert_stopped(self, [agent, server, viewer, child])
        except BaseException:
            # A regression can leave the viewer in its own session forever.
            try:
                os.killpg(viewer, signal.SIGKILL)
            except ProcessLookupError:
                pass
            raise
        self.quit_browser()


if __name__ == "__main__":
    unittest.main(verbosity=2)
