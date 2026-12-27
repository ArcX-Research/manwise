# Keep a record of lookups

Use a private folder. The log can include searches and file paths.

```sh
logdir=$(mktemp -d)
```

```sh
manwise call read_manual '{"topic":"man","limit":3}' --audit-log "$logdir/calls.jsonl"
```

```sh
manwise audit-verify "$logdir/calls.jsonl"
```

Look for `intact`. Save the record count and `last_sha256` separately
so you can tell if someone replaces or shortens the log.

For an [AI app](connect.md), add `--audit-log` and the full log path to
`manwise client-config`. The log covers manual lookups only.

[All guides](README.md)
