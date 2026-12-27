# Connect an AI app

If you’re already inside manwise, [type @ to choose an AI agent](ask.md).

To give a separate app access to your manuals, run

```sh
manwise client-config
```

Copy the `manwise` entry under `mcpServers` into the app’s MCP settings.
If the app asks for a connection type, choose **stdio**. Reconnect the app.

Ask your AI agent “How do I stop curl after ten seconds? Check my manual.”
If the curl manual is installed, expect `--max-time 10` and the lines that explain it.

[Remote manuals](sources.md) · [All guides](README.md)
