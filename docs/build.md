# Build from source

On macOS, run `xcode-select --install` if you need the developer tools.
On Ubuntu or Debian, run `sudo apt install build-essential man-db manpages manpages-dev curl`.

From the manwise repository, run

```sh
make
./build/manwise
```

You should see a prompt. Press **Ctrl-Q** to quit.

To install the program and its manual for your user, run

```sh
make install PREFIX="$HOME/.local"
~/.local/bin/manwise --version
```

[Run tests](development.md) · [All guides](README.md)
