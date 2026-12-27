"""Generate a stable tap formula only from a complete release manifest."""
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from harness import BUILD

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "scripts/python/homebrew.py"
ARM = "a" * 64 + "  manwise-macos-arm64"
INTEL = "b" * 64 + "  manwise-macos-x86_64"
MANUAL = "c" * 64 + "  manwise.1"


class HomebrewTests(unittest.TestCase):
    def generate(self, tag, entries):
        with tempfile.TemporaryDirectory() as tmp:
            checksums = Path(tmp) / "SHA256SUMS"
            checksums.write_text("\n".join(entries) + "\n")
            return subprocess.run([sys.executable, SCRIPT, "--tag", tag, "--checksums", checksums],
                                  capture_output=True, text=True, timeout=10)

    def test_formula_pins_each_macos_asset_to_its_own_release_digest(self):
        version = subprocess.check_output([BUILD / "manwise", "--version"], text=True, timeout=5).split()[1]
        tag = f"v{version}"
        result = self.generate(tag, [INTEL, "d" * 64 + "  manwise-linux-aarch64", MANUAL, ARM])
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn(f'version "{version}"', result.stdout)
        self.assertNotIn("manwise-linux", result.stdout)
        for selector, entry in (("on_arm", ARM), ("on_intel", INTEL), ('resource "manual"', MANUAL)):
            digest, name = entry.split()
            url = f"https://github.com/ArcX-Research/manwise/releases/download/{tag}/{name}"
            self.assertIn(f'{selector} do\n    url "{url}", using: :nounzip\n    sha256 "{digest}"', result.stdout)

    def test_rejects_incomplete_or_ambiguous_checksums_without_emitting_ruby(self):
        for entries in ([INTEL, MANUAL], [ARM, MANUAL], [ARM, INTEL], [ARM, INTEL, MANUAL, ARM],
                        [ARM[1:], INTEL, MANUAL], [ARM, INTEL, MANUAL.replace("c", "g")]):
            with self.subTest(entries=entries):
                result = self.generate("v0.2.0", entries)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("Cannot generate", result.stderr)
                self.assertEqual(result.stdout, "")

    def test_only_stable_tags_can_update_the_tap(self):
        for tag in ("v0.2.0-rc1", "v0.2.0/extra", 'v0.2.0"'):
            with self.subTest(tag=tag):
                result = self.generate(tag, [ARM, INTEL, MANUAL])
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("stable release tag", result.stderr)
                self.assertEqual(result.stdout, "")
