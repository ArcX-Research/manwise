# Test a change

For a documentation change, try the examples and check the links.
For a code change, use Python 3.9 or newer and run these checks from the repository root.

```sh
make test
```

```sh
make sanitize
```

```sh
make boundscope
```

[Set up Boundscope](../AGENTS.md#checks) before the last check. Report any failures
and say which checks you ran locally and on GitHub.

## Before a release

```sh
make analyze
```

```sh
make check-hardening
```

```sh
make fuzz FUZZ_SECONDS=30
```

```sh
make package
```

Look for a `.mcpb` bundle and its matching `.server.json` file in `dist/`.
Follow the [Linux and MCP client checks](../AGENTS.md#checks) as well.

[Contribute](../CONTRIBUTING.md) · [All guides](README.md)
