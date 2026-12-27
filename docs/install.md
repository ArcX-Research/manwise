# Install manwise

## macOS

Install [Homebrew](https://brew.sh/) first. On Apple silicon, use the native
Homebrew in `/opt/homebrew`. The Intel build can miss compressed manuals
when run through Rosetta.

```sh
brew install asheux/tap/manwise
```

```sh
manwise
```

## Linux and Windows

On Windows, open [Ubuntu in WSL](https://learn.microsoft.com/windows/wsl/install).
Use x86-64 or ARM64 Linux with glibc 2.34 or newer.

If `curl` or `man` is missing on Ubuntu or Debian, run `sudo apt install curl man-db manpages`.

```sh
curl -fsSL https://download.manwise.dilate.co.ke/install.sh | sh
```

```sh
export PATH="$HOME/.local/bin:$PATH"
```

```sh
manwise
```

The `export` line makes `manwise` available in this terminal. If a new terminal
can’t find it, add that line once to `~/.bashrc` for Bash or `~/.zshrc` for Zsh.

[Find your first command](start.md) · [All guides](README.md)
