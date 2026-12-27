# Test a change

For a documentation change, try the examples and check the links.
For a code change, use Python 3.9 or newer and run these checks from the repository root.

```sh
make test
make sanitize
make boundscope
```

[Set up Boundscope](../AGENTS.md#checks) before the last check. Report any failures
and say which checks you ran locally and on GitHub.

## Before a release

```sh
make analyze
make check-hardening
make fuzz FUZZ_SECONDS=30
make package
```

Look for a `.mcpb` bundle and its matching `.server.json` file in `dist/`.
Follow the [Linux and MCP client checks](../AGENTS.md#checks) as well.

[Contribute](../CONTRIBUTING.md) · [All guides](README.md)
