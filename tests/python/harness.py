"""Shared client for the protocol tests (standard library only)."""
import json
import os
from pathlib import Path
import select
import subprocess
import time

BUILD = Path(os.environ.get("MANWISE_BUILD", "build")).resolve()
# The scripted formatter writes process IDs and render counts into a test's
# manual directory: the very writes a sandbox denies. Tests that read those
# files start the server with these options; test_sandbox.py checks the same
# limits with the sandbox on.
UNCONFINED = ("--sandbox", "off")
MODERN = {
    "io.modelcontextprotocol/protocolVersion": "2026-07-28",
    "io.modelcontextprotocol/clientInfo": {"name": "manwise-tests", "version": "1"},
    "io.modelcontextprotocol/clientCapabilities": {},
}


class Session:
    def __init__(self, binary="test-server", args=(), env=None, modern=False, pass_fds=(), preexec_fn=None, response_timeout=5):
        self.process = subprocess.Popen(
            [str(BUILD / binary), *args], stdin=subprocess.PIPE,
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0, env=env, pass_fds=pass_fds,
            preexec_fn=preexec_fn,
        )
        self.buffer = b""
        self.counter = 0
        self.modern = modern
        self.response_timeout = response_timeout
        self.exits = (0,)  # Exit statuses close() accepts; a test that makes the server fail widens it.
        if not modern:
            result = self.call("initialize", {
                "protocolVersion": "2025-11-25", "capabilities": {},
                "clientInfo": {"name": "tests", "version": "1"},
            })
            assert result["result"]["protocolVersion"] == "2025-11-25", result
            self.send({"jsonrpc": "2.0", "method": "notifications/initialized"})

    def send_bytes(self, data):
        while data:
            n = os.write(self.process.stdin.fileno(), data)
            data = data[n:]

    def send(self, message):
        self.send_bytes(json.dumps(message).encode() + b"\n")

    def read(self, timeout=5):
        deadline = time.monotonic() + timeout
        while b"\n" not in self.buffer:
            left = deadline - time.monotonic()
            if left <= 0 or not select.select([self.process.stdout], [], [], left)[0]:
                raise AssertionError("Timed out waiting for protocol response")
            block = os.read(self.process.stdout.fileno(), 65536)
            if not block:
                raise AssertionError("Server closed: " + self.process.stderr.read().decode(errors="replace"))
            self.buffer += block
        line, self.buffer = self.buffer.split(b"\n", 1)
        return json.loads(line)

    def silent(self, seconds=0.3):
        """True when the server sends nothing for a while."""
        return b"\n" not in self.buffer and not select.select([self.process.stdout], [], [], seconds)[0]

    def message(self, method, params=None):
        self.counter += 1
        params = dict(params or {})
        if self.modern:
            params["_meta"] = MODERN
        return {"jsonrpc": "2.0", "id": self.counter, "method": method, "params": params}

    def request(self, method, params=None):
        self.send(self.message(method, params))
        return self.counter

    def call(self, method, params=None):
        identity = self.request(method, params)
        result = self.read(timeout=self.response_timeout)
        assert result["id"] == identity, result
        return result

    def start(self, name, **args):
        """Send a tool call without waiting for its result."""
        return self.request("tools/call", {"name": name, "arguments": args})

    def tool(self, name, **args):
        result = self.call("tools/call", {"name": name, "arguments": args})["result"]
        assert json.loads(result["content"][0]["text"]) == result["structuredContent"]
        return result

    def close(self):
        if self.process.stdin and not self.process.stdin.closed:
            self.process.stdin.close()
        try:
            self.process.wait(timeout=4)
        except subprocess.TimeoutExpired:
            self.process.kill()
            self.process.wait()
            raise AssertionError("Server did not stop after EOF")
        err = self.process.stderr.read().decode(errors="replace")
        self.process.stdout.close()
        self.process.stderr.close()
        assert "Sanitizer" not in err and "runtime error:" not in err, err
        assert self.process.returncode in self.exits, f"server exited with {self.process.returncode}: {err}"
        return err

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.close()


def wait_pids(directory, name="pids"):
    path = Path(directory) / name
    deadline = time.monotonic() + 10  # Only how long to wait for a start on a busy host.
    while time.monotonic() < deadline:
        if path.exists() and len(path.read_text().split()) == 2:
            return [int(p) for p in path.read_text().split()]
        time.sleep(0.01)
    raise AssertionError("Fixture did not start")


def assert_none_running(case, marker, server):
    """No process but the server has MARKER (a test's own directory) in its command line."""
    deadline = time.monotonic() + 3
    while time.monotonic() < deadline:
        found = subprocess.run(["pgrep", "-f", marker], capture_output=True, text=True).stdout.split()
        found = [pid for pid in found if int(pid) != server.process.pid]
        if not found:
            return
        time.sleep(0.05)
    case.fail(f"Processes still running for {marker}: {found}")


def assert_stopped(case, pids):
    deadline = time.monotonic() + 3
    while time.monotonic() < deadline:
        live = []
        for pid in pids:
            p = subprocess.run(["ps", "-o", "stat=", "-p", str(pid)], capture_output=True, text=True)
            if p.stdout.strip() and not p.stdout.strip().startswith("Z"):
                live.append(pid)
        if not live:
            return
        time.sleep(0.02)
    case.fail(f"Fixture processes still running: {live}")
