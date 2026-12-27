# Choose which manuals to read

## On this computer

```sh
manwise call read_manual '{"topic":"ls","limit":5}' --manpath /usr/share/man
```

Look for the first five lines of `ls(1)`. The `source` field shows the file.
Repeat `--manpath` to include more folders.

Use `--source-trust system` for system manuals only. Use `user` to include
your own manuals. The default, `any`, also allows files other users can change.

## On another computer

```sh
manwise client-config --ssh reader@docs
```

Replace `reader@docs` with a trusted SSH destination. This prints
[connection settings](connect.md). The other computer needs manwise installed
and must accept SSH without a password prompt. It receives your lookup requests.

[All guides](README.md)
