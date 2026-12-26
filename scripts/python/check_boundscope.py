"""Register self-contained Manwise harnesses and run the sibling Boundscope."""
import argparse
import json
from pathlib import Path
import shutil
import subprocess
import time

ROOT = Path(__file__).resolve().parents[2]
JOINED = 15  # Boundscope takes 16 sources for a target: the harness and these.


def joined(directory, compiler, library):
    """Write the library as at most JOINED files and return their paths.

    Each file holds whole source files, marked with #line so that a finding
    names the real file. Two sources that give the same name to different
    static things cannot share a file; the compiler decides which can.
    """
    def text(group):
        return "".join(f'#line 1 "{path}"\n{(ROOT / path).read_text().rstrip()}\n' for path in group)

    def compiles(group):
        probe = directory / "probe.c"
        probe.write_text(text(group))
        done = subprocess.run([compiler, "-std=c11", "-fsyntax-only", f"-I{ROOT / 'src/include'}", f"-I{ROOT / 'vendor/cjson'}",
                               str(probe)], capture_output=True, text=True)
        probe.unlink()
        return done.returncode == 0

    groups = []
    for path in library:
        if len(groups) < JOINED:
            groups.append([path])
            continue
        for group in sorted(groups, key=lambda g: (len(g), g[0])):
            if compiles(group + [path]):
                group.append(path)
                break
        else:
            raise SystemExit(f"{path} shares static names with every group of sources; rename them so that it can join one")
    written = []
    for number, group in enumerate(groups, 1):
        target = directory / f"library-{number:02}.c"
        target.write_text(text(group))
        written.append(str(target.relative_to(ROOT)))
    return written


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--boundscope", type=Path, default=ROOT.parent / "boundscope/target/debug/boundscope")
    parser.add_argument("--compiler", default=shutil.which("clang"))
    options = parser.parse_args()
    if not options.compiler or not options.boundscope.is_file():
        parser.error("Build ../boundscope with cargo build --locked, and install Clang first.")
    directory = ROOT / "build" / ("boundscope-" + time.strftime("%Y%m%d-%H%M%S"))
    directory.mkdir(parents=True, exist_ok=False)
    headers = [str(p.relative_to(ROOT)) for p in sorted((ROOT / "src/include").glob("*.h"))] + ["vendor/cjson/cJSON.h"]
    program = [str(p.relative_to(ROOT)) for p in sorted((ROOT / "src/c").glob("*.c"))] + ["vendor/cjson/cJSON.c"]
    library = joined(directory, options.compiler, [path for path in program if path != "src/c/main.c"])
    limits = {"build_timeout_ms": 60000, "test_timeout_ms": 10000, "output_bytes": 262144}
    common = {"root": str(ROOT), "language": "c", "headers": headers,
              "include_dirs": ["src/include", "vendor/cjson"], "limits": limits}
    request = lambda ident, method, params: json.dumps({"jsonrpc": "2.0", "id": ident, "method": method, "params": params}) + "\n"
    metadata = {"io.modelcontextprotocol/protocolVersion": "2026-07-28",
                "io.modelcontextprotocol/clientInfo": {"name": "boundscope", "version": "1"},
                "io.modelcontextprotocol/clientCapabilities": {}}
    discovery = request(1, "server/discover", {"_meta": metadata}) + request(2, "tools/list", {"_meta": metadata})
    invalid_tool = request(3, "tools/call", {"_meta": metadata, "name": "read_manual", "arguments": {"topic": "../ls"}})
    # Each harness names its cases on its first line: /* cases: one two */
    harnesses = []
    for harness in sorted((ROOT / "tests/c").glob("check_*.c")):
        first = harness.read_text().splitlines()[0]
        if not first.startswith("/* cases:") or not first.endswith("*/"):
            parser.error(f"{harness.name} must start with a /* cases: ... */ line")
        harnesses.append(dict(common, id="manwise-" + harness.stem.removeprefix("check_"),
                              sources=[str(harness.relative_to(ROOT)), *library],
                              cases=[{"id": name, "args": [name], "stdin": ""} for name in first[9:-2].split()]))
    config = {"schema": "boundscope.targets.v1", "compiler": str(Path(options.compiler).resolve()), "targets": [
        *harnesses,
        dict(common, id="manwise-protocol", sources=["src/c/main.c", *library], cases=[
            {"id": "discovery", "args": [], "stdin": discovery},
            {"id": "rejected-inputs", "args": [], "stdin": discovery + invalid_tool + '{"a":1,"a":2}\n'},
            {"id": "fragment-at-eof", "args": [], "stdin": '{"jsonrpc":"2.0","id":1'},
        ]),
    ]}
    path = directory / "targets.json"
    path.write_text(json.dumps(config, indent=2) + "\n")
    results = []
    for target in config["targets"]:
        run = subprocess.run([str(options.boundscope), "--config", str(path), "--store", str(directory / "reports"), "check", target["id"]],
                             capture_output=True, text=True, timeout=120)
        print(run.stderr, end="")
        (directory / (target["id"] + ".json")).write_text(run.stdout)
        if run.returncode:
            print(run.stdout)
            raise SystemExit(run.returncode)
        result = json.loads(run.stdout)
        if result["outcome"] != "no_errors_observed" or result["execution"] != "complete":
            raise SystemExit("Boundscope did not establish a complete clean check")
        results.append(result)
        print(target["id"], result["id"], result["outcome"])
    (directory / "summary.json").write_text(json.dumps(results, indent=2) + "\n")
    print("Evidence:", directory)


if __name__ == "__main__":
    main()
