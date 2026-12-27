# manwise

Find a command or ask your AI agent to write one. manwise uses the manuals
on your computer to check how commands and options work.

```mermaid
sequenceDiagram
    actor You
    participant Agent as AI agent
    participant Manwise
    You->>Agent: How do I limit a curl transfer to ten seconds?
    Agent->>Manwise: Look up --max-time in curl(1)
    Manwise-->>Agent: Definition, line numbers and source
    Agent->>Manwise: Check curl --max-time 10
    Manwise-->>Agent: This manual documents the option
    Agent-->>You: Suggest --max-time 10 and cite the manual
    Note over You,Agent: Review the command before running it.
```

## Install

**macOS** with Homebrew

```sh
brew install asheux/tap/manwise
manwise
```

**Linux** or **Windows** with [Ubuntu in WSL](docs/README.md#install-on-linux-or-windows)

```sh
curl -fsSL https://download.manwise.dilate.co.ke/install.sh | sh
~/.local/bin/manwise
```

Try `/copy files` to find `cp`. Type `@` to choose an [AI agent](docs/README.md#ask-an-ai-agent). Press **Ctrl-Q** to quit.

[Website](https://manwise.dilate.co.ke) · [Guide](docs/README.md) · [Build from source](docs/README.md#build-and-open) · [Contribute](CONTRIBUTING.md)
