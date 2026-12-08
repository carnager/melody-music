# Working on Melody

**Melody** is a music player and library tool in the spirit of foobar2000 --
not a clone: `melodyd` is the engine that owns a library and plays it;
`melody` (the window), `melody-cli` and the Android app are its clients. The
application was called Trackbench, then Trackknife; the names live on inside
(`trackknife::`, `src/bench`) and change only where you work anyway.

Read [docs/architecture.md](docs/architecture.md) once, and look in
[docs/decisions.md](docs/decisions.md) before changing a format, stored data,
the protocol or how files are written. Feature documents are listed in
[docs/README.md](docs/README.md); read one when you work on its feature.

## Rules

- **The UI asks; the engine answers.** `src/bench`, `src/workspace` and
  `src/uicommon` read no files and open no engine's database. Converting is
  the one exception.
- **One implementation.** No local-versus-remote branches: a tab names the
  engine its list came from, and every engine is reached the same way.
- **Music files are precious.** Every write is planned, previewed, checked
  again, journaled and undoable; unknown tags and container data survive it.
- Nothing is released and everyone runs the latest: no compatibility code. The
  database has one schema script and a chain of upgrade steps: a change adds
  its step at the end.
- Long work is asynchronous, cancellable and on bounded pools; the UI thread
  never waits on a disk, the network or a database.
- `tkfmt-1` and `tkq-1` expressions people saved never change meaning.
- Paths are raw bytes; only what is shown is text.
- The core is free of Qt. C++23, `GPL-3.0-only` with an SPDX line in new files;
  a new dependency must be GPLv3-compatible.
- Use the simplest change that is structurally right. Delete what it leaves
  unused.

## Checking a change

`scripts/check.py` builds, runs the tests, and checks the formatting and
clang-tidy of what changed: about half a minute. Check once, on what will be
pushed, and fast-forward main to it.

- Cosmetic (wording, layout, icons, docs): `scripts/check.py --no-tests`, and
  no new test. A window test that breaks on such a change and checks nothing
  else is deleted, not repaired.
- Contained: `scripts/check.py -R <tests it touches>`.
- Engine, file writing, database, protocol: all of `scripts/check.py`.

Everything else -- clang, macOS, sanitizers, the whole tree under clang-tidy --
is checked at night (`.github/workflows/nightly.yml`), and an issue is opened
when it fails. Do not wait for CI.

Write a test for logic that can be wrong and for what could lose data: parsing,
planning, writing, storage, protocol, playback order. Test real files for a
container. Prefer a test of the session or model over one through the window.

## Writing things down

The code and its comments say how; the commit message says why. The feature's
document under `docs/` changes when what a user sees does. `docs/decisions.md`
gets an entry only for a choice that is hard to reverse or easy to undo by
mistake. There are no ADRs.
