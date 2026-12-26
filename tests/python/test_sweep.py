"""Check discovery, legacy reads and the distinction between errors and changed text."""
from contextlib import redirect_stdout
import hashlib
from io import StringIO
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import Mock, patch

from harness import Session

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts/python"))
import sweep


class SweepTests(unittest.TestCase):
    def test_scan_uses_topic_section_and_directory_grammar(self):
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            for name in ("man1/[.1", "man0p/stdio.h.0p", "mann/demo.ntcl", "mantcl/help.tcl",
                         "man3/Module::Name.3ssl.lz", "man3/Module::Name.3ssl.gz", "manners/no.n",
                         "man1/no.1+", "man1/-no.1", "man1/no.1\n", "manp/no.perl", "man1/no.2"):
                page = root / name
                page.parent.mkdir(exist_ok=True)
                page.touch()
            (root / "man1/dir.1").mkdir()
            (root / "man1/absent.1").symlink_to("absent")
            pages, skipped = sweep.installed([d, d + "/missing"])
            self.assertEqual(set(pages), {("[", "1"), ("stdio.h", "0p"), ("demo", "ntcl"),
                                          ("help", "tcl"), ("Module::Name", "3ssl")})
            self.assertEqual({Path(name).name for name in skipped}, {"no.1+", "-no.1", "no.1\n", "no.perl"})
            (root / "man3/Module::Name.3ssl.gz").unlink()
            self.assertEqual(sweep.installed([d])[0].keys(), pages.keys())

    def test_read_real_protocol_and_legacy_pagination(self):
        with Session() as session:
            result, _ = sweep.read(session, "fetchit", "1")
            self.assertEqual(sweep.outcome(result, "1"), "ok")
            self.assertEqual(result["text_sha256"], hashlib.sha256(result["text"].encode()).hexdigest())
        legacy = Mock()
        legacy.start.return_value = 1
        legacy.read.side_effect = [{"id": 1, "result": {"structuredContent": {
            "status": "ok", "text": text, "next_start_line": line}}} for text, line in [("first\n", 2), ("second", None)]]
        result, _ = sweep.read(legacy, "sample", "3ssl")
        self.assertEqual(sweep.outcome(result, "3ssl"), "ok")
        self.assertEqual(result["text_sha256"], hashlib.sha256(b"first\nsecond").hexdigest())
        self.assertEqual(legacy.start.call_args.kwargs["start_line"], 2)

    def report(self, args, cases):
        pages = {(name, section): name for name, section in cases}
        stream = StringIO()
        with patch.object(sys, "argv", ["sweep", "--jobs", "1", *args]), patch.object(sweep, "Session"), \
                patch.object(sweep, "manual_path"), patch.object(sweep, "installed", return_value=(pages, [])), \
                patch.object(sweep, "read", side_effect=[(v, 1) for pair in cases.values() for v in pair]), redirect_stdout(stream):
            status = sweep.main()
        return status, json.loads(stream.getvalue())

    def test_report_base_variants_and_reject_wrong_subsection(self):
        result = {"status": "ok", "section": "3ssl", "text_sha256": "a" * 64}
        code, report = self.report([], {("alias", "3"): [result]})
        self.assertEqual((code, report["section_mismatches"]), (0, 1))
        code, report = self.report([], {("demo", "3p"): [result]})
        self.assertEqual((code, report["section_mismatches"]), (1, 1))
        self.assertEqual(report["outcomes"], {"section_mismatch": 1})

    def test_changed_text_is_distinct_from_gained_coverage(self):
        now = {"status": "ok", "section": "1", "text_sha256": "a" * 64}
        old = {"status": "ok", "text_sha256": "b" * 64}
        missing = {"status": "error", "code": "not_found"}
        code, report = self.report(["--compare", "old"], {
            ("new", "1"): [now, missing], ("changed", "1"): [now, old], ("same", "1"): [now, now]})
        self.assertEqual((code, report["different"], report["changed_text"]), (1, 2, 1))
        self.assertEqual(report["difference_groups"], {"not_found to ok": 1, "ok to ok": 1})
