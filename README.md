# manwise

[![Latest release](https://img.shields.io/github/v/release/ArcX-Research/manwise?label=release&color=00b9ce)](https://github.com/ArcX-Research/manwise/releases/latest)
[![CI](https://img.shields.io/github/actions/workflow/status/ArcX-Research/manwise/release.yml?label=CI)](https://github.com/ArcX-Research/manwise/actions/workflows/release.yml)
[![MIT license](https://img.shields.io/github/license/ArcX-Research/manwise?color=00b9ce)](LICENSE)

Find a command or ask your AI agent to write one. manwise uses the manuals
on your computer to check how commands and options work.

```mermaid
sequenceDiagram
    actor You
    participant Agent as AI agent
    participant Manwise as manwise
    You->>Agent: How do I stop curl after 10 seconds?
    Agent->>Manwise: Look up --max-time in curl(1)
    Manwise-->>Agent: The lines that explain the option
    Agent->>Manwise: Check curl --max-time 10
    Manwise-->>Agent: This manual documents the option
    Agent-->>You: Use --max-time 10
    Note over You,Agent: Review the command before running it.
```

## Install

**macOS** with Homebrew

```sh
brew install asheux/tap/manwise
```

```sh
manwise
```

**Linux** or **Windows** ([Ubuntu in WSL](docs/install.md#linux-and-windows))

```sh
curl -fsSL https://download.manwise.dilate.co.ke/install.sh | sh
```

```sh
export PATH="$HOME/.local/bin:$PATH"
```

```sh
manwise
```

Try `/copy files` to find `cp`. Type `@` to choose an [AI agent](docs/ask.md). Press **Ctrl-Q** to quit.

[Website](https://manwise.dilate.co.ke) · [Guide](docs/README.md) · [Build from source](docs/build.md) · [Contribute](CONTRIBUTING.md)
