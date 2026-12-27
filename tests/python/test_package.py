"""Check the native bundle, registry hash and executable extracted from the archive."""
import hashlib
import json
from pathlib import Path
import stat
import subprocess
import sys
import tempfile
import unittest
import zipfile

from harness import BUILD, Session

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "scripts/python/package.py"


class PackageTests(unittest.TestCase):
    def build(self, out, binary, *options):
        return subprocess.run([sys.executable, SCRIPT, "--binary", binary, "--output", out, *options],
                              capture_output=True, text=True, timeout=30)

    def test_bundle_matches_the_server_and_registry(self):
        with tempfile.TemporaryDirectory(prefix="manwise package ") as tmp:
            out = Path(tmp)

            def archive_bytes():
                built = self.build(out, BUILD / "manwise")
                self.assertEqual(built.returncode, 0, built.stderr)
                [archive] = out.glob("*.mcpb")
                return archive.read_bytes()

            original = hashlib.sha256((BUILD / "manwise").read_bytes()).digest()
            first = archive_bytes()
            self.assertEqual(first, archive_bytes())
            self.assertEqual(hashlib.sha256((BUILD / "manwise").read_bytes()).digest(), original)
            [bundle] = out.glob("*.mcpb")
            registry = json.loads((out / "server.json").read_bytes())
            [package] = registry["packages"]
            self.assertEqual(package["fileSha256"], hashlib.sha256(first).hexdigest())
            self.assertEqual(package["registryType"], "mcpb")
            self.assertEqual(package["transport"], {"type": "stdio"})
            self.assertEqual(package["identifier"],
                             f"https://github.com/ArcX-Research/manwise/releases/download/v{registry['version']}/{bundle.name}")
            with zipfile.ZipFile(bundle) as archive:
                self.assertEqual(sorted(archive.namelist()), ["LICENSE", "manifest.json", "server/manwise", "vendor/cjson/LICENSE"])
                manifest = json.loads(archive.read("manifest.json"))
                self.assertEqual(manifest["display_name"], "manwise")
                self.assertEqual(manifest["compatibility"]["platforms"], [sys.platform])
                self.assertEqual(manifest["version"], registry["version"])
                server = manifest["server"]
                self.assertEqual(server["type"], "binary")
                entry = server["entry_point"]
                self.assertFalse(bytes(ROOT) in archive.read(entry), "bundle contains the absolute build directory")
                self.assertEqual(server["mcp_config"]["command"], "${__dirname}/" + entry)
                mode = archive.getinfo(entry).external_attr >> 16
                self.assertEqual(mode, stat.S_IFREG | 0o755)
                executable = Path(archive.extract(entry, out))
                executable.chmod(stat.S_IMODE(mode))
            with Session(binary=executable, args=server["mcp_config"]["args"]) as client:
                tools = client.call("tools/list")["result"]["tools"]
                self.assertEqual(manifest["tools"], [{"name": t["name"], "description": t["description"]} for t in tools])
                self.assertIn("check_command", {t["name"] for t in tools})
                data = client.tool("read_manual", topic="man", section="1", limit=5)["structuredContent"]
                self.assertEqual(data["status"], "ok", data)

    def test_release_metadata_matches_the_tag_repository_and_native_asset(self):
        with tempfile.TemporaryDirectory() as tmp:
            binary = BUILD / "manwise"
            version = subprocess.check_output([binary, "--version"], timeout=5, text=True).split()[1]
            result = self.build(tmp, binary, "--repository", "Example-Team/mirror",
                                "--release-tag", f"release-{version}+one")
            self.assertEqual(result.returncode, 0, result.stderr)
            [bundle] = Path(tmp).glob("*.mcpb")
            metadata = bundle.with_suffix(".server.json")
            self.assertCountEqual(Path(tmp).iterdir(), [bundle, metadata])
            registry = json.loads(metadata.read_bytes())
            self.assertEqual(registry["version"], version)
            target = registry["name"].split("/")[-1]
            self.assertEqual(registry["title"], f"manwise ({target.removeprefix('manwise-')})")
            self.assertEqual(registry["name"], f"io.github.example-team/{target}")
            self.assertEqual(bundle.stem, target.replace("manwise-", f"manwise-{version}-", 1))
            [package] = registry["packages"]
            home = "https://github.com/Example-Team/mirror"
            self.assertEqual(registry["repository"]["url"], home)
            self.assertEqual(package["identifier"], f"{home}/releases/download/release-{version}%2Bone/{bundle.name}")
            self.assertEqual(package["fileSha256"], hashlib.sha256(bundle.read_bytes()).hexdigest())

    def test_mismatched_release_version_leaves_no_assets(self):
        with tempfile.TemporaryDirectory() as tmp:
            result = self.build(tmp, BUILD / "manwise", "--release-tag", "v9999.0.0")
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("does not match", result.stderr)
            self.assertEqual(list(Path(tmp).iterdir()), [])

    def test_a_non_binary_input_leaves_no_release_files(self):
        with tempfile.TemporaryDirectory() as tmp:
            result = self.build(tmp, ROOT / "LICENSE")
            self.assertNotEqual(result.returncode, 0)
            self.assertEqual(list(Path(tmp).iterdir()), [])
