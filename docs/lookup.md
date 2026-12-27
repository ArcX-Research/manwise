# Look up a command from your shell

Find curl and check its time limit option.

```sh
manwise call search_manuals '{"query":"curl","limit":3}'
```

```sh
manwise call lookup_options '{"topic":"curl","names":["--max-time"]}'
```

Look for `curl(1)` and the definition of `--max-time`. The value is in seconds.

## Read the manual

```sh
manwise call outline_manual '{"topic":"curl","limit":4}'
```

```sh
manwise call find_in_manual '{"topic":"curl","query":"--connect-timeout","limit":1}'
```

```sh
manwise call read_manual '{"topic":"curl","start_line":1,"limit":8}'
```

These show the headings, a matching passage and the first eight lines.
Replace `1` in `start_line` with the line number you want to read.

[Check a command](check.md) · [All guides](README.md)
