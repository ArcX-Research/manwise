# Contributing to Manwise

Bug reports, clearer examples and code changes are welcome. Be kind in
reviews, explain your reasoning and give others room to ask questions.

## Report a problem or suggest a change

For a possible security issue, follow [SECURITY.md](SECURITY.md) and keep
the details private. Remove secrets, usernames, private paths and audit
records from anything you share.

Search [existing issues](https://github.com/ArcX-Research/manwise/issues)
before opening one. For a bug, include your OS, `manwise --version`, the
shortest steps to reproduce it, what you expected and what happened.
For a manual lookup, name the page and section, such as `printf(3)`.
For a feature, describe the task and give an example of the result you want.

## Open a pull request

1. Create a branch from `frontier`. Follow the [build instructions](docs/README.md#build-and-open)
   and read [AGENTS.md](AGENTS.md) for project conventions.
2. Keep the change focused. Add a test for changed behavior and update
   examples that users will follow. Run the [relevant checks](AGENTS.md#checks).
3. Use commit titles like `fix(protocol): preserve request IDs`. Leave
   binaries, local settings and test reports out of the commit.
4. Target `frontier`. Explain the change, link any related issue and tell
   reviewers how to try it. Report local and hosted results separately
   and mention any checks you skipped.
