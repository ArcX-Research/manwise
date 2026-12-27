"""Protocol, real manuals, and process-boundary regressions (standard library only)."""
import hashlib
import json
import os
from pathlib import Path
import resource
import signal
import subprocess
import tempfile
import threading
import time
import unittest

from harness import BUILD, MODERN, UNCONFINED, Session, assert_none_running, assert_stopped, wait_pids


class ProtocolTests(unittest.TestCase):
    def test_discovery_both_protocols(self):
        for modern in (False, True):
            with self.subTest(modern=modern), Session(modern=modern) as s:
                tools = s.call("tools/list")["result"]["tools"]
                self.assertEqual([t["name"] for t in tools], ["search_manuals", "read_manual", "find_in_manual", "outline_manual", "lookup_options", "check_command"])
                self.assertTrue(all(t["annotations"]["readOnlyHint"] for t in tools))
                if modern:
                    discovery = s.call("server/discover")["result"]
                    self.assertIn("2026-07-28", discovery["supportedVersions"])
                    self.assertEqual(discovery["_meta"]["io.modelcontextprotocol/serverInfo"]["name"], "manwise")

    def test_version_errors_and_unknown_methods(self):
        with Session(modern=True) as s:
            meta = dict(MODERN, **{"io.modelcontextprotocol/protocolVersion": "2099-01-01"})
            s.send({"jsonrpc": "2.0", "id": 91, "method": "server/discover", "params": {"_meta": meta}})
            self.assertEqual(s.read()["error"]["code"], -32022)
            self.assertEqual(s.call("unknown")["error"]["code"], -32601)
            self.assertEqual(s.call("tools/list", {"cursor": "bad"})["error"]["code"], -32602)

    def test_stateless_requests_follow_the_current_revision(self):
        version = "io.modelcontextprotocol/protocolVersion"
        with Session(modern=True) as s:
            def send(method, meta, **params):
                s.counter += 1
                s.send({"jsonrpc": "2.0", "id": s.counter, "method": method, "params": dict(params, _meta=meta)})
                return s.read()
            anonymous = {k: v for k, v in MODERN.items() if not k.endswith("clientInfo")}
            self.assertTrue(send("tools/list", anonymous)["result"]["tools"])  # clientInfo is optional.
            for broken in [{version: MODERN[version]}, dict(MODERN, **{version: 7}),
                           dict(MODERN, **{"io.modelcontextprotocol/clientInfo": "x"}),
                           dict(MODERN, **{"io.modelcontextprotocol/clientCapabilities": []})]:
                self.assertEqual(send("tools/list", broken)["error"]["code"], -32602, broken)
            self.assertEqual(send("tools/list", {"io.modelcontextprotocol/clientCapabilities": {}})["error"]["code"], -32602)
            # Methods the current revision removed are unknown when asked for in its terms.
            for removed in ["initialize", "ping", "logging/setLevel", "resources/subscribe", "resources/unsubscribe"]:
                self.assertEqual(s.call(removed)["error"]["code"], -32601, removed)
            discovery = s.call("server/discover")["result"]
            refused = send("server/discover", dict(MODERN, **{version: "2025-11-25"}))["error"]
            self.assertEqual((refused["code"], refused["data"]["requested"]), (-32022, "2025-11-25"))
            self.assertLessEqual(set(refused["data"]["supported"]), set(discovery["supportedVersions"]))
            for result in (discovery, s.call("tools/list")["result"]):
                self.assertEqual((result["resultType"], result["cacheScope"]), ("complete", "public"))
                self.assertGreater(result["ttlMs"], 0)
            # Members that belong to features this server does not offer are ignored.
            extra = s.call("tools/call", {"name": "read_manual", "arguments": {"topic": "test", "limit": 1},
                                           "task": {"ttl": 1000}, "inputResponses": {}, "requestState": "x"})["result"]
            self.assertEqual((extra["isError"], extra["resultType"]), (False, "complete"))
            self.assertNotIn("ttlMs", extra)

    def test_handshake_versions(self):
        for asked, answered in [("2025-11-25", "2025-11-25"), ("2025-06-18", "2025-06-18"),
                                ("2024-11-05", "2025-11-25"), ("2026-07-28", "2025-11-25"), ("soon", "2025-11-25")]:
            with self.subTest(asked=asked), Session(modern=True) as s:
                s.modern = False
                result = s.call("initialize", {"protocolVersion": asked, "capabilities": {},
                                               "clientInfo": {"name": "tests", "version": "1"}})["result"]
                self.assertEqual(result["protocolVersion"], answered)
                self.assertEqual((result["serverInfo"]["name"], result["serverInfo"]["title"]), ("manwise", "manwise"))
                self.assertNotIn("resultType", result)
                self.assertIn("result", s.call("ping"))  # Allowed before the handshake completes.
                self.assertEqual(s.call("tools/list")["error"]["code"], -32602)
                s.send({"jsonrpc": "2.0", "method": "notifications/initialized"})
                listed = s.call("tools/list", {"task": {"ttl": 5}})["result"]
                self.assertNotIn("cacheScope", listed)
                self.assertFalse(s.call("tools/call", {"name": "read_manual", "arguments": {"topic": "test"},
                                                       "task": {"ttl": 5}})["result"]["isError"])

    def test_reject_bad_json_and_recover(self):
        with Session() as s:
            invalid = [b'{', b'{"a":1,"a":2}', b'{"a":"\\u0000"}', b'{"a":01}',
                       b'{"a":1.}', b'{"a":"\xff"}', b'{}{}', b'[' * 40 + b']' * 40,
                       b'{"a":1e999}', b'{}\0']
            for raw in invalid:
                s.send_bytes(raw + b"\n")
                self.assertEqual(s.read()["error"]["code"], -32700, raw)
            s.send_bytes(b'x' * 70000 + b'\n')
            self.assertEqual(s.read()["error"]["code"], -32700)
            self.assertIn("result", s.call("ping"))

    def test_notifications_never_invoke_tools(self):
        with Session() as s:
            s.send({"jsonrpc": "2.0", "method": "tools/call", "params": {
                "name": "read_manual", "arguments": {"topic": "hang"}}})
            self.assertIn("result", s.call("ping"))
            self.assertFalse(s.tool("read_manual", topic="test")["isError"])

    def test_input_validation(self):
        with Session() as s:
            for topic in ["--help", "/etc/passwd", "../ls", "ls;id", "$(id)", "ls\n", "a" * 129, "a b", ""]:
                with self.subTest(topic=topic):
                    self.assertEqual(s.tool("read_manual", topic=topic)["structuredContent"]["code"], "invalid_arguments")
            for fields in [{"limit": 0}, {"limit": 201}, {"limit": 1.5}, {"limit": True},
                           {"start_line": -1}, {"section": "1:2"}, {"section": None},
                           {"refresh": "true"}, {"command": "ls"}]:
                self.assertTrue(s.tool("read_manual", topic="test", **fields)["isError"])
            for query in ["-x", ".*", "a|b", "a;id", "a\nb", "", " a", "a" * 129]:
                self.assertEqual(s.tool("search_manuals", query=query)["structuredContent"]["code"], "invalid_arguments")
            for fields in [{"limit": 0}, {"limit": 51}, {"limit": 1.5}, {"start": 0}, {"start": "1"},
                           {"section": "1:2"}, {"start_line": 1}, {"command": "ls"}]:
                self.assertEqual(s.tool("search_manuals", query="demo", **fields)["structuredContent"]["code"], "invalid_arguments")
            unknown = s.tool("read_manual", topic="test", command="ls")["structuredContent"]
            self.assertEqual(unknown["code"], "invalid_arguments")
            self.assertIn('"command"', unknown["message"])
            self.assertIn("limit", s.tool("read_manual", topic="test", limit=0)["structuredContent"]["message"])
            missing = s.call("tools/call", {"name": "read_manual"})["result"]
            self.assertEqual(missing["structuredContent"]["code"], "invalid_arguments")

    def test_ids_are_echoed_without_rounding(self):
        with Session() as s:
            for identity in ["job-9", "", -1, 9007199254740991]:
                s.send({"jsonrpc": "2.0", "id": identity, "method": "ping"})
                self.assertEqual(s.read()["id"], identity)
            s.send({"jsonrpc": "2.0", "id": 9007199254740993, "method": "ping"})
            self.assertEqual(s.read()["error"]["code"], -32600)
            for spelling in ["1.00000000000000001", "1e-400", "9007199254740991.1"]:
                s.send_bytes(('{"jsonrpc":"2.0","id":' + spelling + ',"method":"ping"}\n').encode())
                self.assertEqual(s.read()["error"]["code"], -32600)

    def test_byte_by_byte_and_multiple_messages(self):
        with Session() as s:
            raw = json.dumps({"jsonrpc": "2.0", "id": "fragment", "method": "ping"}).encode() + b"\n"
            for char in raw:
                s.send_bytes(bytes([char]))
            self.assertEqual(s.read()["id"], "fragment")
            s.send_bytes(b'{"jsonrpc":"2.0","id":91,"method":"ping"}\n' * 20)
            for _ in range(20):
                self.assertEqual(s.read()["id"], 91)


class ManualTests(unittest.TestCase):
    def test_large_manuals_are_complete_and_paginated(self):
        # Allow the full viewer deadline for 32 MiB, plus time to deliver the reply.
        with Session(args=["--timeout-ms", "10000"], response_timeout=15) as s:
            start, total_bytes = 1, 0
            while start:
                result = s.tool("read_manual", topic="flood", start_line=start, limit=200)
                self.assertFalse(result["isError"], result)
                data = result["structuredContent"]
                self.assertLessEqual(len(data["text"].encode()), 24000)
                total_bytes += len(data["text"].replace("\n", ""))
                self.assertTrue(data["next_start_line"] is None or data["next_start_line"] > start)
                start = data["next_start_line"]
            self.assertEqual(total_bytes, 400 * 8192)
            first = s.tool("read_manual", topic="large")["structuredContent"]
            self.assertEqual(first["total_lines"], 16385)  # 32 MiB, then a final marker.
            last = s.tool("read_manual", topic="large", start_line=16385)["structuredContent"]
            self.assertEqual(last["text"], "NEEDLE-at-the-end\n")
            self.assertIsNone(last["next_start_line"])
            found = s.tool("find_in_manual", topic="large", query="needle", context=1)["structuredContent"]
            self.assertEqual(found["matches"][0]["line"], 16385)
            self.assertIn("NEEDLE-at-the-end", found["matches"][0]["text"])
            self.assertIsNone(found["next_start_line"])
            beyond = s.tool("read_manual", topic="large", start_line=16777218)["structuredContent"]
            self.assertEqual(beyond["text"], "")
            self.assertIsNone(beyond["next_start_line"])

    def test_installed_topic_names_and_subsections(self):
        with tempfile.TemporaryDirectory(prefix="manwise topic fixtures ") as d:
            root = Path(d)
            (root / "man1").mkdir()
            (root / "man3").mkdir()
            names = [("_private", "3"), ("Module::Example", "3"), ("[", "1"),
                     ("wisecrypto", "1ssl")]
            for topic, section in names:
                path = root / ("man" + section[0]) / (topic + "." + section)
                path.write_text(f'.TH FIXTURE {section}\n.SH NAME\n{topic} \\- installed topic fixture\n')
            (root / "man1/wrongsection.1").write_text('.TH WRONG 1\n.SH NAME\nwrongsection \\- wrong section\n')
            with Session(binary="manwise", args=["--manpath", d]) as s:
                for topic, section in names:
                    with self.subTest(topic=topic, section=section):
                        result = s.tool("read_manual", topic=topic, section=section)
                        self.assertFalse(result["isError"], result)
                        data = result["structuredContent"]
                        self.assertIn("installed topic fixture", data["text"])
                        self.assertIn(topic + "." + section, data["source"])
                        self.assertEqual(data["section"], section)
                        found = s.tool("find_in_manual", topic=topic, section=section, query="fixture")
                        self.assertFalse(found["isError"], found)
                missing = s.tool("read_manual", topic="wrongsection", section="1ssl")
                self.assertEqual(missing["structuredContent"]["code"], "not_found")

    def test_host_selected_manual_directory(self):
        with tempfile.TemporaryDirectory(prefix="manwise manuals ") as d:
            root = Path(d)
            (root / "man1").mkdir()
            (root / "man1/wisedemo.1").write_text('.TH WISEDEMO 1\n.SH NAME\nwisedemo \\- local manual fixture\n.SH OPTIONS\nA documented option.\n')
            with Session(binary="manwise", args=["--manpath", d]) as s:
                result = s.tool("read_manual", topic="wisedemo")["structuredContent"]
                self.assertIn("local manual fixture", result["text"])
                self.assertIn(str(root.resolve()), result["source"])
                self.assertEqual(s.tool("read_manual", topic="man")["structuredContent"]["code"], "not_found")

    def test_read_find_and_pagination(self):
        with Session() as s:
            first = s.tool("read_manual", topic="test", limit=3)["structuredContent"]
            self.assertEqual(first["next_start_line"], 4)
            second = s.tool("read_manual", topic="test", start_line=4)["structuredContent"]
            self.assertTrue(second["cache_hit"])
            self.assertEqual(second["next_start_line"], None)
            matches = s.tool("find_in_manual", topic="test", query="--ALPHA", limit=1, context=0)["structuredContent"]
            self.assertEqual(matches["matches"][0]["line"], 6)
            later = s.tool("find_in_manual", topic="test", query="--ALPHA", start_line=matches["next_start_line"])["structuredContent"]
            self.assertEqual(later["matches"][0]["line"], 8)

    def test_cache_refresh_and_eviction(self):
        with tempfile.TemporaryDirectory() as d, Session(args=["--manpath", d, *UNCONFINED]) as s:
            self.assertEqual(s.tool("read_manual", topic="cached")["structuredContent"]["text"], "render 1\n")
            self.assertTrue(s.tool("read_manual", topic="cached")["structuredContent"]["cache_hit"])
            self.assertEqual(s.tool("read_manual", topic="cached", refresh=True)["structuredContent"]["text"], "render 2\n")
            for i in range(9):
                self.assertFalse(s.tool("read_manual", topic=f"page{i}")["isError"])
            self.assertEqual(s.tool("read_manual", topic="cached")["structuredContent"]["text"], "render 3\n")

    def test_missing_failure_and_search_are_distinct(self):
        with Session() as s:
            self.assertEqual(s.tool("read_manual", topic="missing")["structuredContent"]["code"], "not_found")
            self.assertEqual(s.tool("read_manual", topic="broken")["structuredContent"]["code"], "backend_error")
            self.assertEqual(s.tool("read_manual", topic="placeholder")["structuredContent"]["code"], "backend_error")
            # A manual that is not installed is an error; a search that finds nothing is an answer.
            absent = s.tool("search_manuals", query="missing")
            self.assertFalse(absent["isError"], absent)
            self.assertEqual((absent["structuredContent"]["results"], absent["structuredContent"]["status"]), ([], "ok"))
            self.assertIn("read_manual", absent["structuredContent"]["hint"])
            # The index is given the words as text: its pattern characters are escaped.
            literal = s.tool("search_manuals", query="a+b.c")["structuredContent"]
            self.assertEqual([(r["topic"], r["section"]) for r in literal["results"]], [("a+b.c", "1")])

    def test_result_names_the_section_and_other_sections(self):
        with tempfile.TemporaryDirectory() as d:
            root = Path(d).resolve()
            for section in ("1", "3"):
                (root / ("man" + section)).mkdir()
                (root / ("man" + section) / ("multi." + section)).write_text("fixture\n")
            with Session(args=["--manpath", str(root)]) as s:
                data = s.tool("read_manual", topic="multi")["structuredContent"]
                self.assertEqual(data["source"], str(root / "man1/multi.1"))
                self.assertEqual(data["section"], "1")
                self.assertEqual(data["other_sections"], ["3"])
                plain = s.tool("read_manual", topic="test")["structuredContent"]
                self.assertNotIn("\n", plain["source"])
                self.assertEqual(plain["other_sections"], [])
                self.assertEqual(plain["section"], "1")

    def test_successful_resolver_cannot_substitute_a_base_page_for_a_subsection(self):
        with tempfile.TemporaryDirectory() as d:
            root = Path(d).resolve()
            (root / "man3").mkdir()
            (root / "man3/multi.3").write_text("base manual\n")
            # The scripted resolver reports success and lists multi.3 even for 3p.
            with Session(args=["--manpath", str(root)]) as s:
                for tool in ("read_manual", "outline_manual", "lookup_options"):
                    reply = s.tool(tool, topic="multi", section="3p")
                    self.assertTrue(reply["isError"], reply)
                    self.assertEqual(reply["structuredContent"]["code"], "not_found")
                base = s.tool("read_manual", topic="multi", section="3")["structuredContent"]
                self.assertEqual(base["section"], "3")

    def test_fixture_pages_keep_their_layout_and_sections(self):
        with Session() as s:
            page = s.tool("read_manual", topic="demo")["structuredContent"]
            self.assertTrue(page["source"].endswith("tests/fixtures/man1/demo.1"))
            self.assertEqual(page["source_sha256"], hashlib.sha256(Path(page["source"]).read_bytes()).hexdigest())
            self.assertEqual((page["section"], page["other_sections"]), ("1", ["5"]))
            lines = page["text"].split("\n")
            self.assertEqual(lines[2], "NAME")  # Overstrikes are gone.
            self.assertIn("       -o file, --output=file", lines)
            self.assertNotIn("\b", page["text"])
            other = s.tool("read_manual", topic="demo", section="5")["structuredContent"]
            self.assertEqual((other["section"], other["other_sections"]), ("5", None))  # Only that section was looked up.
            self.assertIn("DEMO(5)", other["text"])
            self.assertEqual(s.tool("find_in_manual", topic="demo", query="--color")["structuredContent"]["matches"][0]["line"], 7)

    def test_text_digest_matches_the_paginated_text(self):
        with Session() as s:
            start, collected, digests = 1, "", set()
            while start:
                data = s.tool("read_manual", topic="long", start_line=start, limit=7)["structuredContent"]
                collected += data["text"]
                digests.add(data["text_sha256"])
                start = data["next_start_line"]
            self.assertEqual(digests, {hashlib.sha256(collected.encode()).hexdigest()})
            other = s.tool("read_manual", topic="test")["structuredContent"]
            self.assertNotIn(other["text_sha256"], digests)

    def test_hidden_characters_are_removed_and_counted(self):
        with Session() as s:
            data = s.tool("read_manual", topic="hidden")["structuredContent"]
            self.assertEqual(data["text"], "visible text end\nno break \ufffd\n")
            self.assertEqual(data["hidden_characters_removed"], 4)
            self.assertEqual(data["unknown_characters_replaced"], 1)
            found = s.tool("find_in_manual", topic="hidden", query="no break")["structuredContent"]
            self.assertEqual([m["line"] for m in found["matches"]], [2])
            plain = s.tool("read_manual", topic="test")["structuredContent"]
            self.assertEqual((plain["hidden_characters_removed"], plain["unknown_characters_replaced"]), (0, 0))

    def test_long_lines_remain_readable(self):
        with Session() as s:
            start, collected = 1, ""
            while start:
                result = s.tool("read_manual", topic="long", start_line=start)["structuredContent"]
                collected += result["text"]
                start = result["next_start_line"]
            self.assertEqual(collected.replace("\n", ""), "x" * 50000)

    def test_environment_is_not_inherited(self):
        # The response includes a source path, which can start with /private/tmp on macOS.
        env = dict(os.environ, MANOPT="--bad-option", MANPATH="/missing", NROFF="false",
                   SECRET="manwise-env-must-not-reach-viewer", PAGER="false")
        with Session(env=env) as s:
            result = s.tool("read_manual", topic="environment")
            self.assertFalse(result["isError"])
            self.assertIn("PAGER=/bin/cat", result["structuredContent"]["text"])
            self.assertNotIn(env["SECRET"], json.dumps(result))

    def test_real_manual_and_section(self):
        with Session(binary="manwise") as s:
            result = s.tool("read_manual", topic="man", section="1")
            self.assertFalse(result["isError"], result)
            data = result["structuredContent"]
            self.assertIn("NAME", data["text"])
            self.assertIn("man1", data["source"])
            self.assertIn("os", data)
            self.assertNotIn("\b", data["text"])
            found = s.tool("find_in_manual", topic="man", section="1", query="MANPATH")["structuredContent"]
            self.assertGreater(len(found["matches"]), 0)
            missing = s.tool("read_manual", topic="manwise_missing_829382")
            self.assertEqual(missing["structuredContent"]["code"], "not_found")


class ProcessTests(unittest.TestCase):
    def test_temporary_storage_failure_is_explicit_and_releases_files(self):
        def restrict_files():
            resource.setrlimit(resource.RLIMIT_FSIZE, (4096, 4096))
            resource.setrlimit(resource.RLIMIT_NOFILE, (32, 32))
            signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
        with Session(preexec_fn=restrict_files) as s:
            for _ in range(20):
                result = s.tool("read_manual", topic="flood")
                self.assertTrue(result["isError"])
                self.assertEqual(result["structuredContent"]["code"], "storage_error")
            self.assertFalse(s.tool("read_manual", topic="test")["isError"])

    def test_eviction_releases_temporary_files(self):
        def restrict_descriptors():
            # Enough for a full cache, one lookup and the server's own descriptors, with none to spare.
            resource.setrlimit(resource.RLIMIT_NOFILE, (35, 35))
        with Session(preexec_fn=restrict_descriptors) as s:
            for n in range(32):
                result = s.tool("read_manual", topic=f"page{n}")
                self.assertFalse(result["isError"], result)

    def test_inherited_descriptors_are_closed(self):
        with tempfile.TemporaryFile() as private:
            with Session(pass_fds=(private.fileno(),)) as s:
                self.assertFalse(s.tool("read_manual", topic="descriptors")["isError"])

    def test_stalled_client_is_dropped_with_a_bounded_queue(self):
        s = Session()
        try:
            raw = b''.join(json.dumps({"jsonrpc": "2.0", "id": i, "method": "tools/list"}).encode() + b'\n' for i in range(4000))
            try:
                s.send_bytes(raw)
            except BrokenPipeError:
                pass
            self.assertEqual(s.process.wait(timeout=8), 2)
        finally:
            s.exits = (2,)
            error = s.close()
        self.assertIn("output queue", error)

    def test_request_bursts_wait_for_the_client(self):
        """More replies than the queue could hold arrive intact when the client reads them."""
        with Session() as s:
            self.assertFalse(s.tool("read_manual", topic="flood")["isError"])
            count = 400
            requests = b''.join(json.dumps({"jsonrpc": "2.0", "id": 1000 + i, "method": "tools/call", "params": {
                "name": "read_manual", "arguments": {"topic": "flood", "limit": 200}}}).encode() + b'\n' for i in range(count))
            writer = threading.Thread(target=s.send_bytes, args=(requests,))
            writer.start()
            total = 0
            for i in range(count):
                reply = s.read(timeout=20)
                self.assertEqual(reply["id"], 1000 + i)
                self.assertTrue(reply["result"]["structuredContent"]["cache_hit"])
                total += len(reply["result"]["content"][0]["text"])
            writer.join()
            self.assertGreater(total, 6291456)  # More than the server ever queues.
            self.assertIn("result", s.call("ping"))

    def test_timeout_and_output_limits(self):
        with tempfile.TemporaryDirectory() as d, Session(args=["--timeout-ms", "1500", "--manpath", d, *UNCONFINED]) as s:
            s.request("tools/call", {"name": "read_manual", "arguments": {"topic": "hang"}})
            pids = wait_pids(d)
            self.assertEqual(s.read()["result"]["structuredContent"]["code"], "timeout")
            assert_stopped(self, pids)
            for topic in ["errflood"]:
                self.assertEqual(s.tool("read_manual", topic=topic)["structuredContent"]["code"], "output_limit")
            self.assertFalse(s.tool("read_manual", topic="test")["isError"])

    def test_lookups_run_together_and_queue_in_order(self):
        with tempfile.TemporaryDirectory() as d, Session(args=["--manpath", d, *UNCONFINED]) as s:
            s.tool("read_manual", topic="test")
            hung = [s.start("read_manual", topic=f"hang{n}") for n in range(4)]
            pids = [wait_pids(d, f"pids-{n}") for n in range(4)]
            # Cached pages answer while every viewer slot is busy; a new page waits its turn.
            self.assertTrue(s.tool("read_manual", topic="test")["structuredContent"]["cache_hit"])
            waiting = s.start("read_manual", topic="other")
            self.assertTrue(s.silent())
            s.send({"jsonrpc": "2.0", "method": "notifications/cancelled", "params": {"requestId": hung[0]}})
            reply = s.read()
            self.assertEqual(reply["id"], waiting)
            self.assertFalse(reply["result"]["isError"])
            assert_stopped(self, pids[0])
            for identity in hung[1:]:
                s.send({"jsonrpc": "2.0", "method": "notifications/cancelled", "params": {"requestId": identity}})
            self.assertIn("result", s.call("ping"))
            for pair in pids[1:]:
                assert_stopped(self, pair)
            self.assertFalse(s.tool("read_manual", topic="another")["isError"])

    def test_too_many_calls_are_refused_not_queued_forever(self):
        with tempfile.TemporaryDirectory() as d, Session(args=["--manpath", d]) as s:
            calls = [s.start("read_manual", topic=f"hang{n}") for n in range(16)]
            self.assertEqual(s.tool("read_manual", topic="test")["structuredContent"]["code"], "busy")
            s.send({"jsonrpc": "2.0", "id": calls[0], "method": "ping"})
            self.assertEqual(s.read()["error"]["code"], -32600)  # The ID is still in use.
            for identity in calls:
                s.send({"jsonrpc": "2.0", "method": "notifications/cancelled", "params": {"requestId": identity}})
            self.assertFalse(s.tool("read_manual", topic="test")["isError"])
            # A viewer that was forking when its lookup was cancelled must not survive.
            assert_none_running(self, d, s)

    def test_an_idle_client_is_not_mistaken_for_a_stalled_one(self):
        with Session() as s:
            self.assertFalse(s.tool("read_manual", topic="test")["structuredContent"]["cache_hit"])
            time.sleep(2.2)  # Longer than the test server waits for a client that stopped reading.
            self.assertTrue(s.tool("read_manual", topic="test")["structuredContent"]["cache_hit"])
            self.assertEqual(s.tool("read_manual", topic="missing")["structuredContent"]["code"], "not_found")
            time.sleep(2.2)
            self.assertIn("tools", s.call("tools/list")["result"])
            self.assertIsNone(s.process.poll())

    def test_calls_for_the_same_page_share_one_lookup(self):
        with tempfile.TemporaryDirectory() as d, Session(args=["--manpath", d, *UNCONFINED]) as s:
            first, second, third = (s.message("tools/call", {"name": "read_manual", "arguments": {"topic": "cached"}}) for _ in range(3))
            s.send_bytes(b''.join(json.dumps(m).encode() + b'\n' for m in (first, second, third)))
            replies = [s.read() for _ in range(3)]
            self.assertEqual([r["id"] for r in replies], [first["id"], second["id"], third["id"]])
            self.assertEqual({r["result"]["structuredContent"]["text"] for r in replies}, {"render 1\n"})
            self.assertEqual(Path(d, "count").read_text().strip(), "1")

    def test_a_timeout_reaches_every_waiting_call(self):
        with tempfile.TemporaryDirectory() as d, Session(args=["--timeout-ms", "600", "--manpath", d]) as s:
            first = s.start("read_manual", topic="hang")
            second = s.start("find_in_manual", topic="hang", query="x")
            replies = {r["id"]: r["result"]["structuredContent"]["code"] for r in (s.read(), s.read())}
            self.assertEqual(replies, {first: "timeout", second: "timeout"})

    def test_disconnect_stops_descendants(self):
        with tempfile.TemporaryDirectory() as d:
            s = Session(args=["--manpath", d, *UNCONFINED])
            try:
                s.request("tools/call", {"name": "read_manual", "arguments": {"topic": "hang"}})
                pids = wait_pids(d)
            finally:
                s.close()
            assert_stopped(self, pids)

    def test_termination_stops_descendants(self):
        with tempfile.TemporaryDirectory() as d:
            s = Session(args=["--manpath", d, *UNCONFINED])
            try:
                s.request("tools/call", {"name": "read_manual", "arguments": {"topic": "hang"}})
                pids = wait_pids(d)
                s.process.terminate()
            finally:
                s.close()
            assert_stopped(self, pids)


class CliTests(unittest.TestCase):
    def test_help_version_and_connection(self):
        for flag in ["--help", "--version"]:
            p = subprocess.run([str(BUILD / "manwise"), flag], capture_output=True, text=True, check=True)
            self.assertIn("manwise", p.stdout.lower())
        p = subprocess.run([str(BUILD / "manwise"), "client-config"], capture_output=True, text=True, check=True)
        entry = json.loads(p.stdout)["mcpServers"]["manwise"]
        self.assertEqual(entry["command"], str(BUILD / "manwise"))
        self.assertEqual(entry["args"], ["serve"])

    def test_reject_invalid_startup_options(self):
        for args in [["--manpath", "."], ["--manpath", "/missing-198992"], ["--timeout-ms", "0"], ["--timeout-ms", "10001"], ["--shell", "sh"]]:
            p = subprocess.run([str(BUILD / "manwise"), *args], capture_output=True, timeout=3)
            self.assertEqual(p.returncode, 2, args)


if __name__ == "__main__":
    unittest.main(verbosity=2)
