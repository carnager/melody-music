<!-- SPDX-License-Identifier: GPL-3.0-only -->
# Melody and melodyd simplification

Start at `53d49e17`. Keep the Qt desktop's features, interaction and appearance,
the protocol, stored data, file safety and playback behavior. The stretch goal
is to halve production code. Count physical lines, including blanks and
comments, in tracked C++ sources and headers under src, counting shared code
once. Keep tests outside the count.

```sh
git ls-files -z 'src/*.cpp' 'src/*.hpp' | xargs -0 cat | wc -l
```

| Checkpoint | Production lines | Removed since start |
| --- | ---: | ---: |
| Baseline | 202,958 | 0 |
| Catalogue and file requests | 202,504 | 454 |
| Transactions and presets | 202,007 | 951 |
| Desktop dependencies and plugins | 201,839 | 1,119 |
| Error returns | 200,985 | 1,973 |
| File moves | 200,888 | 2,070 |
| Opening a catalogue once | 200,899 | 2,059 |
| Playback workers and scrobbling | 200,767 | 2,191 |
| Desktop scrobbling settings | 200,685 | 2,273 |
| Prepared text writes | 200,196 | 2,762 |
| Engine settings in the desktop | 199,990 | 2,968 |
| Desktop presets and saved searches | 199,656 | 3,302 |
| SQLite connections and recovery journals | 199,490 | 3,468 |
| Playback commands and gapless transitions | 199,296 | 3,662 |
| Settings pages and tag editor | 199,202 | 3,756 |
| Track selection across outputs | 198,894 | 4,064 |
| List updates after a write | 198,822 | 4,136 |
| ReplayGain write plans | 198,664 | 4,294 |
| Draft reads and tagger reloads | 198,565 | 4,393 |
| Matching files after a batch save | 198,522 | 4,436 |
| Tagger and artwork progress | 198,397 | 4,561 |
| Open files and revisions | 198,243 | 4,715 |
| Moves with and without tag edits | 198,070 | 4,888 |
| Filesystem metadata on prepared copies | 197,810 | 5,148 |
| Tag and artwork save workers | 197,620 | 5,338 |
| Portable tagging scripts | 197,263 | 5,695 |
| Saved tagging script rows | 197,159 | 5,799 |
| Script previews | 197,033 | 5,925 |
| Script editor updates | 196,962 | 5,996 |
| One prepared copy for cover edits | 196,092 | 6,866 |
| Batch cover review | 196,042 | 6,916 |
| Cover selection and folder review | 196,036 | 6,922 |
| Reading artwork once | 195,880 | 7,078 |
| Saved playlist sync | 195,727 | 7,231 |
| Playlist entry lookup and edits | 195,681 | 7,277 |
| Playlist and queue batches | 195,623 | 7,335 |
| Stored playlist edits | 195,604 | 7,354 |
| Track descriptions and query snapshots | 195,561 | 7,397 |
| Bounded library reads | 195,495 | 7,463 |
| Library page columns | 195,496 | 7,462 |
| Reviewed writes across jobs | 195,429 | 7,529 |
| Job delivery and client buffers | 195,391 | 7,567 |
| Audio values in lists and history | 195,308 | 7,650 |
| CUE gain and queue edits | 195,227 | 7,731 |
| Audio fields on the wire | 195,006 | 7,952 |
| Playback checkpoints | 194,996 | 7,962 |
| Playback order and track lookup | 194,858 | 8,100 |
| Private engine state | 194,848 | 8,110 |
| Scrobbling queues and account changes | 194,754 | 8,204 |
| Scrobbling settings requests | 194,708 | 8,250 |
| Conversion preset storage | 194,577 | 8,381 |
| Encoder preset validation | 194,558 | 8,400 |
| Preset build dependencies | 194,582 | 8,376 |
| Plugin settings and commands | 194,503 | 8,455 |
| Tagger preparation and cover review | 194,473 | 8,485 |
| Tagger Apply results and retries | 194,388 | 8,570 |
| Batched tag reads | 194,289 | 8,669 |
| Tagger selection refresh | 194,185 | 8,773 |
| Playlist refresh after a write | 194,155 | 8,803 |
| Tag editor audio details | 194,097 | 8,861 |
| Tag lookups and playlist columns | 194,070 | 8,888 |
| Search and Quick Pick | 194,047 | 8,911 |
| Artwork reads on close | 194,019 | 8,939 |
| Interrupted tag writes | 193,954 | 9,004 |
| Interrupted renames and copies | 193,666 | 9,292 |
| Catalogue and desktop build dependencies | 193,702 | 9,256 |
| Up Next selection and queue edits | 193,693 | 9,265 |
| Plugin triggers and status buttons | 193,671 | 9,287 |
| Plugin programs and provider fallback | 193,617 | 9,341 |
| Playlist selections and drops | 193,349 | 9,609 |
| Daemon startup and shutdown | 193,344 | 9,614 |
| Shared client and engine code | 193,189 | 9,769 |

## Catalogue and file requests

The desktop now defers one connection instead of implementing every catalogue
method twice for lazy opening and failure. Ordinary calls, chunked reads and
jobs share the connection or its error. A new catalogue can reconnect. The
file client shares request and job error handling, keeping a single connection
for batches and the existing deadlines for long operations.

The catalogue interface used to expose the database implementation to 82
desktop-only objects in the Linux dev build. Ninja now reports zero desktop-only
objects depending on local_catalogue.hpp. The public interface still has broad
dependencies. Counts come from intersecting `ninja -C build/dev -t deps` with
the object outputs in `-t commands melody` minus `-t commands melodyd`.

The remote catalogue test covers deferred opening and failure propagation.

## Transactions and presets

The two operation journals and the list repository now share SQLite statement
ownership, revision encoding and transaction cleanup. A failed begin leaves the
caller's transaction alone. An early return or failed commit rolls back the
transaction that began here. Each journal retains its own validation rules.

Four kinds of saved presets now share the checks for capacity and exact name
ownership, and deletion. The list repository test exercises the 256-item
boundary and transaction ownership, including a deferred constraint failure.

## Desktop dependencies and plugins

Configuration and file tools expose what the window needs separately from
the dialogs and tag editor session. Settings has a single page enum. The
tag editor keeps undo copies when applying tags, artwork and moves through
one adapter. The outbox ledger stays private to the file work implementation.

The desktop dependency count for tagger_session.hpp fell from 62 to 22,
and for remote_file_work.hpp from 69 to 14. These are counts of potentially
affected objects in the Linux dev build. They do not measure elapsed time.

Every window has one plugin host. The host's cache and individual plugin
runs use the same settings reader. A test covers plugins with identically
named settings and different secrets. The plugin and lyrics panels share
the same loading indicator.

## Error returns

One typed helper builds a failed Result from a code, message and optional
ordered context. This replaces 494 repeated error returns, including 13
local helper implementations. Existing errors with domain-specific work
such as path escaping keep that work. The core test checks the same ordered
context through a value result and an empty context through a void result.

## File moves

Cross-filesystem copies and moves that also edit tags share the journal
sequence for preparing a file at its destination. Each still validates its
own inputs and verifies the prepared bytes in its own way. The initial
target check now uses the planned record directly, keeping the locked
source revision for alias detection on a byte-preserving move.

The new tests ran against both implementations. They cover a target that
appeared after preflight and a journal failure after preparation. In the
latter case, the original survives, the temporary file is gone and the
library has received no update.

## Opening a catalogue once

A deferred future made the first connection lazy but added work to compile
the remote catalogue. The final implementation uses std::call_once. Eager
clients pass their result directly. The new test starts two callers together
and checks that an unavailable engine is contacted once and both receive the
same error.

## Playback workers and scrobbling

Five engine services share one start, wait and stop sequence. Each still
runs on its own thread and the playback store saves once more after joining.
Last.fm and ListenBrainz share the pending now-playing update and HTTP
response limits. Each keeps its own credentials, retry rules and queue format.
Tests cover restarting a worker and resending a queued Last.fm listen with
its original timestamp after reopening the state file.

## Desktop scrobbling settings

Both services use the same list of engine endpoints, row construction and
asynchronous status updates. Rows only append, so a reply can use the same
index even when the list grows. The window tests add an engine during a
Last.fm handover and check that a refused replacement token still leaves the
previous ListenBrainz account available to disconnect.

## Prepared text writes

FLAC, MP3, MP4, Ogg Vorbis and Opus, and WavPack share validation,
exclusive copying, permission restoration, syncing, rereading and the final
source check. Each writer supplies the edit and the proof that its container
survived. WavPack retains its exact revision comparison.

The text check sorts views of native identities. It no longer needs copies
of both documents to exclude pictures or rating frames verified separately.
MP3 checks the same rating byte on the in-place and prepared paths. The
new test ran before and after the change on real Opus and Vorbis fixtures.
It checks that a mismatched codec or an unrelated adapter leaves no copy.

## Engine settings in the desktop

Each engine now supplies its pages together. The dialog no longer searches
temporary widgets for children with matching properties. Output and watch
controls follow the selected engine. Music and playlist folders stay with
the engine holding the library. One test deliberately reverses page order
to exercise that distinction.

The folder, watch and output sessions deliver worker results through Qt
continuations bound to the session. Tests cover queued output edits, invalid
icons and playlist styles, and losing the engine before changing watch and
undo settings.

## Desktop presets and saved searches

One desktop worker owns the connection to presets.sqlite. It opens the
database, creates the directory and runs saved searches' storage requests
in order alongside preset edits. The engine workspace no longer forwards
these calls. A catalogue connection no longer carries a desktop file path.

Tests close a search dialog while a save is queued, try a stale deletion
after a rename and check the result after reopening. Another test makes
the database path unavailable, checks queued errors and restores the path
so a new search session can recover.

## SQLite connections and recovery journals

Each journal, the library and the MusicBrainz cache now keep the connection
that checked or upgraded the schema. Each used to open the file twice.
The shared opening code keeps the pre-upgrade backup and foreign-key checks.
The journals still use FULL synchronization and the index still uses NORMAL.

The journals share the encoding of backup transitions and failure evidence.
One metadata query defines the columns read by recovery, individual lookups
and undo. A test uses an in-memory database to detect a second connection
and checks recovery order for multiple attempts and raw paths.

## Playback commands and gapless transitions

The playback worker moves the queued track into the current slot in one
operation. Its path, revision, selection, sample range, gain and occurrence
token travel together. Transport commands now specify only the values they
use. One rule defines the settings that survive a replacement load.

The real-time test queues a second segment of the same file with its own
gain and token. It checks both slots before and after the handoff, including
a late request to change what comes next once the audio is already buffered.
These checks passed before and after the change.

## Settings pages and tag editor

The Settings constructor lists the pages in order. Each builds its own
controls, removing 28 widget pointers from the dialog. The tag editor and
Settings share a page identifier, so opening a page from the editor no
longer needs a translation between enums.

The engine password and three service keys share the Show control code.
A test checks that each one edits its own draft value and reveals only its
own text. It passed before and after the change.

## Track selection across outputs

The player passes the existing TrackSource through to local decoding,
agents and UPnP. A file, a selected stream and a sample range share the
same load and queue operations. Restoration still carries a position and
revision separately. The agent still clears the selection and range when
the engine has converted that part into a whole stream.

The UPnP test checks the selected stream, range and token after a gain
change re-arms a queued track. It also checks the stream request for a
direct start. Both checks passed before and after the change.

## List updates after a write

A list applies a CUE or sidecar result in one pass over its rows and undo
history. Album and track fields keep their distinct scopes. Metadata writes
and relocations share the checks for stale rows before changing any visible
row. Undo now drops cached display values for changed tracks, too.

## ReplayGain write plans

The planner groups edits by sheet or sidecar and finds all their occurrences
in one pass over the selection. Revision checks and field validation are
shared. A duplicate with no edit still belongs to the write. Only edited rows
can cause a conflict.

A temporary harness compared the complete plans against the previous code
for 1,000 seeded drafts. All matched. In a separate stress case with 4,096
chapter gains on one file, median planning time over five runs went from
673 ms to 1.66 ms. Both planner functions were compiled at `-O2` against the
dev libraries with an in-memory revision reader. This isolates the repeated
scans. It excludes measurement, file I/O and writing.

## Draft reads and tagger reloads

Readers use the ordered edits or just one row's edits. The write planner
holds a copy-on-write snapshot across callbacks. A test clears the live
draft while the first sheet is checked and verifies the second sheet still
has its original edits.

Scripts now load the file's fields before applying edits. The old merge
assumed files and the grid ordered their fields alike, which could bring
back a removed title. A regression test failed before this change.

One reload path covers changes elsewhere, writes here and conversions.
A row records what happened to it. Reload carries its edits directly,
skipping the saved rows without first copying and pruning the draft.

## Matching files after a batch save

After Save, conversion or Undo, the tagger looks up the new path for each
row while preparing the next read. It used to scan the entire selection
for every written file. Reload also skips building a provisional selection
that an open grid would discard.

The tagger test now edits two occurrences of the same FLAC file. It
checks both copies after Save, Undo and a second Save, with just one
backup for the physical file. It passed before the change.

## Tagger and artwork progress

The progress bars poll two counters per job. The three save workers no
longer build a second list of states and errors that the windows never
read. Conversion shares the tagger's start and finish logic. Retry looks
up each file's outcome by raw path and keeps the reviewed revision.

A test pauses after one of two files is written, checks the progress bar
and lets the second file fail or stop before retrying. It passed before
and after the change.

## Open files and revisions

File writers, publication, undo and playlist transfer now share one owner
for an open descriptor. Explicit close failures can still stop a write.
The same conversion from a filesystem status to a revision is used at
discovery, preflight and commit. A test moves a live descriptor twice
and checks that the replaced descriptor closes and the new one stays open.

## Moves with and without tag edits

One bounded worker queue handles both cases, including progress, cancellation
and checking which missing directories this batch created. Preparation and
Apply index reviewed paths once. Rechecking a file copies only its own plan
entry. A mixed FLAC batch exercises rollback, directory reuse, out-of-order
tag edits, a plain move and an unchanged file.

## Filesystem metadata on prepared copies

Tag saves, backups and moves use the same bounded attribute reader and
the same checks for ownership, permissions and user attributes. Moves
retain their destination-specific warnings. The journal record supplies
the file paths and operation ID for errors. A FLAC save test checks empty
and binary attributes on the published file and its backup.

## Tag and artwork save workers

Tag and artwork jobs now share per-file results, progress events, their
wire representation and the worker queue. The two plans and the overall
job results remain distinct. CUE sheets and sidecars still follow the tag
writes in order.

A parallel tag save could count a completion and deliver the update after
a later one. Counting and reporting now happen under the same lock. An
eight-worker test caught the old race and passed ten consecutive runs
after the change. The engine test checks the final artwork progress event
through a client connection.

## Portable tagging scripts

Import, export and the early text size check now walk the same fields.
This includes the expression and dialect for grouped numbering. A sample
covering every action exported byte for byte as before. The test also
rejects extra keys, misspellings and nulls on each action.

## Saved tagging script rows

The SQLite reader checks dialects, number ranges and match modes once per
row before constructing a typed action. Literal lists use the same mapping
on save and load. A repository test reads every stored kind and injects
seven invalid payloads, including absent versions and oversized integers.
Each error identifies the affected script. The schema is unchanged.

## Script previews

A preview uses the logical metadata already in the grid and builds a
second document only for native fields, freeform targets or exact draft
edits. Filter membership and target lookup are indexed. Repeated captures
share a destination resolved once per pattern. A test combines two draft
values into one field and checks both their order and the per-cell limit.

In a local dev build, trimming Title and copying AlbumArtist to Artist
on 5,000 synthetic rows with 16 tags each took a median 46 ms, down from
138 ms. The same test executable loaded each version of the metadata
library for two batches of three calls, reversing the order for the second
pair. Each call produced 5,000 changed cells. Only preview planning was
timed, excluding grid creation and display.

## Script editor updates

The editor installs parsed steps before scheduling a preview. Previously,
pasting a complete script into an empty Raw tab could leave it waiting for
a second edit. A session test reproduced this and covers invalid text,
export, import and staging the latest edit. The editor uses one timer for
debounced edits, skips reparsing text already checked on export and drops
cancelled results. Preview workers own their inputs so closing the editor
does not require a blocking join.

## One prepared copy for cover edits

A single cover, a batch of covers and covers saved with tags now use the same
writer and the same inventory projection as the journal. Native FLAC streams
straight to the exclusive destination, skipping the initial whole-file copy.
The preservation check compares untouched picture blocks even when removals
shift their positions. A real-file test changes only the surviving picture's
color depth and checks that verification refuses it.

## Batch cover review

Index tag and picture plans by raw path and original picture number. The
desktop, export, conversion and review now derive the same image reference
from an inventory item. Cache the donor inventory once, then check every
target's review against it. A regression test reproduces a stale second
review that used to pass by reusing the first target's result.

For a local comparison, compile the merge from `5aefd485` and the indexed
one together with GCC's debug settings. Merge 5,000 synthetic cover additions
into an empty tag plan five times each, alternating which runs first. Verify
the paths, occurrence indexes and artwork after each run. Median merge time
was 174.2 ms before indexing and 5.5 ms after. This excludes input setup,
file reads, image conversion, saving and the UI.

## Cover selection and folder review

The desktop keeps one picture and its writable targets together. Grouping a
shared cover, finding the previous thumbnail and replacing fetched fronts no
longer scan every selected track for each row. Copy to Selection keeps both
embedded and folder pictures on their engine. Picked images still travel
from the desktop.

Folder copies follow the target track and picture. Two originals can shrink
to identical embedded JPEGs and still need different folder images. Review
refuses conflicting originals in one folder, shares equal-size conversions
and inspects each destination once. Commits still check the files afresh.

## Reading artwork once

Inventory and individual picture reads now share the container adapters and
the rules for missing MIME types and dimensions. A selected picture is
checked against its reviewed size before copying its bytes. Real-file tests
check the returned bytes for MP3, MP4, Opus and Vorbis alongside the FLAC
donor test. Picked images take one bounded read per preview or upload.
Saving reviewed images still checks their revision and fingerprint.

## Saved playlist sync

Melody and melodyd share one playlist item reader and writer. Opening a list
now decodes each item once, and the same conversion as file opening carries
CUE ReplayGain into the tab. Change detection hashes typed fields so it
preserves the precision of peaks. Scratch tabs skip the sync snapshot
entirely, including when playback starts.

The window tests check that scratch tabs need no sync reads and that an
opened CUE range, stream selection and gain survive without a new revision.

## Playlist entry lookup and edits

A tab indexes its stable entry identities on demand. Playback and library
replies share that index, including when a track appears twice. A reply
for a file replaced in the meantime is discarded. The edit planner matches
each wanted entry once. Applying an edit batch works on references until
all operations have passed validation, avoiding a copy of every track.

Tests cover reordering during a lookup, a late reply, undo, moving an
updated insert, and rollback after an invalid move.

## Playlist and queue batches

A single cursor splits moves, inserts, updates and removals across requests.
Queues continue after the last entry sent. Saved lists wait for each revision
and share an immutable set of fingerprints with the tab, advancing just a
count while appending. The tests cover a 7,999-entry move and a split middle
insert in an 8,000-track list.

For the preceding planner and application changes, a local GCC -O2 sample
moved three entries from index 100 to just before index 90,000 in 100,000
synthetic tracks. Against ace35c51, median planning time fell from 18.84 ms
to 9.95 ms and application from 29.62 ms to 11.52 ms. Nine pairs alternated
order after a warm-up pair and checked every resulting identity and title.
This measures in-memory edits only, excluding SQLite, network and rendering.

## Stored playlist edits

List updates, renames and draft commits share the same revision update.
SQLite checks entry uniqueness during append. A removal deletes by entry
identity inside the transaction and reads the remaining items only when
requested. Mixed edits reuse the untouched prefix from edit application instead of
copying every old track to find it.

A summary-only removal at index 22,500 in a fresh 50,000-track SQLite
playlist took a median 2.18 ms, down from 104.94 ms at ace35c51. This
local GCC -O2 sample alternated the order of nine pairs after a warm-up
pair. The timing covers the repository edit through commit. Each run
checked the resulting revision and reloaded all remaining entries outside
the timed section. Playing lists can still require the complete result.

## Track descriptions and query snapshots

Library queries and playlist descriptions share their track fields and
technical data. Query snapshots still carry raw paths, folded values and
optional history. Descriptions keep the dates added and display values.
Move lookups now use the same named file revision as the descriptions,
and a short reply or incomplete move no longer invents a revision.

Tests cover raw path bytes, repeated artists, signed modification times,
missing history and malformed field pairs.

## Bounded library reads

Library and file requests now decode and release each batch before asking
for the next one. Ordered reads reject short batches before a later result
can land on the wrong track. Bulk reads respect cancellation between calls,
and remote refresh passes the same changed-files-only option as local refresh.

## Library page columns

One table defines the 18 library fields for both ends. The client resolves
column positions once per compact page and takes ownership of reply strings.
Folder listings also avoid copying a whole page. The path decoder builds its
lookup table at compile time.

Decoding 50,000 synthetic tracks with all 18 columns took 8.4 ms, previously
14.0 ms. Both decoders used the same optimized path decoder and produced
identical entries. Medians of nine alternating pairs after warmup, GCC -O2.
This excludes JSON parsing, transport, database work and drawing.

## Reviewed writes across jobs

A tag plan with a blocking issue in its last batch could already have
written the first files. The client now checks the entire plan before
submitting any part, then encodes one batch at a time. The engine still
validates each part and checks each file at commit. Runtime failures remain
per file. Cancellation accounts for unstarted CUE sheets and sidecars too.

Tag and cover jobs share validation, progress and result handling. The
journal callback for tags, ratings, covers, CUE sheets and sidecars keeps
the library refresh inside the commit and retains undo copies on request.

## Job delivery and client buffers

A completion could arrive between checking for a waiter and saving the
outcome for later. Both paths now use the same lock as registration.
A second waiter gets an error, and a disconnected client still returns a
buffered result. The general event handler keeps seeing the same events.

The client parses each line in place and moves job parameters and outcomes
through the request. Cover and artist lookups share reply handling. A local
socket test raced 5,000 registrations against progress and completion and
checked each result against its job.

## Audio values in lists and history

Saved lists, tabs, playback and listening history use the same sample
ranges, stream selections and ReplayGain values. The stored fields and
SQLite column names stay the same. Queue construction moves the playlist's
strings and keeps the entry identities. Tab searches and list views build
listening history requests from the same row information.

## CUE gain and queue edits

Opening a CUE sheet and playing its projected tab rows now use the same
ReplayGain parser, including leading plus signs and sanity limits. Queue
edits notice changes to those overrides. They no longer need a separate
vector of gains aligned by row, and Up Next sends its pending rows directly.

## Audio fields on the wire

Queue edits, stored lists, file work and output agents share the readers
and writers for sample ranges, stream selections and ReplayGain. The
desktop reads queue entries using the engine's parser. An explicit stream
zero stays distinct from a missing index. Out-of-range integers are
rejected before an enqueue or replacement can change the queue.

## Playback checkpoints

The five-second save samples the position and queue revision together.
It copies the queue and Up Next only when they need saving, and skips
unchanged position writes. Stop clears the stored anchor on the next save.
A restart that is still waiting for its speaker keeps its saved position
and the file revision needed to check it.

In a local dev build with 50,000 synthetic tracks and a recording output,
taking a full player snapshot took about 9 ms. An unchanged revision
returned only the position and revision in under 1 µs. This measures the
in-memory snapshot including destruction, excluding JSON and SQLite. The
sample used the median of 11 alternating runs after warmup, with the
position-only call averaged over 10,000 iterations per run.

## Playback order and track lookup

The desktop and engine use the same lookup by entry identity. It checks
the remembered row first, indexes only as far as a search needs, and keeps
that work across appends. This costs a hash table for rows reached by
searches. Playback order needs just the current row and the return point.
The engine now handles a gapless handover and an explicit start together,
including telling other clients when a pending request leaves Up Next.

A local comparison with 4c1489a0 replayed 8,000 operations on 17 synthetic
tracks with a recording output and shuffle off. Status, current entry,
duration, path, gapless successor, consumed entry, queue size and pending
request count matched at each step. The sequence included requests, skips,
gapless transitions, reorders, appends, removals, repeat, single and consume.

For a separate timing sample, compile the player and playback selection
with GCC at -O2 and play the last of 50,000 synthetic tracks on the
recording output. Reading player state went from about 35 µs to under
1 µs. Taking an in-memory checkpoint of an unchanged queue went from
about 2.8 ms to under 1 µs. The medians cover four runs per version,
alternating order, with 11 samples each after warmup. Each sample averaged
500 state reads and timed one checkpoint. This excludes the first lookup,
database writes, audio decoding and UI work.

## Private engine state

Last.fm, ListenBrainz and listening rooms now use the same prepared-file
writer as configuration. Engine state always replaces its own directory
entry with an owner-only file. Configuration keeps its existing permissions
and follows links as before. Each write gets a fresh temporary file.

## Scrobbling queues and account changes

Last.fm and ListenBrainz share one outbox implementation. Each still owns
its own worker, credentials, retry clock, queue limits and saved fields.
A sign-out or account switch invalidates outstanding replies. A refresh
for the same account can still acknowledge a listen already accepted.
A delayed token check cannot undo a sign-out.

Changes to an account and its options take effect after the save succeeds.
An unreadable queue is left alone. Local test servers exercise delayed
responses, a malformed acknowledgement, retry after restart and fallback
to sending one listen at a time when a batch is refused.

## Scrobbling settings requests

Engines answer account changes with the same public fields as status.
The desktop uses that answer directly for Last.fm options, saving a
second connection. Each settings row sends changes in click order and
shows the latest reply. Different engines still work independently.
Window tests toggle both options rapidly and check the engine's reply.

## Conversion preset storage

Output layouts, destinations and encoder presets each list their SQLite
columns alongside the members they store. Reads, inserts and updates use
the same list. Integers must fit before conversion. A stored VBR quality
of 4294967297 used to reload as 1. The repository test checks that case,
a fraction and malformed text, and round-trips a valid quality of -2.

## Encoder preset validation

Saved presets and presets passed to the engine use the same conversion
rules. The decoder checks signed and unsigned integers before conversion.
The file work test round-trips every built-in preset and rejects oversized
depths, malformed quality settings and an invalid artwork flag. Valid
requests use the same fields and defaults as before.

## Preset build dependencies

Saved layouts, scripts and encoder presets have separate headers. The
desktop workspace can offer the converter without including the conversion
job. The converter and tag editor now load layouts the same way. The
converter still offers layouts when no destinations can be reached.

Compared with b6d4f5ee, the number of objects depending on the encoder
preset header fell from 109 to 17, the conversion job from 47 to 6 and
metadata transformations from 116 to 53. Count unique objects in the
union of the melody and melodyd dev builds using Ninja's commands and
deps tools. This measures the scope of recompilation, not elapsed time.

## Plugin settings and commands

The plugin editor, timers and plugin host use one settings reader. The
editor reads all saved values together and applies unsaved changes over
them. Secrets still live apart. Actions, providers, panels, statuses and
triggers share argument and timeout checks, with each kind keeping its
own limits. Status and trigger intervals share one parser.

The workspace only needs the plugin library details when it assembles
them for a panel. Objects depending on plugins.hpp fell from 54 to 32.
Using the same measurement as for presets, the output path plan header
also fell from 115 to 78 across the two commits since b6d4f5ee.

For a separate timing check, workspace_transport.cpp took a median
2.321 s to compile at b6d4f5ee and 2.207 s after these changes. Use the
build sample method below with that baseline. This file no longer needs
recompilation for an edit to the encoder preset or plugin header.

## Tagger preparation and cover review

The planning worker collects problems and identifies changed files in
one pass. Only changes to media sources allow an automatic reread with
drafts kept. A blocked sidecar, CUE sheet or destination keeps the full
problem list visible. The worker indexes cover folders once to check
moves, and builds row indexes only for path operations.

Both cover reviews pass display rows to the window. Cancelling releases
the reviewed plan, so a late approval cannot start that write. The
session tests cover mixed blockers, duplicate cover destinations, moves
and a late approval after cancellation.

## Tagger Apply results and retries

Tag writes and file moves now use one completion handler. The worker
collects problems, undo entries and paths to reread while it owns the
reviewed plan. Folder covers are still restored before their album moves
back. A retry copies only unfinished sources in reviewed order, including
their original revisions and fingerprints. A new Apply starts with its
own success flag even when an earlier write can still be undone.

The tagger test compares the retried source with its original plan and
checks the result of a separate failed write after a successful retry.
Across both tagger commits the main session file shrank from 3,995 to
3,285 lines. Counting the separate Apply file and all other changes,
the net reduction is 115 production lines.

A local dev-build sample compared the ready-plan cover checks and row
construction from fd22d92b with reviewPreparation. The synthetic move
had 1,200 tracks in 120 folders with one cover per folder, all moving
to new folders. The 120 display rows matched, as did refusal when a
track moved away from a cover destination. The median for the successful
case fell from 59.22 ms to 1.35 ms. The sample alternated the order of
six pairs and discarded the first pair. It excludes preparing the input,
file I/O, painting and the rest of Apply.

## Batched tag reads

The editor, ReplayGain, write planning and list refresh read metadata in the
same batches. Check the reply count and each raw path before using a revision.
Move each document into its row as the batch arrives, copying only for repeated
occurrences. Keep the engine alive for background list reads. Retire the
separate capture path used only by tests and exercise the real one with a FLAC
whose name contains a non-UTF-8 byte.

In a local debug build, a synthetic reader returned 12 text fields per file
for 24,000 distinct paths. Median peak process memory over three fresh runs
fell from 202 MiB at `b9d18e35` to 114 MiB. The sample checked revisions and
field values and excluded file I/O, network time and the Qt grid.

## Tagger selection refresh

Rereading files now takes a snapshot of the grid and passes only the changed
row numbers and paths to the worker. Copying all the tag documents and
rebuilding the selection happen there. The fields pane uses the same summary
calculation on open, selection changes and refresh.

Qt cleared the highlighted files on a write while the fields pane kept editing
the old selection. Restore whole rows and the current file after Apply and
Undo. A real FLAC listed twice exercises both rows after Apply and just the
second selected at Undo, then writes again. The test failed on the old reset
with no rows highlighted.

## Playlist refresh after a write

Index a batch of tags by raw path and update each playlist and its undo
history together. Include paths held only by removed rows when asking the
engine for tags. A stale visible CUE occurrence still blocks its whole file.
Other files in the batch can refresh. Metadata, ReplayGain and moves share
the code that updates rows, drops cached display values and tells the view
which ranges changed. Clear the affected covers together per playlist.

A local debug sample changed the titles of 1,200 consecutive tracks in a
24,000-row list. The median of five runs after warmup fell from 290.8 ms at
`2abd49d4` to 6.5 ms, including building the update index. The model sent one
change notification for those rows instead of 1,200. The sample checked
every row and excluded disk access, cover loading and drawing.

## Tag editor audio details

Group the selected rows by file once per selection. As each probe finishes,
add just that file's contribution and update the technical line. A file can
supply many CUE ranges or repeated tracks. A late reply still fills the cache
but only selected rows count. Closing the editor cancels the probe without
waiting for a reply. The limit warning clears on a smaller cached selection.

A local debug sample opened 8,000 rows sharing 200 files with in-memory
probe replies. Both versions ran 200 probes and reported 2:13:20. From
session start to the complete summary the median of five runs after warmup
fell from 1,054 ms at `3798514f` to 18.2 ms. This measures session work,
excluding disk, network and window rendering.

## Tag lookups and playlist columns

The desktop and engine now pick the first value directly from the winning
tag layer. A single native lookup collects only the requested spelling.
Logical and native field lists share the rules for preserving order and
merging equal layers. A local comparison of the five lookup methods matched
`d4bd7c08` over 10,000 generated documents with mixed spellings, empty values
and all six provenance levels.

The playlist uses the same columns and fallbacks when restoring a snapshot
and refreshing edited tags. Only restoration computes rating keys. Lists,
Find, playback and identification share the minutes display. The tag editor
and album headers still show hours for long durations.

With GCC at `-O2`, a 20-field document with four artist values took 31.4 ms
before and 16.2 ms after for 100,000 sets of six first-value lookups (title,
artist, album, album artist, date and track number). For 100,000 individual
native artist lookups the times were 94.6 ms and 4.58 ms. These are local
medians of five runs after warmup, with the document already in memory.

## Search and Quick Pick

Search and Quick Pick cancel superseded reads and close without waiting for
the engine. Workers own the catalogue and inputs. A cancellation before or
during connection skips the request and leaves the link usable. An engine
request already sent can finish in the background.

Current-tab Search takes the rows and their engine from one snapshot. Move
the result out of the worker and format only the lines the dialog shows.
Unsorted ALL already has its answer in the snapshot. A test opens 20,001
matches from 20,000 displayed rows on another engine and checks that sorted
ALL still evaluates its sort.

For 24,000 rows with 12 fields each, the median from first snapshot request
to results ready fell from 804 ms at `fc912997` to 58 ms. This local debug
sample used unsorted ALL for five runs after warmup and excluded the typing
delay and drawing the window.

## Artwork reads on close

Metadata and artwork callbacks now own the file-work connection they use.
The inventory and preview workers can finish after the editor closes.
Thumbnail decoding borrows the encoded bytes for the duration of the read.
Saves, exports and draft writes still finish before their owner goes away.

Leaving Artwork and returning to the same selection used to let a cancelled
reply count as current. A test held the engine reply during that switch and
saw one inventory read where two were needed. Check cancellation as well as
the selected files. The test now observes the replacement read and closes
the editor while that second read is still held. Engine tests read a FLAC
and its pictures after the original file tools have been destroyed.

## Interrupted tag writes

Recovery handles one record at a time. In-place writes and prepared copies
both report a rollback or a need for reconciliation only after the journal
accepts it. A failed journal write can be retried on the next start.

For an interrupted rollback, check the written file and the original before
moving either one. Compare a staged copy with the kept original byte for
byte. Tests with a real FLAC cover each rename boundary, an altered copy of
the right length, unexpected siblings, a dangling symlink and journal
failures. The old recovery could remove an unrelated file at the temporary
name or move it into the backup directory.

## Interrupted renames and copies

A rename and a prepared copy share journal transitions and the loop over
unfinished work. Each record returns one outcome. Keep the two recovery
entry points separate so a failure in one batch still lets the other run.

Recovery locks and verifies both files again at each copy stage. A test
changes the bytes while matching the source length, permissions and time.
Another puts a rename and a rewritten file on the same filesystem in one
journal. Cancelling leaves the work pending, and only the plain rename is
handled by rename recovery. A failed reconciliation update leaves the
journal and both paths available for retry.

## Catalogue and desktop build dependencies

The desktop passes catalogue handles to workers. The source now creates
the shared handle directly, so passing it on no longer requires including
the catalogue interface. Change notifications and artist image progress
have their own data definitions. The workspace header no longer pulls in
the headers for notifications, Last.fm, discovery or playlist sync.
Playlist sync gets its row reader once at construction. The test checks
that saving a playlist twice without changing its entries reads the rows
once. Playback reads them again. Scratch lists skip both reads.

On this Linux dev build, start with both executables up to date, touch one
header, then time `SCCACHE_RECACHE=1 nice -n 10 ninja -C build/dev -j12 melody melodyd`.
The compiler cache reported a forced recache for every compilation. The
catalogue baseline is `36bfb37e`. The Last.fm baseline includes the catalogue
changes, before trimming the workspace dependencies.

| Header | C++ compilations before | After | Elapsed before | After |
| --- | ---: | ---: | ---: | ---: |
| `engine/catalogue.hpp` | 89 | 37 | 44.38 s | 23.64 s |
| `bench/lastfm_service.hpp` | 45 | 6 | 23.02 s | 8.25 s |

These are single incremental builds, including linking. They measure edits
to these two interfaces. Clean builds and application speed were outside
this sample. The extra declarations and direct includes cost 36 lines.

## Up Next selection and queue edits

The Up Next panel owns its rows, selection, covers and toolbar. Selecting
tracks updates actions without asking the engine about playback or looking
up covers. The workspace sends edits before a following Next command.
It compares request IDs directly, and matches an incoming order to rows
already known here by ID. Two requests for the same file remain distinct.

The queue handles remove, move and drop as single undoable edits. It rejects
an edit from an older display even when the new queue has the same length.
Tests cover blocked moves, unchanged drops, stale selections, undo, Delete
with keyboard focus in either list and duplicate requests from another client.
A separate comparison against `2aedd960` checked every selection for zero
through twelve rows, each edit and every drop boundary, including one past
each end. All 139,260 cases agreed on the resulting order.

## Plugin triggers and status buttons

The workspace sends library events directly to its triggers. Each trigger
owns its interval, active program and queued follow-up. A status button owns
its refresh and only looks up the playing engine. It no longer needs to read
the playing row or copy the engine's music folders. A test blocks a real
program across settings reload, verifies both queued albums arrive together
and checks that disabling the plugin stops the next run and clears its queue.

## Plugin programs and provider fallback

Actions, panels, providers, triggers and status buttons start the same
program type. Each queued album action keeps the command and its input,
without copying every panel, provider and setting in the manifest. Each
process owns a single reply, consumed by completion or cleared on cancellation.
The plugin host tries providers in order for lyrics and discographies.
Tests cover the first match, running out of providers, closing the caller
between replies and cancelling both active and queued album actions.

## Playlist selections and drops

List views pass row numbers directly. Deferred copies and moves keep the
selected model indexes and cancel if a selected track disappears while a
dialog or the destination list opens. Tests cover reversed selection order,
row shifts and removal. Views find their live tab without an untyped pointer.
One scratch-list constructor sets the engine and initial state. Library
requests from menus and drops share the same path into Up Next. Track and
album rating menus use the same star actions and selection rules.

## Daemon startup and shutdown

The daemon binds listeners before accepting requests. Even if the catalogue
cannot open, a local client gets the database error and the engine removes
its socket on shutdown. A regression test exercises both requests and exit.
Streaming, guest playback and network listeners now own their resources.
The catalogue observer is ready before the first background writer. Jobs
join before the services they use are destroyed, and notification workers
finish while their listeners still exist.

## Shared client and engine code

Setup and Settings parse typed addresses in one place. Both plugin settings
views use the same icon widget. Word searches and structured searches keep
their own matching and ordering, then share result handling. Searches, plugin
links and dynamic playlists request cached rows through the same function.
MusicBrainz and AcoustID use the existing UUID parser.

The client, output agent and engine share one blocking socket writer for
protocol lines, HTTP and WebSocket frames. It handles partial writes and
retries interrupted calls. The agent now retries those interruptions too.
Tests cover binary payloads, a failed write and both kinds of empty search.

## Build sample

On this Linux machine, compile each file using its dev command from
build/dev/compile_commands.json, bypassing sccache and writing a temporary
object. Compare the source and include paths from an archive of 53d49e17
with the working tree, keeping the compiler, flags and Qt precompiled header
fixed. Alternate the order, discard the first pair and take the median of
the remaining three pairs.

| File | Baseline | After cleanup |
| --- | ---: | ---: |
| bench_transport.cpp | 3.709 s | 2.757 s |
| remote_catalogue.cpp | 2.895 s | 2.959 s |

The transport sample improved considerably. The remote catalogue remained
slightly slower to compile. Neither measurement predicts whole-build time
or playback performance.

## Assessment

The cleanup removed 9,769 production lines (4.8%). The most useful changes
gave recurring work one implementation and made it clearer who owns a
background operation and when it stops. A source scan still finds similar
code in separate interfaces and in steps of playback and file recovery.
Those steps have different failure and cleanup rules. Combining them just
to hit a line target would make those rules harder to check.

Keep the desktop on Qt and C++ and the engine in C++ for now. This work
provides a baseline for comparing future changes. It provides no direct
measurement of building or maintaining the same features in Go or Rust.
Revisit a port if a specific recurring cost warrants it. A useful trial
would implement one real feature through the existing protocol, checking
keyboard interaction, selection, cancellation and error handling and
measuring both incremental build time and the work of changing it again.
