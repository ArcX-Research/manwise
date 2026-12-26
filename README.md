# Manwise

Manwise helps AI agents read the manuals on your computer. They can check how a
command works before suggesting what you should run, even when they cannot use
your terminal.

It returns the relevant text and names the manual it came from.

```mermaid
sequenceDiagram
    actor Human as You
    participant Agent as AI agent
    participant Manwise
    participant Manuals
    Human->>Agent: How do I stop curl after 10 seconds?
    Agent->>Manwise: Find how to set a time limit
    Manwise->>Manuals: Read the curl manual
    Manuals-->>Manwise: How the time limit works
    Manwise-->>Agent: Relevant text and where it came from
    Agent-->>Human: Add --max-time 10 to curl
    Note over Human,Agent: Review the command before running it.
```

Manwise reads the manual. It does not run the command the agent suggests.

## Build and connect

Use macOS or Linux. Install the tools needed to build Manwise:

**macOS**, if Apple's developer tools are not already installed:

```sh
xcode-select --install
```

**Debian or Ubuntu:**

```sh
sudo apt-get install build-essential man-db manpages
```

For C programming manuals, also install `manpages-dev`.
On other versions of Linux, install the matching build and manual tools.

Open a terminal in the Manwise folder and build the program:

```sh
make
```

Print the settings for your AI app:

```sh
./build/manwise client-config
```

Copy the printed `manwise` entry into your AI app's **MCP settings**, where you
add tools, then reconnect. Your app starts Manwise for you.

If the app asks how to connect, choose **stdio**. Copy the **command** and
**args** values exactly as printed.

## Try it with your AI agent

> Use Manwise to check how to stop a curl request after ten seconds.
> Show me the relevant part of the manual.

The answer should name the manual and explain what to do. Compare it with
`man curl` on the same computer. You can also ask:

- Find manuals about file permissions.
- Look up how curl saves a download to a file.
- Explain printf using its C manual.

For regular use, add this instruction to your project's agent guide:

> When unsure how a command works, use Manwise to check its manual. Name the
> manual you used, and check that it matches the program and computer we are
> working on.

## What your AI agent can ask

Manwise gives your AI agent five tools. Each one reads manuals; none runs a
command.

| Tool | The question it answers |
|---|---|
| `search_manuals` | Which manuals are about these words? |
| `outline_manual` | What parts does this manual have? |
| `lookup_options` | What does this option do, and does it take a value? |
| `read_manual` | What does this part of the manual say? |
| `find_in_manual` | Where does the manual mention this text? |

You can ask the same questions yourself, without an AI app. To search:

```sh
./build/manwise call search_manuals '{"query": "copy files", "limit": 3}'
```

On macOS the first result is the `cp` manual:

```json
"topic": "cp",
"section": "1",
"description": "copy files",
```

Commands are listed before programming and other manuals. `next_start` in the
result gives the position of the next result, when there are more.

To look up one option:

```sh
./build/manwise call lookup_options '{"topic": "curl", "names": ["--max-time"], "limit": 3}'
```

The result holds the entry that describes the option and says that it takes a
value in the next word:

```json
"term": "-m, --max-time <fractional seconds>",
"argument": "required",
"next_word": "argument"
```

Options can be given as you would type them: `-xzf`, `-n5` or `--max-time=5`.
An option the manual does not describe comes back with `"found": "absent"`
and up to three similar names. That says what this computer's manual holds.
It does not prove that the program rejects the option.

To see the parts of a long manual before reading one of them:

```sh
./build/manwise call outline_manual '{"topic": "ls", "limit": 4}'
```

The result gives the manual's name line (`ls - list directory contents` on
macOS), its synopsis, and each heading with the lines it covers. Pass those
line numbers to `read_manual` as `start_line`.

`manwise call` exits with 0 when the tool answered, 1 when the tool reported
an error such as `not_found`, and 2 when the request itself was not valid.

## Which manuals can it read?

The manuals come from the computer running Manwise. Check that they describe
the version of the program you are using.

A search uses your computer's list of manuals, which may be missing or out of
date. It also looks for a manual named exactly like each word you gave, so
`rsync` is found even when the list does not have it. When there is no list at
all, as in many containers, the result says `"index": "unavailable"`: ask for
the manual by name instead.

To use a particular folder of manuals, replace the example below with that
folder's full path:

```sh
./build/manwise client-config --manpath /absolute/path/to/share/man
```

Repeat `--manpath` for each folder you want to use. Only those folders will
be searched.

Manual names may include leading underscores (such as `_exit`), namespace
separators (such as `Module::Name`), or the `[` command. Subsections such as
`1ssl` and `3p` are checked against the installed source; another section is
not silently substituted.

There is no byte limit on a formatted manual. Large references such as `ffmpeg-all`
are formatted into anonymous temporary files, with a disk-based line index.
The complete manual stays available without loading it all into memory.
Follow `next_start_line` to read it in full; individual replies remain bounded
and paginated. Temporary files are released when a cached page is replaced or
Manwise closes, including after cancellation and disconnects.

Each request has a deadline (five seconds by default; use
`--timeout-ms 10000` for a slower computer). Available temporary disk space
also limits what can be read. A timeout or storage failure returns an error;
partial manuals are never cached as complete pages.

Manwise relies on your computer's tools for reading manuals. Use tools and
manual files you trust.

## Where did the text come from?

Every result names the file that was read, so that you or your AI agent can
check it:

```sh
./build/manwise call read_manual '{"topic": "ls", "limit": 1}'
```

On macOS the result includes:

```json
"source": "/usr/share/man/man1/ls.1",
"source_sha256": "831758775fe2fdaa3d5acf913dfd5024a608fd3538281e0d1cab857ce66faa95",
"source_trust": "system"
```

The digest is of the file as it is stored; compare it with
`shasum -a 256 /usr/share/man/man1/ls.1` (yours may differ from the one
above). A result also has `source_real` when links led to a file of another
name, and `source_includes` for each file the manual pulls in, with its
digest. The text you get is the text of exactly those files.

`source_trust` says who could have changed any of them, or a folder or link on
the way to them:

- `system`: only the administrator (root).
- `user`: also you, or a group that may write there.
- `shared`: another user of the computer, or anyone.

To refuse manuals that other users could have changed, add
`--source-trust user` (or `system`) where you added `--manpath`:

```sh
./build/manwise call read_manual '{"topic": "ls", "limit": 1}' --source-trust user
```

A manual that does not qualify is answered with `untrusted_source` and no text.

Manwise also refuses, with `unsafe_source`, a file or an included file that
is not a regular file, has a misleading name, or lies outside the
`man1`, `man3`, ... folders without being a manual that only you or root
could have put there. A manual file larger than 8 MiB, or 32 MiB with what it
includes, is answered with `source_too_large`. When your AI agent reports one
of these, look at the file it names before you rely on that manual.

The label covers the files Manwise read and the paths it was given. Your
computer's `man` chooses the file for a name, and may follow a link or a
one-line page that points to another page without saying so. Permissions set
through access control lists are not taken into account. On Linux, a manual
written to deceive can still make the formatter read one more file by its full
path, in ways Manwise does not look for; that file is not listed.

## Tests

With Python 3.9 or later installed, run the tests:

```sh
make test
```

To check for memory errors, you also need the Clang C compiler:

```sh
make sanitize
```

See the [contributor guide](AGENTS.md#checks) for more checks.
To understand how Manwise works, read the [code](src/c/) and [tests](tests/).

[MIT license](LICENSE). cJSON has its own [license](vendor/cjson/LICENSE).
