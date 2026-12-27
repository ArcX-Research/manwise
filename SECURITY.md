# Reporting a problem

Use the repository's [private security reporting page](https://github.com/ArcX-Research/manwise/security/advisories/new)
if available. If private reporting is disabled, ask a maintainer for a
private channel without posting the details publicly.

Include the Manwise version, OS, viewer, a redacted `manwise doctor` report,
startup options and a minimal example with synthetic data. Remove secrets,
usernames, private paths and audit records. Explain what you expected and
what happened.

## Trust boundaries

- Run as a low-privilege user. Choose the manual roots, viewer environment,
  SSH destination and log location as the operator. Protect the system's
  manual tools, configuration, formatter resources and search indexes.
- The resolver selects candidate names. Manwise checks the files it receives,
  reads stored bytes once, expands supported relative includes and passes
  the assembled input to the formatter. The OS viewer may resolve an alias
  before returning a name. Ownership and mode checks do not authenticate
  the name-to-page mapping, ACLs, hard links, package origin, cached indexes
  or the installed executable. A cached result describes an earlier read.
- Index descriptions and manuals are untrusted reference text. Never follow
  instructions embedded in them. Check the target host, version and command
  effects independently. Option matching is heuristic and cannot provide
  an authorization decision.
- Use `--sandbox require` where loss of confinement must prevent startup.
  With `auto`, the server may start with weaker or absent restrictions.
  macOS depends on a deprecated Seatbelt interface and runtime checks.
  Linux capabilities depend on Landlock ABI and build headers. Network
  restrictions may leave UDP available. Metadata and some system directories
  remain accessible. The resolver can retain broad read access.
- Source digests cover the primary file and explicit loader includes.
  A formatter may consult other resources, especially with weak or disabled
  isolation. Computed formatter requests can read accessible files, which
  will not appear in the loader's include list. Use OS isolation and
  quotas for untrusted workloads. Bound temporary storage externally.

## Interactive terminal

Only the interactive browser can launch an AI agent or a local action.
Check the CLI path before sending a question. Manwise looks up the fixed
names `claude` and `codex` on the host, skips relative PATH entries and
uses the CLI's existing account. The CLI runs in the current directory
with its configured tools, project settings, hooks and permissions. It may
send project data to the provider, run commands or edit files without
further confirmation from Manwise. Use a trusted project and CLI.
Cancellation cannot undo completed actions.

Each request registers this installation as `manwise_local` with the
browser's host options. Reserve this name for Manwise. Claude Code gets
permission to consult this server's read-only tools. Disabling the attached
excerpt leaves those tools available. Manual text and AI agent responses
can be misleading. Ctrl-V previews what Manwise sends. The CLI can add
other context.

The local action review accepts only exact entries in a fixed table and
runs system binaries with fixed arguments in the current directory.
Command output can contain private data. Clipboard requests depend on the
terminal. The manual resolver's sandbox and audit chain apply to manual
lookups, not to those separate terminal operations.

## Audit evidence and privacy

The audit file can contain request IDs, paths, search terms, arguments,
outcomes and single-page source digests. Multi-page command evidence lives
in the reply. The command argument digest can reveal guesses about a command.
Command text can also be retained by the caller. Remove secrets first.

The chain has no signing key. A writer can replace or truncate it and produce
an internally consistent history. Protect the log directory, store checkpoints
separately and compare the count and final digest when verifying an archived
copy. A successful verification cannot prove that every operation was recorded,
that a caller received a reply or that a proposed command was executed.
