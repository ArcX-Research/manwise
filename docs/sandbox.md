# Check manual access

If manwise shows **Reduced sandbox**, run

```sh
manwise doctor
```

The report shows what your system lets manwise restrict when it reads manuals.
To open manwise only with its strictest settings, run

```sh
manwise browse --sandbox require
```

If your system lacks the required protections, manwise stops and explains why.
These settings only affect manual lookups. Your AI agent has its own permissions.

For a slow manual lookup, try `manwise browse --timeout-ms 10000`.
That allows ten seconds per lookup. AI agent replies have no time limit.

[Security details](../SECURITY.md) · [All guides](README.md)
