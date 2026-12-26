#!/usr/bin/env python3
"""Build one native MCP bundle and its registry metadata, without publishing."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import stat
import subprocess
import sys
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parents[2]
REPO = "https://github.com/ArcX-Research/manwise"
SCHEMA = "https://static.modelcontextprotocol.io/schemas/2025-12-11/server.schema.json"
ENTRY = "server/manwise"


def describe(binary):
    # Read the built server's actual registry without invoking any tools.
    request = {"jsonrpc": "2.0", "id": 1, "method": "tools/list", "params": {"_meta": {
        "io.modelcontextprotocol/protocolVersion": "2026-07-28",
        "io.modelcontextprotocol/clientCapabilities": {},
    }}}
    reply = subprocess.run([binary, "serve", "--sandbox", "off"], input=json.dumps(request) + "\n",
                           stdout=subprocess.PIPE, text=True, timeout=10, check=True)
    result = json.loads(reply.stdout)["result"]
    info = result["_meta"]["io.modelcontextprotocol/serverInfo"]
    if info["name"] != "manwise" or not re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", info["version"]):
        raise ValueError("expected a Manwise build with a numeric major.minor.patch version")
    tools = [{"name": t["name"], "description": t["description"]} for t in result["tools"]]
    return info["version"], tools


def native_binary(binary, staging):
    # Use the executable's architecture, which can differ from Python's.
    if sys.platform == "darwin":
        archs = subprocess.check_output(["/usr/bin/lipo", "-archs", binary], text=True, timeout=10).split()
        if archs and set(archs) <= {"arm64", "x86_64"}:
            # Preserve the Mach-O code signature. Debug symbols live in the separate dSYM.
            return ("universal" if len(archs) > 1 else archs[0]), binary
    if sys.platform == "linux":
        with binary.open("rb") as stream:
            header = stream.read(20)
        if len(header) == 20 and header.startswith(b"\x7fELF\x02\x01"):
            arch = {62: "x86_64", 183: "arm64"}.get(int.from_bytes(header[18:], "little"))
            if arch:
                # The default Linux build includes local paths in DWARF data.
                stripped = staging / "manwise"
                subprocess.run(["strip", "--strip-debug", "-o", stripped, binary], timeout=15, check=True)
                return arch, stripped
    raise ValueError("expected a native macOS or Linux executable for arm64 or x86_64")


def encoded(data):
    return (json.dumps(data, indent=2, sort_keys=True) + "\n").encode()


def put(archive, path, data, mode=0o644):
    # A fixed timestamp and permissions make repeated packaging reproducible.
    item = zipfile.ZipInfo(path)
    item.create_system = 3
    item.external_attr = (stat.S_IFREG | mode) << 16
    archive.writestr(item, data, compress_type=zipfile.ZIP_DEFLATED)


def package(binary, output):
    output.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output) as tmp:
        staging = Path(tmp)
        arch, executable = native_binary(binary, staging)
        version, tools = describe(executable)
        target = f"{sys.platform}-{arch}"
        description = f"Check command options and read installed manuals on {target} with an AI agent."
        bundle = staging / f"manwise-{version}-{target}.mcpb"
        manifest = {
            "manifest_version": "0.3", "name": "manwise", "display_name": "Manwise",
            "version": version, "description": description,
            "author": {"name": "ArcX Research"}, "license": "MIT", "homepage": REPO,
            "compatibility": {"platforms": [sys.platform]},
            "server": {"type": "binary", "entry_point": ENTRY,
                       "mcp_config": {"command": "${__dirname}/" + ENTRY, "args": ["serve"]}},
            "tools": tools,
        }
        with zipfile.ZipFile(bundle, "x") as archive:
            put(archive, "manifest.json", encoded(manifest))
            put(archive, ENTRY, executable.read_bytes(), 0o755)
            for license_file in ("LICENSE", "vendor/cjson/LICENSE"):
                put(archive, license_file, (ROOT / license_file).read_bytes())
        digest = hashlib.sha256(bundle.read_bytes()).hexdigest()
        # Registry packages have no CPU selector. Use a distinct identity per target.
        registry = {
            "$schema": SCHEMA, "name": f"io.github.arcx-research/manwise-{target}",
            "title": f"Manwise ({target})", "version": version, "description": description,
            "repository": {"source": "github", "url": REPO},
            "packages": [{"registryType": "mcpb", "transport": {"type": "stdio"},
                          "identifier": f"{REPO}/releases/download/v{version}/{bundle.name}",
                          "fileSha256": digest}],
        }
        metadata = staging / "server.json"
        metadata.write_bytes(encoded(registry))
        bundle.replace(output / bundle.name)
        metadata.replace(output / metadata.name)
        print(f"{digest}  {output / bundle.name}")
        print(f"Registry metadata for {target} written to {output / metadata.name}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=ROOT / "build/manwise", help="trusted native Manwise build")
    parser.add_argument("--output", type=Path, default=ROOT / "dist", help="output directory for this target")
    args = parser.parse_args()
    try:
        package(args.binary.resolve(), args.output.resolve())
    except (OSError, ValueError, KeyError, subprocess.SubprocessError) as error:
        parser.exit(1, f"Cannot package Manwise: {error}\n")
