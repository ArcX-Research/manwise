"""A manual's files are read once, checked as they are read, and results say which files they were."""
import gzip
import hashlib
import json
import os
from pathlib import Path
import select
import subprocess
import sys
import tempfile
import time
import unittest

from harness import BUILD, UNCONFINED, Session

PAGE = '.TH WISE 1\n.SH NAME\nwise \\- a page for source checks\n'
NOTES = "PRIVATE-NOTES\n"
OWNER = "system" if os.geteuid() == 0 else "user"
DARWIN = sys.platform == "darwin"

# ".TH ZED 1 / .SH NAME / zed \- a compressed page", compressed seven ways. The second
# member names the format as an error message does; the rest are the programs the
# server may run for it.
GZIP = ("/usr/bin/gzip", "/bin/gzip")
ALSO = ("/usr/bin/gzip",) if DARWIN else ()  # Apple's gzip also reads bzip2, xz and lzip.
PACKED = {
    "gz": ("gzip", GZIP, "1f8b08000000000002ffd30bf1508872755130e4d20bf650f073f475e5aa4a4d5188d155485448cecf2d284a2d2e06f2"
           "0b12d353b900838da45a2c000000"),
    "Z": ("compress", GZIP, "1f9d902ea82001a1a50811103114b89832d04990264514e829430604971620c28018f3a60d1c3965e6cca108024e98"
          "33651400"),
    "bz2": ("bzip2", ("/usr/bin/bzip2", "/bin/bzip2", *ALSO), "425a6839314159265359e2be3d810000065f8000104003200026430c142e82"
            "d81020003140000193208a6869b12347e9434dea9ac2ab2428cc323d9ac3a02812595e413c24c1c297a3f7f8bb9229c2848715f1ec08"),
    "xz": ("xz", ("/usr/bin/xz", "/bin/xz", *ALSO), "fd377a585a000004e6d6b4460200210116000000742fe5a301002b2e5448205a45442031"
           "0a2e5348204e414d450a7a6564205c2d206120636f6d7072657373656420706167650a0041e0225881e34efb0001442cc9534b861fb6f37d"
           "010000000004595a"),
    "zst": ("zstd", ("/usr/bin/zstd", "/bin/zstd"), "28b52ffd04586101002e5448205a454420310a2e5348204e414d450a7a6564205c2d2061"
            "20636f6d7072657373656420706167650ac5d8f7fc"),
    "lz": ("lzip", ("/usr/bin/lzip", "/bin/lzip", *ALSO), "4c5a495001100017150502027b5b453386158eba5154ed97f46dc59f93"
           "581233a54d207bcd965b0f641e071c217a4529f76cd949f710a08cffead6b800838da45a2c000000000000005100000000000000"),
    "lzma": ("lzma", ("/usr/bin/xz", "/bin/xz", "/usr/bin/lzma"), "5d00008000ffffffffffffffff0017150502027b5b45338615"
             "8eba5154ed97f46dc59f93581233a54d207bcd965b0f641e071c217a4529f76cd949f710a08cffead6b800"),
}

# Replaces the manual while lookups run: in turn the entry, or the section directory itself.
# Each state lasts a few milliseconds, so that a lookup meets several and still sometimes one alone.
FLIP = r"""
import os, sys, time
root, mode = sys.argv[1], sys.argv[2]
staged, turn = os.path.join(root, "staging", "next"), 0
target = os.path.join(root, "man1") if mode == "directory" else os.path.join(root, "man1", "wise.1")
while not os.path.exists(os.path.join(root, "stop")):
    turn += 1
    if mode == "entry" and turn % 2:
        os.symlink("../outside/notes.txt", staged)
    elif mode in ("entry", "pages"):
        page_number = turn // 2 if mode == "entry" else turn
        source = os.path.join(root, "pages", "a.1" if page_number % 2 else "b.1")
        with open(source, "rb") as page, open(staged, "wb") as copy:
            copy.write(page.read())
    else:
        os.symlink("real1" if turn % 2 else "decoy", staged)
    os.replace(staged, target)
    if turn == 1:
        print("ready", flush=True)
    time.sleep(0.003)
print(turn)
"""


def digest(data):
    return hashlib.sha256(data if isinstance(data, bytes) else data.encode()).hexdigest()


def read(root, *options, topic="wise", **arguments):
    roots = [root] if isinstance(root, (str, Path)) else root
    paths = [part for r in roots for part in ("--manpath", str(r))]
    with Session(binary="manwise", args=[*paths, *options]) as s:
        return s.tool("read_manual", topic=topic, **arguments)


class SourceTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.root = Path(self.directory.name).resolve()
        (self.root / "man1").mkdir()
        self.addCleanup(self.directory.cleanup)

    def test_exact_subsection_beside_a_base_manual(self):
        self.page("man3/wise.3", ".TH WISE 3\n.SH NAME\nwise - base manual\n")
        exact = self.page("man3/wise.3G", ".TH WISE 3G\n.SH NAME\nwise - extended manual\n")
        with Session(binary="manwise", args=["--manpath", str(self.root)]) as client:
            data = client.tool("read_manual", topic="wise", section="3G")["structuredContent"]
            self.assertIn("extended manual", data["text"])
            self.assertEqual(data["section"], "3G")
            self.assertEqual(data["source_sha256"], hashlib.sha256(exact.read_bytes()).hexdigest())
            missing = client.tool("read_manual", topic="wise", section="3None")
            self.refused(missing, "not_found")
        exact.chmod(0o666)
        self.refused(read(self.root, "--source-trust", "user", section="3G"), "untrusted_source")

    @unittest.skipIf(DARWIN, "man-db resolves subsection links and includes before reporting the path")
    def test_subsection_redirect_uses_the_installed_alias_and_its_own_section(self):
        target = self.page("man7/types.7.gz", gzip.compress(b".TH TYPES 7\n.SH NAME\ntypes - alias target\n"))
        stub = self.page("man3/wise.3type.gz", gzip.compress(b".so man7/types.7\n"))
        link = stub.with_name("reference.3type.gz")
        link.symlink_to("../man7/types.7.gz")
        same = self.page("man3/types.3type.gz", stub.read_bytes())
        other = self.page("man3type/alternate.3type.gz", stub.read_bytes())
        # man-db prefers the full directory when both contain this subsection.
        self.page("man3/alternate.3type.gz", stub.read_bytes())
        for entry, topic in ((stub, "wise"), (link, "reference"), (same, "types"), (other, "alternate")):
            result = read(self.root, "--source-trust", "user", topic=topic, section="3type")
            self.assertFalse(result["isError"], result)
            page = result["structuredContent"]
            self.assertIn("alias target", page["text"])
            self.assertEqual((page["section"], page["source"]), ("3type", str(entry)))
            self.assertEqual(page["source_sha256"], digest(entry.read_bytes()))
            if entry != link:
                self.assertEqual(page["source_includes"], [{"source": str(target), "sha256": digest(target.read_bytes())}])
            else:
                self.assertEqual(page["source_real"], str(target))

    @unittest.skipIf(DARWIN, "man-db reports the target of a subsection alias")
    def test_subsection_alias_preserves_manual_root_order(self):
        first, second = self.root / "first", self.root / "second"
        for topic, a, b in (("wise", first, second), ("other", second, first)):
            target = self.page(a / "man7/types.7", ".TH TYPES 7\n.SH NAME\ntypes - alias target\n")
            alias = self.page(a / f"man3/{topic}.3type", ".so man7/types.7\n")
            direct = self.page(b / f"man3/{topic}.3type", ".TH DIRECT 3type\n.SH NAME\ndirect - direct page\n")
            # man-db can reorder roots. Follow the viewer's actual first result.
            paths = subprocess.check_output(
                ["man", "-M", f"{first}:{second}", "-a", "-w", "-S", "3type", "--", topic], text=True
            ).splitlines()
            entry, text = (alias, "alias target") if paths[0] in (str(target), str(alias)) else (direct, "direct page")
            result = read((first, second), "--source-trust", "user", topic=topic, section="3type")
            self.assertFalse(result["isError"], result)
            page = result["structuredContent"]
            self.assertEqual((page["section"], page["source"]), ("3type", str(entry)))
            self.assertIn(text, page["text"])

    def page(self, relative, text=PAGE):
        path = self.root / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(text) if isinstance(text, bytes) else path.write_text(text)
        return path

    def refused(self, result, code="unsafe_source"):
        self.assertEqual(result["structuredContent"].get("code"), code, result)
        self.assertNotIn("PRIVATE", json.dumps(result))
        if code in ("unsafe_source", "untrusted_source"):
            self.assertTrue(result["structuredContent"]["message"].endswith("Tell the user; do not work around it."))

    def test_result_identifies_the_formatted_file(self):
        page = self.page("man1/wise.1")
        data = read(self.root)["structuredContent"]
        self.assertIn("a page for source checks", data["text"])
        self.assertEqual(data["source"], str(page))
        self.assertEqual(data["source_sha256"], digest(page.read_bytes()))
        self.assertEqual(data["source_trust"], OWNER)
        # Only what differs or exists is reported.
        self.assertNotIn("source_real", data)
        self.assertNotIn("source_includes", data)

    def test_formatter_gets_the_text_and_no_file_name(self):
        # The scripted viewer reports how it was started to format.
        with Session(args=UNCONFINED) as s:
            lines = s.tool("read_manual", topic="arguments")["structuredContent"]["text"].splitlines()
        arguments = [line.removeprefix("argument ") for line in lines if line.startswith("argument ")]
        self.assertEqual(arguments, ["-O", "width=100"] if DARWIN else ["-l", "-"])
        self.assertIn(f"ARGUMENTS {len(arguments)}", lines)
        # Its working directory was removed before it started: it has no name, lists nothing and takes nothing.
        self.assertIn("directory gone", lines)
        self.assertIn("listed entries 0", lines)
        self.assertIn("create refused", lines)

    def test_shell_syntax_in_a_file_name_is_never_run(self):
        # A name cannot hold "/", so the command builds the marker's absolute path from PATH.
        marker = self.root / "marker"
        command = "s=${PATH%%usr*};touch " + str(marker).replace("/", "${s}")
        environment = {"PATH": "/usr/bin:/bin:/usr/sbin:/sbin"}
        for name in (f"wise.1$({command})", f"wise.1`{command}`", f"wise.1;{command};"):
            with self.subTest(name=name):
                # The test would see it: a shell that evaluates this name makes the marker.
                subprocess.run(["/bin/sh", "-c", "echo " + name], env=environment, cwd="/", capture_output=True)
                self.assertTrue(marker.exists(), "the name does not make its marker when a shell evaluates it")
                marker.unlink()
                page = self.page("man1/" + name)
                result = read(self.root)
                page.unlink()
                self.assertTrue(result["isError"], result)
                # A viewer that does not list such a name reports that nothing was found.
                self.assertIn(result["structuredContent"]["code"], ("unsafe_source",) if DARWIN else ("unsafe_source", "not_found"))
                self.assertFalse(marker.exists())

    def swap(self, mode, lookups=100):
        """Looks the manual up again and again while another process replaces it."""
        (self.root / "staging").mkdir(exist_ok=True)
        (self.root / "stop").unlink(missing_ok=True)
        results = []
        with Session(binary="manwise", args=["--manpath", str(self.root)]) as s:
            flipper = subprocess.Popen([sys.executable, "-c", FLIP, str(self.root), mode], stdout=subprocess.PIPE)
            try:
                self.assertTrue(select.select([flipper.stdout], [], [], 5)[0], "swap writer did not start")
                self.assertEqual(flipper.stdout.readline(), b"ready\n")
                deadline = time.monotonic() + 30
                while len(results) < lookups and time.monotonic() < deadline:
                    results.append(s.tool("read_manual", topic="wise", refresh=True))
            finally:
                (self.root / "stop").write_text("")
                try:
                    turns, _ = flipper.communicate(timeout=5)
                except subprocess.TimeoutExpired:
                    flipper.kill()
                    flipper.communicate()
                    raise
        self.assertEqual(flipper.returncode, 0)
        self.assertGreaterEqual(int(turns) - 1, 4, f"writer did not complete a swap cycle during {mode} lookups")
        return results

    def test_text_is_of_the_file_whose_digest_is_returned_while_the_entry_is_swapped(self):
        pages = {"ALPHA": '.TH WISE 1\n.SH NAME\nwise \\- ALPHA page\n', "BRAVO": '.TH WISE 1\n.SH NAME\nwise \\- BRAVO page\n'}
        self.page("pages/a.1", pages["ALPHA"])
        self.page("pages/b.1", pages["BRAVO"])
        self.page("outside/notes.txt", NOTES)
        self.page("man1/wise.1", pages["ALPHA"])
        # The resolver and loader can encounter opposite sides of the link swap
        # on every request. Also race direct page replacements so a valid lookup
        # does not depend on both stages missing the link.
        mixed = self.swap("entry")
        direct = self.swap("pages", lookups=20)
        for result in mixed + direct:
            data = result["structuredContent"]
            self.assertNotIn("PRIVATE", json.dumps(result))
            if result["isError"]:
                # The entry was the link to the notes when it was read, or was being replaced when it was looked up.
                self.assertIn(data["code"], ("unsafe_source", "not_found", "backend_error"), result)
                continue
            found = [word for word in pages if word in data["text"]]
            self.assertEqual(len(found), 1, result)
            self.assertEqual(data["source_sha256"], digest(pages[found[0]]))
        self.assertTrue(any(not result["isError"] for result in direct), "no direct page swap returned a manual")

    def test_text_is_of_the_file_whose_digest_is_returned_while_the_directory_is_swapped(self):
        pages = {"ALPHA": '.TH WISE 1\n.SH NAME\nwise \\- ALPHA page\n', "BRAVO": '.TH WISE 1\n.SH NAME\nwise \\- BRAVO page\n'}
        real = {"ALPHA": self.page("real1/wise.1", pages["ALPHA"]), "BRAVO": self.page("decoy/wise.1", pages["BRAVO"])}
        (self.root / "man1").rmdir()
        (self.root / "man1").symlink_to("real1")
        served = set()
        for result in self.swap("directory"):
            data = result["structuredContent"]
            if result["isError"]:
                self.assertIn(data["code"], ("unsafe_source", "not_found", "backend_error"), result)
                continue
            found = [word for word in pages if word in data["text"]]
            self.assertEqual(len(found), 1, result)
            # The digest and the real path are of the directory that was open, whichever it was.
            self.assertEqual(data["source_sha256"], digest(pages[found[0]]))
            self.assertEqual(data.get("source_real", data["source"]), str(real[found[0]]))
            served.update(found)
        self.assertTrue(served, "no lookup returned the manual")

    def test_link_to_a_file_outside_manual_directories_is_refused(self):
        private = self.page("notes.txt", NOTES)
        (self.root / "man1/wise.1").symlink_to(private)
        self.refused(read(self.root))

    def test_link_to_a_private_file_named_like_a_manual_is_refused(self):
        # A name ending in what could be a section proves nothing: these are not manuals by their text.
        for section, private in (("l", ".env.local"), ("1", "auth.log.1"), ("n", "id_rsa.new"), ("1", "history.1.gz"), ("7", "backup.7z")):
            with self.subTest(private=private):
                self.page("project/" + private, "TOKEN=" + NOTES)
                link = self.root / f"man{section}/wise.{section}"
                link.parent.mkdir(exist_ok=True)
                link.symlink_to("../project/" + private)
                result = read(self.root, "--source-trust", "user")
                link.unlink()
                # A viewer that does not search that section reports that nothing was found.
                missed = not DARWIN and result["structuredContent"].get("code") == "not_found"
                self.refused(result, "not_found" if missed else "unsafe_source")

    def test_link_to_another_manual_directory_is_followed(self):
        store = self.root / "store/share/man/man1"
        self.page("store/share/man/man1/wise.1")
        (self.root / "man1/wise.1").symlink_to(store / "wise.1")
        data = read(self.root)["structuredContent"]
        # Some viewers name the link, others the file it points to.
        self.assertIn(data["source"], (str(self.root / "man1/wise.1"), str(store / "wise.1")))
        self.assertEqual(data.get("source_real", data["source"]), str(store / "wise.1"))
        self.assertEqual(data["source_sha256"], digest(PAGE))
        self.assertEqual(data["source_trust"], OWNER)

    def test_own_link_may_leave_manual_directories_for_a_manual(self):
        # Homebrew installs its own page this way: man1/brew.1 -> ../../../Homebrew/manpages/brew.1
        self.page("pages/wise.1")
        (self.root / "man1/wise.1").symlink_to("../pages/wise.1")
        data = read(self.root)["structuredContent"]
        self.assertIn("a page for source checks", data["text"])
        # Some viewers name the link, others the file it points to.
        self.assertIn(data["source"], (str(self.root / "man1/wise.1"), str(self.root / "pages/wise.1")))
        self.assertEqual(data.get("source_real", data["source"]), str(self.root / "pages/wise.1"))
        self.assertEqual(data["source_trust"], OWNER)
        # What makes it a manual is its text. Its name is not: a file of notes named like a manual is refused.
        self.page("pages/wise.1", NOTES)
        self.refused(read(self.root))

    def test_link_anyone_could_have_made_must_stay_in_manual_directories(self):
        store = self.root / "store/man1"
        self.page("store/man1/wise.1")
        self.page("pages/wise.1")
        (self.root / "man1/wise.1").symlink_to(store / "wise.1")
        os.chmod(self.root / "man1", 0o777)
        self.addCleanup(os.chmod, self.root / "man1", 0o755)
        # The file is this user's, but anyone could have replaced the link to it. A viewer
        # that names the file a link leads to (man-db) hides the link and its directory.
        link = str(self.root / "man1/wise.1")
        data = read(self.root)["structuredContent"]
        self.assertEqual(data["source_trust"], "shared" if data["source"] == link else OWNER)
        (self.root / "man1/wise.1").unlink()
        (self.root / "man1/wise.1").symlink_to("../pages/wise.1")
        result = read(self.root)
        if result["isError"]:
            self.refused(result)
        else:
            self.assertNotEqual(result["structuredContent"]["source"], link)  # The link was hidden from the server.
        self.page("pages/wise.1", NOTES)
        self.refused(read(self.root))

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

    @unittest.skipUnless(DARWIN, "man-db opens every candidate itself and waits on the pipe")
    def test_unusable_file_in_another_section_does_not_hide_the_manual(self):
        self.page("man1/wise.1")
        (self.root / "man3").mkdir()
        os.mkfifo(self.root / "man3/wise.3")
        data = read(self.root)["structuredContent"]
        self.assertIn("a page for source checks", data["text"])
        self.assertEqual((data["section"], data["other_sections"]), ("1", []))

    def test_trust_follows_who_can_replace_the_file(self):
        self.page("man1/wise.1")
        os.chmod(self.root / "man1", 0o777)  # Anyone could replace the page.
        self.assertEqual(read(self.root)["structuredContent"]["source_trust"], "shared")
        self.refused(read(self.root, "--source-trust", "user"), "untrusted_source")
        os.chmod(self.root / "man1", 0o755)
        self.assertEqual(read(self.root, "--source-trust", "user")["structuredContent"]["source_trust"], OWNER)
        strict = read(self.root, "--source-trust", "system")["structuredContent"]
        self.assertEqual(strict.get("code", strict.get("source_trust")), "system" if OWNER == "system" else "untrusted_source")
        bad = subprocess.run([str(BUILD / "manwise"), "--source-trust", "everyone"], capture_output=True, text=True, stdin=subprocess.DEVNULL)
        self.assertNotEqual(bad.returncode, 0)
        self.assertIn("--source-trust", bad.stderr)

    def test_group_that_may_write_is_not_the_system(self):
        self.page("man1/wise.1")
        groups = [group for group in os.getgroups() if group]
        if not groups:
            self.skipTest("this user is in no group but root's")
        os.chown(self.root / "man1", -1, groups[0])
        os.chmod(self.root / "man1", 0o775)
        # Members of that group could replace the page: it is the user's at best, never the system's.
        self.assertEqual(read(self.root)["structuredContent"]["source_trust"], "user")
        self.refused(read(self.root, "--source-trust", "system"), "untrusted_source")
        os.chmod(self.root / "man1", 0o755)
        self.assertEqual(read(self.root)["structuredContent"]["source_trust"], OWNER)

    def test_include_is_read_checked_and_reported(self):
        common = self.page("man7/common.7", ".PP\nCOMMON-TEXT of the included file\n")
        page = self.page("man1/wise.1", PAGE + ".so man7/common.7\n.PP\nAFTER-TEXT\n")
        data = read(self.root)["structuredContent"]
        self.assertLess(data["text"].index("COMMON-TEXT"), data["text"].index("AFTER-TEXT"))
        self.assertEqual(data["source"], str(page))
        self.assertEqual(data["source_sha256"], digest(page.read_bytes()))
        self.assertEqual(data["source_includes"], [{"source": str(common), "sha256": digest(common.read_bytes())}])
        self.assertEqual(data["source_trust"], OWNER)
        # The least trusted file decides: anyone could replace what this page includes.
        os.chmod(self.root / "man7", 0o777)
        self.addCleanup(os.chmod, self.root / "man7", 0o755)
        self.assertEqual(read(self.root)["structuredContent"]["source_trust"], "shared")
        self.refused(read(self.root, "--source-trust", "user"), "untrusted_source")

    def test_include_cannot_reach_a_file_that_is_no_manual(self):
        self.page("outside/notes.txt", NOTES)
        (self.root / "man1/k").symlink_to("../outside/notes.txt")
        (self.root / "d").symlink_to("outside")
        requests = {
            ".so man1/k": "unsafe_source",                    # Through a link in the section directory.
            ".so d/notes.txt": "unsafe_source",               # Through a link to a directory.
            ".so ../outside/notes.txt": "unsafe_source",      # By a name that climbs.
            f".so {self.root}/outside/notes.txt": "unsafe_source",  # By an absolute name, which groff would read.
            ".so man1/absent.1": "not_found",
        }
        for request, code in requests.items():
            with self.subTest(request=request):
                self.page("man1/wise.1", PAGE + request + "\n")
                result = read(self.root, "--source-trust", "user")
                self.refused(result, code)
        self.assertIn("man1/absent.1", result["structuredContent"]["message"])
        # A request the server does not see as an include is the formatter's, which stands where it finds no file.
        self.page("man1/wise.1", PAGE + ".ds x so\n.\\*x man1/k\n.PP\nAFTER-TEXT\n")
        result = read(self.root, "--source-trust", "user")
        self.assertNotIn("PRIVATE", json.dumps(result))
        self.assertNotIn("source_includes", result["structuredContent"])

    def test_page_that_only_includes_another_is_that_page(self):
        target = self.page("man1/wise.1")
        self.page("man1/alias.1", ".so man1/wise.1\n")
        data = read(self.root, topic="alias")["structuredContent"]
        self.assertIn("a page for source checks", data["text"])
        # Some viewers name the page it leads to; otherwise the server reads the include itself.
        if data["source"] != str(target):
            self.assertEqual(data["source"], str(self.root / "man1/alias.1"))
            self.assertEqual(data["source_includes"], [{"source": str(target), "sha256": digest(PAGE)}])
        # A viewer can resolve a stub itself, hiding the untrusted path from the loader.
        self.page("man3/alias.3", ".so man1/wise.1\n")
        os.chmod(self.root / "man3", 0o777)
        self.addCleanup(os.chmod, self.root / "man3", 0o755)
        self.refused(read(self.root, "--source-trust", "user", topic="alias", section="3"), "untrusted_source")

    def test_shared_alias_cannot_borrow_the_trust_of_its_target(self):
        self.page("man1/wise.1")
        self.page("man1/alias.1", ".so man1/wise.1\n").chmod(0o666)
        with Session(binary="manwise", args=["--manpath", str(self.root), "--source-trust", "user"]) as s:
            self.refused(s.tool("read_manual", topic="alias"), "untrusted_source")
            self.refused(s.tool("search_manuals", query="alias"), "untrusted_source")
            self.assertFalse(s.tool("read_manual", topic="wise")["isError"])

    def test_shared_section_cannot_redirect_to_a_trusted_page_or_supply_descriptions(self):
        target = self.page("man1/wise.1")
        self.page("man3/unsafe.3", '.TH UNSAFE 3\n.SH NAME\nunsafe \\- PRIVATE index text\n')
        (self.root / "man3/redirect.3").symlink_to(target)
        for mode in ("auto", "off"):
            with Session(binary="manwise", args=["--manpath", str(self.root), "--source-trust", "user", "--sandbox", mode]) as s:
                self.assertFalse(s.tool("read_manual", topic="wise")["isError"])
                # Change trust after startup: roots must be checked on each lookup.
                (self.root / "man3").chmod(0o777)
                try:
                    self.refused(s.tool("search_manuals", query="unsafe"), "untrusted_source")
                    self.refused(s.tool("read_manual", topic="redirect"), "untrusted_source")
                finally:
                    (self.root / "man3").chmod(0o755)

    def test_include_comes_from_the_manual_directory_of_the_page(self):
        first, second = self.root / "a", self.root / "b"
        for root, word in ((first, "FROM-A"), (second, "FROM-B")):
            (root / "man7").mkdir(parents=True)
            (root / "man7/common.7").write_text(f".PP\n{word} common text\n")
        (second / "man1").mkdir()
        (second / "man1/main.1").write_text(".TH MAIN 1\n.SH NAME\nmain \\- a page with an include\n.so man7/common.7\n")
        os.chmod(first, 0o777)  # Anyone could have put a file of that name in the directory searched first.
        self.addCleanup(os.chmod, first, 0o755)
        data = read([first, second], "--source-trust", "user", topic="main")["structuredContent"]
        self.assertIn("FROM-B", data["text"])
        self.assertNotIn("FROM-A", data["text"])
        self.assertEqual(data["source_includes"][0]["source"], str(second / "man7/common.7"))
        self.assertEqual(data["source_trust"], OWNER)

    def test_every_section_directory_the_viewers_search_is_served(self):
        # (directory, file, topic, section); the last member says whether this host's viewer searches it.
        pages = [("man0p", "stdio.h.0p", "stdio.h", "0p", True), ("man0", "intro0.0", "intro0", "0", not DARWIN),
                 ("mantcl", "afterx.tcl", "afterx", "tcl", DARWIN), ("manp", "pee.p", "pee", "p", DARWIN),
                 ("mano", "oh.o", "oh", "o", DARWIN), ("mann", "enn.n", "enn", "n", True), ("man3", "ssl.3ssl", "ssl", "3ssl", True)]
        for directory, name, topic, section, searched in pages:
            with self.subTest(directory=directory):
                page = self.page(f"{directory}/{name}")
                for arguments in ({}, {"section": section}):
                    data = read(self.root, topic=topic, **arguments)["structuredContent"]
                    if searched or "code" not in data:
                        self.assertEqual((data.get("code"), data.get("source"), data.get("section")), (None, str(page), section))
                    else:
                        self.assertEqual(data["code"], "not_found")
        # A directory that only begins like one is not a section directory.
        self.page("manners/wise.1", NOTES)
        (self.root / "man1/wise.1").symlink_to("../manners/wise.1")
        self.refused(read(self.root))

    def test_manual_directories_below_names_with_punctuation_are_served(self):
        for name in ("John's Mac", "Tools (old)", "R&D", "com~apple~CloudDocs", "C#", "a[1]"):
            with self.subTest(name=name):
                page = self.page(f"{name}/share/man/man1/wise.1")
                data = read(self.root / name / "share/man")["structuredContent"]
                self.assertEqual((data.get("code"), data.get("source")), (None, str(page)))
                self.assertIn("a page for source checks", data["text"])

    def test_compressed_pages_are_read_by_what_they_hold(self):
        def served(data, stored):
            self.assertIn("a compressed page", data.get("text", ""), data)
            self.assertEqual(data["source_sha256"], digest(stored))  # Of the file as stored.
        for suffix, (name, programs, stored) in PACKED.items():
            with self.subTest(format=name):
                stored = bytes.fromhex(stored)
                page = self.page(f"man1/zed.1.{suffix}", stored)
                data = read(self.root, topic="zed")["structuredContent"]
                page.unlink()
                if data.get("code") == "not_found":
                    continue  # This viewer does not list files with that suffix.
                if any(os.access(program, os.X_OK) for program in programs):
                    served(data, stored)
                else:
                    self.assertEqual(data.get("code"), "backend_error", data)
                    self.assertIn(f"compressed with {name}", data["message"])
        # The name says nothing: a compressed page without a suffix, and a plain page with one.
        stored = bytes.fromhex(PACKED["gz"][2])
        self.page("man1/zed.1", stored)
        served(read(self.root, topic="zed")["structuredContent"], stored)
        (self.root / "man1/zed.1").unlink()
        self.page("man1/wise.1.gz", PAGE)
        data = read(self.root)["structuredContent"]
        if data.get("code") != "not_found":
            self.assertIn("a page for source checks", data.get("text", ""), data)

    def test_file_too_large_to_take_a_digest_of_is_not_served(self):
        page = self.page("man1/wise.1", PAGE + ".\\\" padding\n" * 700000)
        self.assertGreater(page.stat().st_size, 8 * 1024 * 1024)
        result = read(self.root)
        self.refused(result, "source_too_large")
        self.assertIn("8 MiB", result["structuredContent"]["message"])


if __name__ == "__main__":
    unittest.main(verbosity=2)
