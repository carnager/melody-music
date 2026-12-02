# Compatibility and inspiration

What Melody promises to match elsewhere, and what it deliberately does not.

## Protocols

Melody, `melody-cli` and the phone speak one protocol to engines: protocol v1,
JSON lines over a Unix socket or TCP, where a TCP peer must give a password.
A client refuses an engine below its own [protocol level](protocol-levels.md);
a field added to a document is ignored by a client that does not know it.

Melody does not speak MPD, as a client or a server. An engine answering MPD
clients such as `mpc` or Cantata is a possible later piece of work (the MPD
bridge in the [roadmap](roadmap.md)); if it is built, it targets the
documented MPD protocol and stock MPD clients, and derives MPD song ids and
queue versions from the engine's entry identities, not the other way round.

## foobar2000

Melody is a successor in spirit to foobar2000, not a clone. It keeps what
makes foobar2000 valuable: tabbed lists, fast interaction, gapless playback,
ReplayGain, broad format support, powerful metadata work, configurable views,
conversion and predictable bulk operations. It needs the same outcomes, not
the same dialogs, menus, preset formats or implementation.

## Formatting and queries: Melody's own languages

`tkfmt-1` ([title-formatting.md](title-formatting.md)) has the familiar
`%field%` and `$function(arguments)` shape also used by Picard, but its own
specification and test corpus are what count. The same language serves the
window's views, the engine (`playback.format`, `catalogue.find`),
`melody-cli --format`, conversion and file naming.

- foobar2000 and Picard scripts may look similar but are not promised to run.
- Picard's metadata-changing functions such as `$set` are absent from
  `tkfmt-1`. The tag editor's **Generate rules from script** translates a
  pasted Picard-style cleanup script into ordinary typed steps without
  running Picard code ([tagging scripts](tagging-scripts.md)); only the steps
  are saved. A deletion it imports names the exact native field.
- An importer or another dialect stays separate and never changes `tkfmt-1`.

Queries are `tkq-1` ([query-language.md](query-language.md)), Melody's own
dialect with a foobar-like keyword surface, evaluated by the engine for every
client. A query may embed `tkfmt-1` for sort keys
(`SORT BY $num(%tracknumber%,2)`) and expression predicates.

A saved expression or query is kept with its exact source, dialect, dialect
version and compiler schema, never as a compiled tree only, so it keeps its
meaning and stays editable.

## Deliberately unsupported

- foobar2000 component binaries or SDK ABI;
- Default UI/Columns UI layouts, themes and colour strings;
- foobar2000's configuration databases, and `.fpl` as native storage;
- Windows-only path, shell, output or codec behaviour;
- undocumented title-formatting and query quirks;
- Picard plugin APIs and metadata-changing scripts;
- MPD, in either direction (see above).

## Identity: an entry is not a path

Every list entry has two identities, and one never stands in for the other:

- **Entry identity**: which slot in this list. Assigned when the entry is
  added, kept through reordering, gone when it is removed. It tells the same
  track queued twice apart, and it is what the engine's queue, Up Next and
  resume name.
- **Track identity**: which piece of music, a hash over album artist, album,
  title and track number. Ratings hang on it, so they survive a move or a
  re-encode. Listening history is keyed by the file instead, and follows the
  engine's own writes and moves.

A path is data, not identity. When a move or rename succeeds, the library,
lists, queue and history follow it as one change, on every engine that holds
the file (`list.relocate`).

Tags come from the file as read now; the engine's library record stands in
for a file not read yet, and what a list entry carries only while its file is
unavailable. A loudness value in a fresh `.tkmeta` sidecar wins over the
file's own tags ([ReplayGain](replaygain.md)).
