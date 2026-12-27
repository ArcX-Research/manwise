# Manwise

Describe a terminal task, search installed manuals, or ask an AI agent for
a command. Manwise can check a proposed pipeline against the manuals on
this host. The six MCP tools are read-only. Only the interactive terminal
offers optional AI agent questions and a small set of local actions.

## Install

**macOS** with Homebrew

```sh
brew install asheux/tap/manwise
manwise
```

**Linux** or **Ubuntu on Windows** with [WSL](https://learn.microsoft.com/windows/wsl/install)

```sh
curl -fsSL https://download.manwise.dilate.co.ke/install.sh | sh
~/.local/bin/manwise
```

Use a 64-bit Intel or ARM system. On Debian or Ubuntu, install any missing
tools with `sudo apt install curl man-db manpages`.

Try `/copy files` to find a command. Type `@` to choose Codex or Claude Code
and ask a question. Your AI agent can run commands and edit files with its
usual permissions. Use a folder you trust. Press **Ctrl-Q** to quit.

[Website](https://manwise.dilate.co.ke) · [Downloads](https://github.com/ArcX-Research/manwise/releases/latest) · [Build from source](#build-and-open)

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

## Build and open

On macOS, use `xcode-select --install` if the developer tools are missing.
On Debian or Ubuntu, install the compiler, man-db and the manuals you need.
For example, the following includes the curl manual and C programming pages.

```sh
sudo apt-get install build-essential man-db manpages manpages-dev curl
```

In the repository root, run

```sh
make
./build/manwise --version
./build/manwise
```

Expect `manwise 0.2.0` and then an interactive prompt. With no arguments,
Manwise opens the browser when standard input and output are both terminals.
Redirecting either stream keeps the MCP interface. Use `browse` or `serve`
to select a mode explicitly.

In the default terminal mode you can type while Manwise checks the viewer
sandbox and builds the manual index. Manual lookups wait for sandbox selection.
If the terminal shows **Reduced sandbox**, run `./build/manwise doctor` for
details. Use `./build/manwise browse --sandbox require` to insist on the
strongest available restrictions before the interface opens.

## Start with a task

Type **show hidden files by size**. Manwise suggests `ls -lahS` locally.
Press **Ctrl-R** to review the exact program and working directory. **Enter**
on that review runs the command. **Esc** cancels. Try **where am I?** for
`pwd` or **how big is this folder?** for `du -sh .`.

The terminal can run 15 fixed, read-only forms of `pwd`, `ls`, `df`, `du`,
`date` and `uname`. They use system programs, fixed arguments and no shell.
They work in the directory where you opened Manwise. Extra arguments,
pipelines and commands that change files have no Run action.

Type **/copy files** to find a tool such as `cp(1)`. Type **@** to choose
an AI agent. **Ctrl-P** opens Commands. Type `flags` to find **Check a
command** or `help` for **Keyboard shortcuts**. Click a row or press
**Enter** to choose it. **Esc** returns to your draft. **F1** shows
shortcuts and **Ctrl-Q** quits.

### Ask an AI agent

Sign in to Codex or Claude Code with its CLI. Open Manwise in a folder
you trust. **Enter** sends the request to the CLI in that folder with
its configured tools and permissions. The AI agent can run commands or
edit files without another Manwise confirmation. The provider may receive
project data and charge for use. Keep secrets out of prompts.

Type **@** in Manwise.
Click a provider or press **Enter** to expand it. Choose a model or
**CLI default**. You can also type a name to filter across providers.
A checkmark identifies the current choice as you browse. Press **Tab**
on a model to cycle through its effort levels, or click **···** or the
level on the right. Manwise remembers the choice for this session.
The local catalog can include models your account cannot use.

Type `hi` and press **Enter**. The input clears and **Working** shows
elapsed time. Manwise waits for the AI agent to finish without a time
limit. **Esc** cancels and restores your draft. Changes the AI agent
has already made remain in place. If you started
with a question, **Enter** on a model sends the pending draft. A click
selects the model and leaves the draft editable.

Try `Give me the command to print my working directory`. Expect `pwd`.
Then type `run it yourself`. If the CLI permits that action in
noninteractive mode, expect the path of the folder where you started
Manwise.

Try `command to search in a file`. With a local `grep(1)` manual, expect
a reference to that page beside your question. A typical answer is
`grep 'pattern' filename`. Type a follow-up while the answer stays visible.
Press **↑** in an empty box or click **You** to edit the last question.

Press **Ctrl-L** from the prompt or click **Replies** to browse this
session's answers. Try it after the two working directory questions above.
Press **←** to see `pwd`, **Ctrl-Y** to copy it, then **Esc** to return
to your draft. **→** moves to newer replies. You can also use **↑** and
**↓**. Browsing never sends a prompt or runs a command.

Manwise keeps these questions and replies in a private temporary file
until you quit. They remain available after **Ctrl-N** or a model change.
Browsing them doesn't add anything to the AI agent's context.

Try asking `How does grep -F work? Show an example.` In both the live
answer and **Replies**, Manwise styles headings, bold text, inline
commands and code blocks. It also aligns bullets and short two-column
tables. **Ctrl-Y** copies the displayed text without the styling or
line breaks added to fit your terminal.

Scroll through a long reply with the mouse wheel or **Page Up** and
**Page Down**. With an empty input, **Home** and **End** jump to the
first and last lines. Manwise stores large replies in temporary files
and shows them in parts. These parts keep the original Markdown so a
split code block stays intact. You can select and copy text in each part.

Long drafts wrap as you type. The box grows to six lines when space
allows. Use **↑** and **↓** to move between lines. The line breaks are
only for display. **Double-click** a word in an input or reply to select
it. Hold the second click and drag in either direction to select whole
words, even across wrapped lines. **Triple-click** to select the entire
draft or one line of a reply. Release to copy the selection. For example,
double-click `--max-time` to copy the whole flag. In an input,
**Shift-←** or **Shift-→** also copies the selected text as you adjust it.
Type or paste to replace the selection, press **Ctrl-Y** to copy it again,
or **Esc** to clear the highlight.

- **Ctrl-V** works as soon as you choose a model. Before you type, it
  shows the AI agent, manual setting and conversation length. Press it
  again to inspect the CLI path and instructions. With a draft, the
  preview shows the matching reference and the second press shows the
  exact prompt. **Esc** returns to editing. An empty preview cannot send.
- **Tab** toggles the **Excerpt** attached to the question. Manwise includes
  up to 12 matching lines or the passage in view in the reader. An **index**
  label means only the short description was available. Even with **Excerpt
  off**, the AI agent can consult all six Manwise tools.
- Follow-ups include excerpts of up to three previous exchanges.
  Manwise keeps replies up to 4,096 bytes intact and marks longer replies
  as omitted. Paste the complete command if needed.
  **Ctrl-P** in the question box switches models. Changing models or
  starting fresh with **Ctrl-N** clears this follow-up context.
  **/** in an empty box opens local manual search.
- Press **Ctrl-Y** to copy the selection, or the whole reply if nothing
  is selected. For a reply in parts, **Ctrl-Y** copies the current part.
  You can also click a command or shell function to copy it. Try asking for a
  shell function that lists files by size. Manwise highlights the code
  and keeps its line breaks. Tabs become spaces. If a reply includes
  extra text, drag over just the part you want. Your terminal must
  allow OSC 52. The highlight confirms
  the copy request.
- **Ctrl-T** checks command options against local manuals. **Esc** from
  the results brings back the reply and any unfinished follow-up.
  **Ctrl-R** reviews a supported local action. **Enter** on that review
  runs the fixed command directly. Scripts have no local Run action.

Manwise connects the CLI to the running installation for each request.
It reserves the MCP server name `manwise_local` and passes along the
browser's startup options. No settings file is needed. The manual sandbox
and tool audit log cover manual lookups only.

### Search from the terminal

Type **/copy files** or press **F2** to try a task. Use **↑** and **↓**
to select a result and **Enter** to read it. In a wide terminal, a slash
search shows a live preview. The right side of each title shows its
manual section so you can tell `printf(1)` from `printf(3)`. With mouse
reporting enabled, scroll over the results to change selection or over
the preview to read. Drag either scroll indicator to jump. Click a
result to select it, click the selected
result to open it, or click a passage to open the reader at that line.
**Page Up** and **Page Down** scroll the preview from the keyboard
(**Fn-↑** and **Fn-↓** on compact Mac keyboards). **Esc** goes back.

From an empty input, **↓**
browses common manuals. **F3** loads `printf(3)` and **F4** checks
`curl --max-tiem 10`. On keyboards with media keys, hold **Fn** with the
function key.

You can also start with a query. Put Manwise settings before the first
query word. Quote a whole proposed command so your shell treats pipes and
other shell syntax as text. Remove secrets before typing or pasting.

```sh
./build/manwise browse 'printf(3)'
./build/manwise browse --source-trust user 'curl --max-tiem 10'
./build/manwise browse 'man --versoin'
```

The first example selects the C library manual. You can also type
`3 printf`. The second should suggest `--max-time` if documented by the
installed curl manual. The third works on Linux hosts with the man-db
manual and should suggest `--version`. Press **Enter** on a suggestion
to inspect the supporting manual. Checking a flag does not validate its
value, the whole command or its effects.

| Action | Keys |
| --- | --- |
| Switch between manual search and command checking | **Tab** in the search box |
| Ask the system viewer for the typed name directly | **Ctrl-O** in manual search |
| Clear the input or start a new search from anywhere | **Ctrl-U** or **Ctrl-N** |
| Scroll the reader | Wheel, trackpad, **↑ ↓**, **j k**, **Page Up**, **Page Down**, **g G** |
| Find a phrase and follow matches | **/** then **Enter**, **n** or **N** |
| Jump to a section or option | **o** or **t**, arrows, then **Enter** |
| Follow a reference and return to your place | **r**, arrows, **Enter**, then **Esc** |
| Pin or unpin the top line | **m** in the reader |
| Open pinned lines or remove one | **Ctrl-G** from search or the reader, then **Enter** or **d** |
| Inspect the manual path, host and digests | **s** in the reader |
| Refresh the index or the open page | **F5** |

For example, open `cp(1)`, press **r**, and select `mv(1)` if your copy
of the manual cites it. **Esc** restores the earlier excerpt, scroll
position and active find results. Manwise looks for references such as
`name(section)` in the current excerpt and under **SEE ALSO**. A citation
can name a manual that is missing on this host.

Use **m** to pin a useful line before starting a new search with **Ctrl-N**.
**Ctrl-G** brings it back. Opening a pin reloads the manual and checks its
text digest. If the text changed, Manwise warns you and starts at the top.
Up to 16 pins and 16 return points stay in memory. A new search clears the
return points. Quitting discards both.

The browser loads the system manual index once per session in the
background. Exact lookups can start immediately. Searches rank names,
prefixes, abbreviations, close spellings and words in descriptions. Try
`/git commit` for `git-commit(1)` or `/crul` for `curl(1)`. Results depend on
the installed index, which can be incomplete. Up to 100 hits are shown for
up to eight words and 256 bytes. A flag immediately after the program
name or a pipe starts a command check. For a subcommand such as
`git commit -m "draft"`, press **Tab** to check the command explicitly.
The browser keeps no on-disk search history. An optional audit log records
tool requests, including automatic previews. Set `NO_COLOR=1` to turn off
the color palette.

## Connect an AI agent

```sh
./build/manwise client-config
```

Copy the `manwise` entry under `mcpServers` from the JSON output to your AI
app's MCP settings and reconnect. If the app asks for a transport, choose
**stdio** and copy the printed command and arguments. The app starts
`manwise serve` for you. Use `--help` to list the commands and startup options.

Ask your AI agent to try this.

> Check how to stop a curl transfer after ten seconds on this host. Show the
> manual lines, check the proposed options and explain what remains uncertain.

It should identify `curl(1)` and `--max-time 10`. Compare with `man curl` on
that computer. You can also give the AI agent the
[Manwise skill](packaging/skills/manwise/SKILL.md).

## Follow a lookup

Try the six tools from a terminal. Each `call` prints the same structured
answer an AI agent receives. Results vary with the installed manuals.

| Tool | When to use it |
| --- | --- |
| `search_manuals` | Find a topic or choose between similarly named manuals. |
| `outline_manual` | See a synopsis and section line numbers before reading. |
| `lookup_options` | Find definitions, argument forms or close spellings. |
| `find_in_manual` | Locate a literal phrase with surrounding lines. |
| `read_manual` | Read a particular passage or page through a long manual. |
| `check_command` | Compare proposed options with the manuals for each command. |

Find the manual first. The search ranks matches across up to four query words.
Use `section` to distinguish a command such as `printf(1)` from the C function
`printf(3)`.

```sh
./build/manwise call search_manuals '{"query":"curl","limit":3}'
./build/manwise call outline_manual '{"topic":"curl","section":"1","limit":4}'
```

Look for `curl` in section `1`, then headings such as NAME and SYNOPSIS.
Follow `next_start` with `start` to continue a search. An unavailable, empty
or stale index can miss relevant manuals. Manwise also looks up exact names
directly, so a known topic may still work.

```sh
./build/manwise call lookup_options '{"topic":"curl","names":["--max-time"],"limit":3}'
./build/manwise call find_in_manual '{"topic":"curl","query":"--connect-timeout","context":2,"limit":1}'
./build/manwise call read_manual '{"topic":"curl","start_line":1,"limit":8}'
```

Look for a definition such as `-m, --max-time <fractional seconds>` and a
required value. The second call locates a separate connection timeout. The
third reads the opening lines. Replace `1` with the match's `start_line` to
read that passage. Use `next_start_line` to continue. Omit `names` to browse
terms. You can also give an attached value or a cluster such as `-n5` or
`-xzf`. Layout varies, so check the text when a definition is unclear.

### Check a proposed command

Remove secrets first. The tool echoes command text in its reply. Your AI app
and shell may retain that text.

```sh
./build/manwise call check_command '{"command":"curl --max-tiem 10 https://example.org"}'
./build/manwise call check_command '{"command":"curl --connect-timeout 3 --max-time 10 https://example.org"}'
```

On a host with these curl options, expect `not_found` and a suggestion of
`--max-time` for the typo, then two `documented` options. Neither request
contacts the URL. For a pipeline, inspect each command and its manual.
`listed`, `mentioned` and `abbreviation` are weaker evidence. Check
`not_checked`, `not_analysed`, `truncated` and `omitted` before drawing conclusions.

The checker handles up to 4,096 bytes and 64 option words. It can follow
common wrappers and subcommands when the manuals support the interpretation.
Shell expansion, aliases, old-style options, nested scripts, remote commands,
builtins and options inherited from other manuals can change the meaning.
Some programs stop reading options after the first operand. Those options
are also listed in `options_after_operand`.

A missing entry says what Manwise found in the selected manual. A program
may still accept the option. A documented option can still be destructive.
Check values, combinations, privileges and effects separately. `call` exits
0 for a tool answer, 1 for a tool error and 2 for misuse or startup failure.

## Choose the host and verify the source

```sh
./build/manwise client-config --ssh reader@docs --sandbox require
./build/manwise call read_manual '{"topic":"ls","limit":5}' --manpath /usr/share/man --source-trust user --timeout-ms 10000
```

The first example prints settings for a trusted SSH destination, without
connecting. Replace `reader@docs` with your alias or login. The client needs
working noninteractive SSH access and `manwise` on the remote PATH. Remote
directories must have simple absolute names without spaces or shell syntax.
When using SSH, the selected host receives the tool input.

The second example reads the beginning of `ls(1)` on the local host.
Repeat `--manpath` to restrict the search to several absolute directories.
Names such as `_exit`, `Module::Name` and `[` are supported. A requested
subsection such as `3p` must match the resolved file.

Check the OS, section, `source` and `source_modified` (Unix seconds).
The optional `footer` is the last short nonblank line and may show a date
or version. `source_sha256` covers the stored primary file, including any
compression. Compare it with `shasum -a 256` on that exact file.
`source_real` records a different resolved path. `source_includes` lists
files expanded by the loader and their hashes. `text_sha256` covers the
formatted text. Index search results are leads. Read the page to check
its provenance.

Choose a threshold with `--source-trust`.

| Setting | Accepted source paths |
| --- | --- |
| `system` | Only paths classified as controlled by root under the ownership and mode checks. |
| `user` | Also paths owned by you or writable by a non-root group. This includes many Xcode manuals on macOS. |
| `any` (default) | Also shared paths, including those writable by other users. |

Stricter settings filter search roots and may omit index descriptions for
an entire tree containing an untrusted entry. Try a known name at the same
trust level. `untrusted_source` means the trust threshold was unmet.
`unsafe_source` indicates a refused file or include. `source_too_large`
can indicate a source over 8 MiB or an assembled manual over 32 MiB.

## Check confinement

```sh
./build/manwise doctor --sandbox require
./build/manwise call read_manual '{"topic":"man","section":"1","limit":5}' --sandbox require
```

Inspect `sandbox.require_met` and the resolver, loader and formatter levels.
`doctor` prints a report even if the policy cannot be met. With `require`,
the second command reads the manual only if the loader and formatter have
full confinement and the resolver has at least write restrictions.
`auto` (the default) selects available restrictions and reports limitations
on standard error. `off` disables confinement.

macOS uses Seatbelt. Linux uses Landlock where supported. A container kernel
may lack it. A full level describes the restrictions Manwise can apply
for that role. Metadata, access to allowed system resources and some Linux
network operations may remain available. Use a dedicated low-privilege
account, trusted system tools and controlled manual roots. See the
[security limits](SECURITY.md) before connecting a sensitive environment.

## Record and verify calls

Use a private directory and an absolute log path.

```sh
logdir=$(mktemp -d)
./build/manwise call read_manual '{"topic":"man","limit":3}' --audit-log "$logdir/calls.jsonl"
./build/manwise audit-verify "$logdir/calls.jsonl"
```

Expect `"status": "intact"`, a record count and `last_sha256`. Keep that
count and digest separately to detect replacement or truncation. A damaged
chain yields exit 1 and a line number. Add `--audit-log` to `client-config`
to record the AI app's calls. A reply that cannot be recorded is refused.
Manual queries, request IDs and paths can appear in the log. Command-check
arguments are recorded by digest and byte count only.

## Give feedback after a failed command

A hook can give an AI agent a spelling hint when a shell tool fails.
Test a [Claude Code failure event](https://code.claude.com/docs/en/hooks#posttoolusefailure)
without running the proposed command.

```sh
printf '%s\n' '{"hook_event_name":"PostToolUseFailure","tool_name":"Bash","tool_input":{"command":"curl --max-tiem 10"}}' | ./build/manwise hook --client claude-code
```

Look for `hookSpecificOutput.additionalContext` mentioning `--max-time`.
To use it, configure a command hook on `PostToolUseFailure` for `Bash` with
the absolute path to `manwise hook --client claude-code`. The hook reads one
JSON object of up to 64 KiB from standard input. It allows one second for
the check and stays silent on uncertain evidence. It never approves, blocks
or retries a command.

For [Gemini CLI](https://geminicli.com/docs/hooks/reference/), use
`--client gemini` with `AfterTool` for `run_shell_command` and a nonempty
`tool_response.error` string. For [Codex](https://developers.openai.com/codex/hooks/),
use `--client codex` with `PostToolUse` for `Bash` only if the integration
supplies a structured `tool_response` with `success: false` or an integer
`exit_code` from 1 through 255. Free-form output gives no feedback.

Try these sample events on a host with the curl manual installed.
Both should suggest `--max-time`. Changing the exit code to zero in the
second event should produce no output.

```sh
printf '%s\n' '{"hook_event_name":"AfterTool","tool_name":"run_shell_command","tool_input":{"command":"curl --max-tiem 10"},"tool_response":{"error":"unknown option"}}' | ./build/manwise hook --client gemini
printf '%s\n' '{"hook_event_name":"PostToolUse","tool_name":"Bash","tool_input":{"command":"curl --max-tiem 10"},"tool_response":{"exit_code":2}}' | ./build/manwise hook --client codex
```

## Operating limits

Each manual tool call has five seconds by default. Set `--timeout-ms` from
100 to 10000. This setting applies only to manual lookups. A session
admits 16 calls, shares lookups and limits concurrent
fetches to four. Retry a `busy` response after a call finishes. Clients
should keep stdin open while awaiting replies and cancel unwanted requests.

Up to eight pages are cached for 60 seconds. Use `"refresh":true` on a
page lookup to bypass the cache. Formatted pages and line indexes use
anonymous temporary files. Allow space for large manuals. Timeout and storage
failures do not turn partial pages into successful cache entries.

## Install, package and test

```sh
make install PREFIX="$HOME/.local"
"$HOME/.local/bin/manwise" --version
man -M "$HOME/.local/share/man" 1 manwise
```

This installs the executable and its manual under the chosen prefix.
The [Homebrew formula](packaging/Formula/manwise.rb) uses the development
branch. To use it from a trusted tap, install with `--HEAD`.

```sh
make package
```

This creates an unsigned native MCP bundle and a matching registry
`server.json` in `dist/`. The identifier assumes a future release tag
matching the version. Build on the target platform and keep each pair
together. This command publishes nothing.

On a published release the workflow builds a separate bundle and registry
record for each supported OS and CPU. For example, the macOS ARM64 pair
for version 0.2.0 is `manwise-0.2.0-darwin-arm64.mcpb` and
`manwise-0.2.0-darwin-arm64.server.json`. Both appear in `SHA256SUMS`.
Registry submission is separate. A numeric release tag such as `v0.2.0`
must match the version printed by `manwise --version`.

```sh
make test
make sanitize
make analyze
make check-hardening
make fuzz FUZZ_SECONDS=30
```

Use Python 3.9 or later for the main tests. Expect passing harnesses and
Python tests, no analyzer findings, a list of checked binary protections and
a summary for each fuzzer. Sanitizers exercise only the inputs tested.
The [contributor guide](AGENTS.md#checks) covers Boundscope, Linux, the
official MCP client and comparing installed manuals.

```sh
python3 scripts/python/evaluate_check.py
python3 scripts/python/sweep.py --limit 100
```

The first command compares option judgments with hand-labelled macOS 26
manuals. It reports misses, abstentions and omissions and exits 1 on a
false `not_found` claim. Other manual editions can disagree with the labels.
The second checks up to 100 distinct topic and section pairs on this host.
Inspect `outcomes` and `section_mismatches`. A base section can resolve to
a variant. An incorrect explicit subsection counts as a failure. With
`--compare`, any difference sets exit status 1, including a newly readable
page. Check `changed_text` separately.

[MIT license](LICENSE) · [cJSON license](vendor/cjson/LICENSE)
