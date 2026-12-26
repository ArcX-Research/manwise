"""Command text is inert. Every option answer is evidence about a manual."""
import json
from pathlib import Path
import tempfile
import unittest

from harness import Session, UNCONFINED, wait_pids, assert_stopped


def check(session, command):
    result = session.tool("check_command", command=command)
    assert not result["isError"], result
    return result["structuredContent"]


def options(row):
    return [(item["option"], item["status"]) for item in row["options"]]


class CheckTests(unittest.TestCase):
    def test_schema_and_limits(self):
        with Session() as s:
            tools = {t["name"]: t for t in s.call("tools/list")["result"]["tools"]}
            tool = tools["check_command"]
            self.assertEqual(tool["inputSchema"]["required"], ["command"])
            self.assertEqual(tool["inputSchema"]["properties"]["command"]["maxLength"], 4096)
            for args in ({}, {"command": ""}, {"command": True}, {"command": "ñ" * 2049},
                         {"command": "listit -a", "shell": "anything"}):
                self.assertEqual(s.tool("check_command", **args)["structuredContent"]["code"], "invalid_arguments")
            self.assertEqual(check(s, " " * 4096)["commands"], [])

    def test_options_in_both_protocols(self):
        for modern in (False, True):
            with self.subTest(modern=modern), Session(modern=modern) as s:
                result = check(s, 'A=b /dir/fetchit -sv -o --skip --output="$dest" --max-t=2 -q -L --colorr file -s -- --ignored')
                row, = result["commands"]
                self.assertIn("os", result)
                self.assertEqual((row["program"], row["status"], row["topic"], row["section"]), ("fetchit", "checked", "fetchit", "1"))
                self.assertTrue(row["source"].endswith("fetchit.1"))
                self.assertEqual(len(row["source_sha256"]), 64)
                self.assertIn("last name", row["notes"][0])
                self.assertEqual(options(row), [
                    ("-s", "documented"), ("-v", "documented"), ("-o", "documented"), ("--output", "documented"),
                    ("--max-t", "abbreviation"), ("-q", "listed"), ("-L", "mentioned"), ("--colorr", "not_found"), ("-s", "documented")])
                self.assertEqual(row["options_after_operand"], ["-s"])
                output, short, _, example, absent = row["options"][3:8]
                self.assertEqual((output["word"], output["term"], output["line"], output["argument"], output["value_not_checked"]),
                                 ('--output="$dest"', "-o file, --output=file", 24, "required", True))
                self.assertEqual(short["candidate"], "--max-time")
                self.assertTrue(example["examples_only"])
                self.assertIn("--color", absent["closest"])
                self.assertEqual(result["summary"], dict(documented=5, listed=1, abbreviation=1, mentioned=1, not_found=1, not_checked=0))

    def test_syntax_and_unknowns(self):
        with Session() as s:
            bad = check(s, "listit '")
            self.assertTrue(bad["not_analysed"])
            self.assertEqual(bad["commands"], [])
            rows = check(s, 'cd /tmp; "$PROG" --flag | *.tool -o; echo -x; FOO=1; -M path; ./foo/ -V')["commands"]
            self.assertEqual([r["status"] for r in rows], ["not_analysed"] * 3 + ["checked"] + ["not_analysed"] * 2)
            self.assertIn("builtin", rows[0]["reason"])
            self.assertIn("builtin", rows[3]["notes"][0])
            row, = check(s, 'fetchit $FLAGS --col"$end" -sYZ --proxy- -zzzz')["commands"]
            self.assertEqual([o["status"] for o in row["options"]], ["not_checked"] * 5)
            self.assertEqual(options(check(s, "test --missing")["commands"][0]), [("--missing", "not_checked")])

    def test_nesting_and_redirection_are_inert(self):
        with tempfile.TemporaryDirectory() as d, Session() as s:
            marker = Path(d, "MUST_NOT_EXIST")
            line = f'fetchit -o "$(listit -la > {marker})" | /bin/echo hello >> {marker}'
            rows = check(s, line)["commands"]
            self.assertEqual([r["program"] for r in rows], ["fetchit", "listit", "echo"])
            self.assertEqual(options(rows[1]), [("-l", "documented"), ("-a", "documented")])
            self.assertFalse(marker.exists())

    def test_wrappers_and_inner_commands(self):
        with Session() as s:
            rows = check(s, 'sudo -u demo env A="$x" timeout 10 listit -la')["commands"]
            self.assertEqual([r["program"] for r in rows], ["sudo", "env", "timeout", "listit"])
            self.assertEqual(rows[0]["section"], "8")
            self.assertEqual(options(rows[0]), [("-u", "documented")])
            self.assertEqual(options(rows[-1]), [("-l", "documented"), ("-a", "documented")])
            rows = check(s, "chroot /foo exec -- fetchit -v")["commands"]
            self.assertEqual([r["program"] for r in rows], ["chroot", "exec", "fetchit"])
            for flags in ("-S 'git commit'", "-iSgit", "--split-string=git"):
                result = check(s, f"env {flags} --amend")
                self.assertEqual(result["summary"]["not_found"], 0)
                self.assertIn("splits", result["not_analysed"][0]["reason"])
            result = check(s, "sudo --ambiguous other fetchit -v")
            self.assertEqual(len(result["commands"]), 1)
            self.assertIn("wrapper", result["not_analysed"][0]["reason"])
            for line in ("ssh host listit -a", "docker exec c listit -a", "find . -exec listit -a +", "sh -c 'listit -a'"):
                result = check(s, line)
                self.assertEqual(len(result["commands"]), 1)
                self.assertIn("inner", result["not_analysed"][0]["reason"])
                self.assertNotIn("-a", [o["word"] for o in result["commands"][0]["options"]])

    def test_subcommands_must_be_confirmed(self):
        with Session() as s:
            row, = check(s, "branchit -C repo pr -q create --draft --yes")["commands"]
            self.assertEqual([p["topic"] for p in row["parent_manuals"]], ["branchit", "branchit-pr"])
            self.assertEqual(row["topic"], "branchit-pr-create")
            self.assertEqual(options(row), [("-C", "documented"), ("-q", "documented"), ("--draft", "documented"), ("--yes", "not_found")])
            self.assertEqual([o["topic"] for o in row["options"]], ["branchit", "branchit-pr"] + ["branchit-pr-create"] * 2)
            self.assertEqual(row["options_after_operand"], [])
            for suffix in ("pr --parent", "pr create --parent", "pr show --delegated"):
                row, = check(s, f"branchit {suffix}")["commands"]
                self.assertEqual(row["options"][0]["status"], "not_checked", row)
            for word in ("add", "log", "'pr'", "path/pr"):
                row, = check(s, f"branchit {word} --parent")["commands"]
                self.assertEqual(options(row), [("--parent", "documented")])
                self.assertEqual(row["options"][0]["topic"], "branchit")
                self.assertEqual(row["options_after_operand"], ["--parent"])
            for word in ('"pr"', '$sub', '"$sub"'):
                row, = check(s, f"branchit {word} --child --parent")["commands"]
                self.assertEqual(options(row)[-2:], [("--child", "not_checked"), ("--parent", "documented")])
                self.assertIn("different manual", row["options"][-2]["reason"])
            row, = check(s, "missing page --fallback")["commands"]
            self.assertEqual(row["topic"], "missing-page")
            self.assertEqual(options(row), [("--fallback", "documented")])

    def test_wrong_section_and_missing_manual(self):
        with Session() as s:
            rows = check(s, "libraryonly --option; missing -v")["commands"]
            self.assertEqual([r["status"] for r in rows], ["no_manual"] * 2)
            self.assertEqual(rows[0]["available_sections"], ["3"])
            self.assertEqual(options(rows[0]), [("--option", "not_checked")])
            self.assertEqual(options(rows[1]), [("-v", "not_checked")])
            self.assertEqual(s.tool("check_command", command="broken -x")["structuredContent"]["code"], "backend_error")

    def test_bounded_work_and_reply(self):
        with Session() as s:
            result = check(s, "fetchit" + " -v" * 65)
            self.assertTrue(result["truncated"])
            self.assertEqual(result["summary"]["documented"], 64)
            self.assertEqual(result["not_analysed"][-1]["reason"], "limit")
            result = check(s, "fetchit" + (" -" + "v" * 16) * 64)
            self.assertLessEqual(len(json.dumps(result, separators=(",", ":")).encode()), 65536)
            self.assertEqual(result["summary"]["documented"], 1024)
            self.assertTrue(result["truncated"])
            self.assertIn("options", result["omitted"])
            result = check(s, "env " * 20 + "fetchit -v")
            self.assertTrue(result["truncated"])
            self.assertEqual(len(result["commands"]), 16)
            self.assertEqual(result["not_analysed"][-1]["reason"], "limit")

    def test_cancel_mid_pipeline(self):
        with tempfile.TemporaryDirectory() as d, Session(args=[*UNCONFINED, "--manpath", d, "--timeout-ms", "10000"]) as s:
            identity = s.start("check_command", command="fetchit -v | hangcheck -x | listit -a")
            pids = wait_pids(d, "pids-check")
            s.send({"jsonrpc": "2.0", "method": "notifications/cancelled", "params": {"requestId": identity}})
            self.assertIn("result", s.call("ping"))
            assert_stopped(self, pids)
            self.assertEqual(check(s, "fetchit -v")["summary"]["documented"], 1)

    def test_real_viewer(self):
        with Session(binary="manwise") as s:
            rows = check(s, "man -k printf | man -w printf")["commands"]
            for row, name in zip(rows, ("-k", "-w")):
                self.assertEqual(row["topic"], "man")
                self.assertEqual(options(row), [(name, "documented")])
            self.assertEqual(len(rows), 2)
