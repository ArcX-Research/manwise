"""Check the manual reference scorer independently of host manual versions."""
from collections import Counter
from contextlib import redirect_stderr, redirect_stdout
from io import StringIO
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

from harness import BUILD, Session

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts/python"))
import evaluate_check as evaluation
from evaluate_check import manual, missing


class EvaluationTests(unittest.TestCase):
    def score(self, line, reference):
        counts = Counter()
        with Session() as session, redirect_stdout(StringIO()):
            evaluation.evaluate(session, line, reference, counts)
        return counts

    def test_pipeline_and_parent_option_use_separate_manuals(self):
        counts = self.score("branchit -C repo pr -q create --draft --yes | fetchit -s -s", [
            manual("branchit", "branchit:-C branchit-pr:-q --draft !--yes", topic="branchit-pr-create"),
            manual("fetchit", "-s -s"),
        ])
        self.assertEqual((counts["expected"], counts["observed"], counts["matched_absences"]), (6, 6, 1))
        self.assertEqual(counts["different_lines"], 0)

    def test_repeated_flags_cannot_exchange_absence_claims(self):
        # Put the expected absence on the other command or its parent page.
        # A tally by name alone would incorrectly treat both as matches.
        for line, reference in [
            ("listit -s | fetchit -s", [manual("listit", "-s"), manual("fetchit", "!-s")]),
            ("branchit pr --typo", [manual("branchit", "branchit:!--typo", topic="branchit-pr")]),
        ]:
            with self.subTest(line=line):
                counts = self.score(line, reference)
                self.assertEqual(counts["missed_not_found"], 1)
                self.assertEqual(counts["false_not_found"], 1)

    def test_same_name_position_matters_within_one_row(self):
        data = {"commands": [{"program": "demo", "topic": "demo", "status": "checked", "options": [
            {"topic": "demo", "option": "-x", "status": "documented"},
            {"topic": "demo", "option": "-x", "status": "not_found"},
        ]}], "not_analysed": []}
        counts = Counter()
        with patch.object(evaluation, "check", return_value=data), redirect_stdout(StringIO()):
            evaluation.evaluate(None, "demo -x -x", [manual("demo", "!-x -x")], counts)
        self.assertEqual((counts["false_not_found"], counts["missed_not_found"]), (1, 1))

    def test_absent_command_and_omitted_option_are_visible(self):
        counts = self.score("missing | fetchit $FLAGS", [missing("missing"), manual("fetchit", "!$FLAGS -v")])
        self.assertEqual((counts["no_manual"], counts["omitted_options"], counts["abstentions"]), (1, 1, 1))
        self.assertEqual((counts["missed_not_found"], counts["false_not_found"]), (1, 0))

    def test_only_false_absences_fail_the_reference_check(self):
        for line, label, expected in (("fetchit --typo", "--typo", 1), ("fetchit $FLAGS", "!$FLAGS", 0)):
            errors = StringIO()
            with self.subTest(line=line), patch.object(evaluation, "CASES", [(line, [manual("fetchit", label)])]), \
                    redirect_stdout(StringIO()), redirect_stderr(errors):
                self.assertEqual(evaluation.main(["--binary", str(BUILD / "test-server")]), expected)
                self.assertEqual("unexpected not_found" in errors.getvalue(), bool(expected))
