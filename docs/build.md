# Build from source

On macOS, run `xcode-select --install` if you need the developer tools.
On Ubuntu or Debian, run `sudo apt install git build-essential man-db manpages manpages-dev curl`.

Download the current development version and open it.

```sh
git clone --branch frontier https://github.com/ArcX-Research/manwise
```

```sh
cd manwise
```

```sh
make
```

```sh
./build/manwise
```

You should see a prompt. Press **Ctrl-Q** to quit.

To install the program and its manual for your user, run

```sh
make install PREFIX="$HOME/.local"
```

```sh
export PATH="$HOME/.local/bin:$PATH"
```

```sh
manwise --version
```

[Run tests](development.md) · [All guides](README.md)
