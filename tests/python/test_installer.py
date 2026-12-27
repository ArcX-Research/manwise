"""Stage the host executable behind a local curl stand-in, even in offline CI."""
import hashlib
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

from harness import BUILD

ROOT = Path(__file__).resolve().parents[2]
TEMPLATE = (ROOT / "install.sh").read_text()
PAGE = (ROOT / "man/manwise.1").read_bytes()
BASE = "https://github.com/ArcX-Research/manwise/releases/download"


class InstallerTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix="manwise installer ", dir=BUILD)
        self.addCleanup(tmp.cleanup)
        self.home = Path(tmp.name)
        self.prefix = self.home / ".local"
        self.files = self.home / "assets"
        self.files.mkdir()
        self.binary = (BUILD / "manwise").read_bytes()
        self.version = subprocess.check_output([BUILD / "manwise", "--version"], text=True, timeout=5).split()[1]
        self.script = TEMPLATE.replace("@VERSION@", self.version)
        for name, body in {
            "uname": 'case "$1" in -s) echo "$SYSTEM";; -m) echo "$ARCH";; esac',
            "curl": """
                while [ "$1" != -o ]; do shift; done
                [ "$#" = 3 ]
                printf '%s\\n' "$3" >> "$HOME/requests"
                cp "$HOME/assets/${3##*/}" "$2"
            """,
        }.items():
            tool = self.home / name
            tool.write_text("#!/bin/sh\nset -eu\n" + body + "\n")
            tool.chmod(0o755)

    def stage(self, arch="x86_64", binary=None):
        name = "manwise-linux-" + arch
        assets = {name: self.binary if binary is None else binary, "manwise.1": PAGE}
        for asset, data in assets.items():
            (self.files / asset).write_bytes(data)
        self.manifest = self.files / "SHA256SUMS"
        self.manifest.write_text("".join(f"{hashlib.sha256(data).hexdigest()}  {asset}\n"
                                         for asset, data in assets.items()))

    def install(self, script=None, **env):
        environment = dict(os.environ, HOME=str(self.home), PATH=f"{self.home}:{os.environ['PATH']}",
                           SYSTEM="Linux", ARCH="x86_64")
        environment.pop("MANWISE_PREFIX", None)
        environment.update(env)
        result = subprocess.run(["/bin/sh"], cwd=self.home, env=environment, capture_output=True,
                                input=script or self.script, text=True, timeout=10)
        self.assertEqual(list(self.home.rglob(".manwise.*")), [])
        return result

    def test_both_release_names_and_prefixes(self):
        for arch in ("x86_64", "aarch64"):
            with self.subTest(arch=arch):
                self.stage(arch)
                prefix = self.prefix if arch == "x86_64" else self.home / "user's bin"
                env = {} if arch == "x86_64" else {"MANWISE_PREFIX": str(prefix)}
                result = self.install(ARCH=arch, **env)
                self.assertEqual(result.returncode, 0, result.stderr)
                binary = prefix / "bin/manwise"
                self.assertEqual(binary.read_bytes(), self.binary)
                self.assertTrue(os.access(binary, os.X_OK))
                self.assertEqual((prefix / "share/man/man1/manwise.1").read_bytes(), PAGE)
                requests = self.home / "requests"
                self.assertCountEqual(requests.read_text().splitlines(),
                                      [f"{BASE}/v{self.version}/{asset}" for asset in
                                       ("SHA256SUMS", f"manwise-linux-{arch}", "manwise.1")])
                requests.unlink()

    def test_bad_downloads_leave_an_existing_install_untouched(self):
        binary = self.prefix / "bin/manwise"
        page = self.prefix / "share/man/man1/manwise.1"
        for destination in (binary, page):
            destination.parent.mkdir(parents=True)
            destination.write_text("old")
        for fault in ("missing file", "missing checksum", "duplicate", "binary", "manual", "wrong version"):
            with self.subTest(fault=fault):
                self.stage()
                if fault == "missing file":
                    (self.files / "manwise.1").unlink()
                elif fault == "missing checksum":
                    self.manifest.write_text(self.manifest.read_text().splitlines()[0] + "\n")
                elif fault == "duplicate":
                    self.manifest.write_text(self.manifest.read_text() * 2)
                elif fault == "binary":
                    (self.files / "manwise-linux-x86_64").write_text("#!/bin/sh\ntouch ran\n")
                elif fault == "manual":
                    (self.files / "manwise.1").write_text("corrupt")
                else:
                    self.stage(binary=b"#!/bin/sh\necho 'manwise 999.0.0'\n")
                self.assertNotEqual(self.install().returncode, 0)
                self.assertFalse((self.home / "ran").exists())
                self.assertEqual(binary.read_text(), "old")
                self.assertEqual(page.read_text(), "old")

    def test_unsupported_or_incomplete_scripts_never_download(self):
        self.assertIn("brew install", self.install(SYSTEM="Darwin").stderr)
        self.assertNotEqual(self.install(ARCH="i686").returncode, 0)
        self.assertNotEqual(self.install(MANWISE_PREFIX="relative").returncode, 0)
        self.assertNotEqual(self.install(script=TEMPLATE).returncode, 0)
        self.assertNotEqual(self.install(script=self.script.split('    verify "$binary"')[0]).returncode, 0)
        self.assertFalse((self.home / "requests").exists())
        self.assertFalse(self.prefix.exists())
