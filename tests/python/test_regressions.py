"""Exercise the complete resolver, loader and formatter chain at the required sandbox level."""
import gzip
import hashlib
import json
from pathlib import Path
import subprocess
import tempfile
import unittest

from harness import BUILD, Session


class ConfinedSourceTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.base = Path(tmp.name).resolve()
        self.root = self.base / "man"
        self.section = self.root / "man1"
        self.section.mkdir(parents=True)
        self.args = ["--manpath", str(self.root), "--sandbox", "require"]
        report = subprocess.run([str(BUILD / "manwise"), "doctor", *self.args], check=True,
                                timeout=15, capture_output=True, text=True)
        sandbox = json.loads(report.stdout)["sandbox"]
        if not sandbox["require_met"]:
            self.skipTest(sandbox["require_unmet"])

    def test_compressed_page_and_compressed_include(self):
        # Each gzip child has to close inherited descriptors after the loader
        # enters its sandbox. In particular, /proc/self/fd changes across fork.
        page = self.section / "sample.1.gz"
        part = self.section / "detail.1.gz"
        page.write_bytes(gzip.compress(b".TH SAMPLE 1\n.SH NAME\nsample - test\n.so man1/detail.1\n"))
        part.write_bytes(gzip.compress(b".SH DESCRIPTION\nCompressedFragment\n"))
        with Session(binary="manwise", args=self.args) as client:
            data = client.tool("read_manual", topic="sample")["structuredContent"]
            self.assertEqual(data["status"], "ok", data)
            self.assertIn("CompressedFragment", data["text"])
            self.assertEqual(data["source_sha256"], hashlib.sha256(page.read_bytes()).hexdigest())
            self.assertEqual(data["source_includes"], [
                {"source": str(part), "sha256": hashlib.sha256(part.read_bytes()).hexdigest()}
            ])

    def test_formatter_cannot_read_a_second_page_directly(self):
        # This page is in the loader's allowed tree. Only the formatter sees
        # these conditional requests and it has no need for any manual roots.
        part = self.section / "fragment.1"
        part.write_text(".TH FRAGMENT 1\n.SH NAME\nExtraFragment\n")
        page = self.section / "sample.1"
        with Session(binary="manwise", args=self.args) as client:
            for request in (".do so", ".if 1 .so", ".mso", ".nx"):
                with self.subTest(request=request):
                    page.write_text(f".TH SAMPLE 1\n.SH NAME\nsample - test\n{request} {part}\n")
                    data = client.tool("read_manual", topic="sample", refresh=True)["structuredContent"]
                    self.assertNotIn("ExtraFragment", json.dumps(data))
                    if data["status"] == "ok":
                        self.assertIn("sample", data["text"])
                    else:
                        self.assertIn(data["code"], ("unsafe_source", "backend_error"))
