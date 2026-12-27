# Check a command for typos

1. Press **Ctrl-P** and choose **Check a command**.
2. Try `curl --max-tiem 10`. If your curl manual lists `--max-time`, manwise suggests it.
3. Press **Enter** on the suggestion to read the matching lines.

For an AI agent’s reply, press **Ctrl-T** to check the command and **Esc** to return.

## From your shell

```sh
manwise call check_command '{"command":"curl --max-time 10 https://example.org"}'
```

Look for `documented`. This means the option appears in your manual.
Review the values and effects yourself. Checking a command never runs it.

[Search manuals](search.md) · [All guides](README.md)
