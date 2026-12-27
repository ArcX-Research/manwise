# Install manwise

## macOS

Install [Homebrew](https://brew.sh/) first. On Apple silicon, use the native
Homebrew in `/opt/homebrew`. The Intel build can miss compressed manuals
when run through Rosetta.

```sh
brew install asheux/tap/manwise
manwise
```

## Linux and Windows

On Windows, open [Ubuntu in WSL](https://learn.microsoft.com/windows/wsl/install).
Use x86-64 or ARM64 Linux with glibc 2.34 or newer.

If `curl` or `man` is missing on Ubuntu or Debian, run `sudo apt install curl man-db manpages`.

```sh
curl -fsSL https://download.manwise.dilate.co.ke/install.sh | sh
~/.local/bin/manwise
```

To launch with just `manwise`, add `~/.local/bin` to your `PATH`.

[Find your first command](start.md) · [All guides](README.md)
