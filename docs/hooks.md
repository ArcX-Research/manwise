# Get a hint when a command fails

If your AI app supports hooks, have it ask manwise for a spelling hint
when a command fails. Use the full path from `command -v manwise`.

| App | Event and tool | Command |
| --- | --- | --- |
| [Claude Code](https://code.claude.com/docs/en/hooks#posttoolusefailure) | `PostToolUseFailure` for `Bash` | `manwise hook --client claude-code` |
| [Gemini CLI](https://geminicli.com/docs/hooks/reference/) | `AfterTool` for `run_shell_command` | `manwise hook --client gemini` |
| [Codex](https://developers.openai.com/codex/hooks/) | `PostToolUse` for `Bash` | `manwise hook --client codex` |

The app must report a failure. For Codex, that means `success: false` or a
nonzero exit code in `tool_response`. Gemini needs `tool_response.error`.

## Try a sample failure

```sh
printf '%s\n' '{"hook_event_name":"PostToolUseFailure","tool_name":"Bash","tool_input":{"command":"curl --max-tiem 10"}}' | manwise hook --client claude-code
```

With the curl manual installed, expect a hint about `--max-time`.
The hook never retries the command.

[Check a command](check.md) · [All guides](README.md)
