"""A manual file is verified before it is formatted, and results say which file it was."""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from harness import BUILD, Session

PAGE = '.TH WISE 1\n.SH NAME\nwise \\- a page for source checks\n'
OWNER = "system" if os.geteuid() == 0 else "user"


def read(root, *options, topic="wise"):
    with Session(binary="manwise", args=["--manpath", str(root), *options]) as s:
        return s.tool("read_manual", topic=topic)


class SourceTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.root = Path(self.directory.name).resolve()
        (self.root / "man1").mkdir()
        self.addCleanup(self.directory.cleanup)

    def test_result_identifies_the_formatted_file(self):
        page = self.root / "man1/wise.1"
        page.write_text(PAGE)
        data = read(self.root)["structuredContent"]
        self.assertIn("a page for source checks", data["text"])
        self.assertEqual(data["source"], str(page))
        self.assertEqual(data["source_sha256"], hashlib.sha256(page.read_bytes()).hexdigest())
        self.assertEqual(data["source_trust"], OWNER)

    def test_shell_syntax_in_a_file_name_is_never_run(self):
        (self.root / "man1" / "wise.1$(touch marker)").write_text(PAGE)
        before = set(os.listdir("."))
        result = read(self.root)
        self.assertTrue(result["isError"], result)
        # A viewer that does not list such a name reports that nothing was found.
        expected = ("unsafe_source",) if sys.platform == "darwin" else ("unsafe_source", "not_found")
        self.assertIn(result["structuredContent"]["code"], expected)
        self.assertEqual(list(self.root.rglob("marker")), [])
        self.assertEqual(set(os.listdir(".")), before)

    def test_link_to_a_file_outside_manual_directories_is_refused(self):
        private = self.root / "notes.txt"
        private.write_text("PRIVATE-NOTES\n")
        (self.root / "man1/wise.1").symlink_to(private)
        result = read(self.root)
        self.assertEqual(result["structuredContent"]["code"], "unsafe_source")
        self.assertNotIn("PRIVATE-NOTES", json.dumps(result))

    def test_link_to_another_manual_directory_is_followed(self):
        store = self.root / "store/share/man/man1"
        store.mkdir(parents=True)
        (store / "wise.1").write_text(PAGE)
        (self.root / "man1/wise.1").symlink_to(store / "wise.1")
        data = read(self.root)["structuredContent"]
        # Some viewers name the link, others the file it points to.
        self.assertIn(data["source"], (str(self.root / "man1/wise.1"), str(store / "wise.1")))
        self.assertEqual(data["source_sha256"], hashlib.sha256(PAGE.encode()).hexdigest())
        self.assertEqual(data["source_trust"], OWNER)

    def test_own_link_may_leave_manual_directories_for_a_manual_of_that_section(self):
        # Homebrew installs its own page this way: man1/brew.1 -> ../../../Homebrew/manpages/brew.1
        (self.root / "pages").mkdir()
        (self.root / "pages/wise.1").write_text(PAGE)
        (self.root / "pages/wise.5").write_text(PAGE)
        (self.root / "man1/wise.1").symlink_to("../pages/wise.1")
        data = read(self.root)["structuredContent"]
        if data.get("code") == "unsafe_source":
            # A viewer that names the file a link leads to (man-db) hides the link, and a
            # manual outside every manual directory cannot be told from any other file.
            self.assertNotEqual(sys.platform, "darwin")
        else:
            self.assertIn("a page for source checks", data["text"])
            self.assertEqual(data["source"], str(self.root / "man1/wise.1"))
        (self.root / "man1/wise.1").unlink()
        (self.root / "man1/wise.1").symlink_to("../pages/wise.5")  # Named as a manual of another section.
        self.assertEqual(read(self.root)["structuredContent"]["code"], "unsafe_source")

    def test_link_anyone_could_have_made_must_stay_in_manual_directories(self):
        store = self.root / "store/man1"
        store.mkdir(parents=True)
        (store / "wise.1").write_text(PAGE)
        (self.root / "pages").mkdir()
        (self.root / "pages/wise.1").write_text("PRIVATE-NOTES\n")
        (self.root / "man1/wise.1").symlink_to(store / "wise.1")
        os.chmod(self.root / "man1", 0o777)
        self.addCleanup(os.chmod, self.root / "man1", 0o755)
        # The file is this user's, but anyone could have replaced the link to it. A viewer
        # that names the file a link leads to (man-db) hides the link and its directory.
        data = read(self.root)["structuredContent"]
        self.assertEqual(data["source_trust"], "shared" if data["source"] == str(self.root / "man1/wise.1") else OWNER)
        (self.root / "man1/wise.1").unlink()
        (self.root / "man1/wise.1").symlink_to("../pages/wise.1")
        result = read(self.root)
        self.assertEqual(result["structuredContent"]["code"], "unsafe_source")
        self.assertNotIn("PRIVATE-NOTES", json.dumps(result))

    def test_link_that_leads_nowhere_is_refused(self):
        (self.root / "man1/wise.1").symlink_to("loop.1")
        (self.root / "man1/loop.1").symlink_to("wise.1")
        result = read(self.root)
        # A viewer that cannot open the file reports that nothing was found.
        self.assertIn(result["structuredContent"]["code"], ("unsafe_source", "not_found"))

    def test_hidden_characters_in_a_file_name_do_not_reach_the_reader(self):
        # Tag characters spelling a word, and a right-to-left override, after the section.
        for name in ("wise.1\U000e0049\U000e0067\U000e006e", "wise.1\u202etxt"):
            with self.subTest(name=name.encode("unicode_escape").decode()):
                page = self.root / "man1" / name
                page.write_text(PAGE)
                result = read(self.root)
                page.unlink()
                # A viewer that does not list such a name reports that nothing was found.
                self.assertIn(result["structuredContent"].get("code"), ("unsafe_source", "not_found"))
                self.assertNotRegex(json.dumps(result, ensure_ascii=False), "[\U000e0000-\U000e0fff\u202a-\u202e]")

    @unittest.skipUnless(sys.platform == "darwin", "man-db opens every candidate itself and waits on the pipe")
    def test_unusable_file_in_another_section_does_not_hide_the_manual(self):
        (self.root / "man1/wise.1").write_text(PAGE)
        (self.root / "man3").mkdir()
        os.mkfifo(self.root / "man3/wise.3")
        data = read(self.root)["structuredContent"]
        self.assertIn("a page for source checks", data["text"])
        self.assertEqual((data["section"], data["other_sections"]), ("1", []))

    def test_trust_follows_who_can_replace_the_file(self):
        (self.root / "man1/wise.1").write_text(PAGE)
        os.chmod(self.root / "man1", 0o777)  # Anyone could replace the page.
        self.assertEqual(read(self.root)["structuredContent"]["source_trust"], "shared")
        self.assertEqual(read(self.root, "--source-trust", "user")["structuredContent"]["code"], "untrusted_source")
        os.chmod(self.root / "man1", 0o755)
        self.assertEqual(read(self.root, "--source-trust", "user")["structuredContent"]["source_trust"], OWNER)
        strict = read(self.root, "--source-trust", "system")["structuredContent"]
        self.assertEqual(strict.get("code", strict.get("source_trust")), "system" if OWNER == "system" else "untrusted_source")
        bad = subprocess.run([str(BUILD / "manwise"), "--source-trust", "everyone"], capture_output=True, text=True, stdin=subprocess.DEVNULL)
        self.assertNotEqual(bad.returncode, 0)
        self.assertIn("--source-trust", bad.stderr)


if __name__ == "__main__":
    unittest.main(verbosity=2)
