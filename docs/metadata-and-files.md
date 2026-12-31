# Metadata, tagging, artwork, and file operations

The tag editor, artwork, MusicBrainz, tagging scripts, and renaming and moving
files. ReplayGain has its own document, [replaygain.md](replaygain.md); the
script language is in [tagging-scripts.md](tagging-scripts.md). The rules that
keep files safe are listed in [decisions.md](decisions.md) under "Files:
writing and undo" and "Tags and ratings"; this document says how they show up.

All of this is done by the engine that holds the files. The window reads tags
through it, builds the draft and the plan, and hands the plan over; the engine
checks it again, writes, journals, and follows the change in its library, its
lists and what it is playing. Nothing here differs between this computer's
engine and one elsewhere.

## The tag editor

**Edit tags…** (Edit menu, a track's context menu, **Alt+Return**) opens a
window titled **Edit tags · N tracks** over the selected rows. It is a window,
not a tab: it holds staged, unwritten work, and several can be open over
different selections.

The window is a vertical split: the file list above, the fields below with
**Field**, **Original** and **Draft** columns. The file list shows each full
path; bytes that are not valid UTF-8 and control characters are shown escaped,
and the raw path is what every operation uses. Each file has a checkbox
(click it or press Space) that sets the scope of new edits; ordinary
selection with Shift and Ctrl works as in any list. Unchecking a file does not
unstage what was already staged on it: Apply writes every staged change.

With one file in scope the rows show its values; with several they show a
value common to all, or that the field is mixed, partly present, or missing.
A multi-valued field stays an ordered list of values throughout -- never
joined to text and split again, because the separator may be part of a value.

Editing:

- Type into **Draft** to set one value across the scope.
- **Edit values…** (**Ctrl+Enter**) edits the exact ordered list: one row per
  value; order, duplicates and separator characters are kept.
- **Add field…** (**Insert**) takes any name. Completion offers names present
  in the selection, recently added ones, and the conventional and MusicBrainz
  names, matching while ignoring separators; any other name is still valid.
- **Remove field** (**Delete**) stages removal, which is not the same as an
  empty value. **Ctrl+Backspace** reverts the selected fields.
- **Undo** (**Ctrl+Z**), **Redo** (**Ctrl+Shift+Z**) and **Discard drafts**
  work on the draft only; nothing is written before Apply.

The grid marks changes on the changed text only: an added field in green, a
changed value in orange, a removed field struck through in red.

**Filter fields…** matches display or canonical field names, **Changed fields
only** shows fields with staged edits, **Show files** hides the file list for
room, and a **field set** (saved from the selected or visible fields) shows only
its fields in its order. All of these are presentation: Apply writes hidden
edits too. Adding a field reveals it.

**Suggest** fills a missing album artist when every file of an album group
agrees on one, and total tracks when the group's track numbers run exactly
1..N. Like every provider, it only stages a draft edit.

Closing the window with a draft asks first.

## Reviewing fields and identifying untagged albums

**Identify…** looks the selection up on MusicBrainz. It needs no MusicBrainz
tags: a search by the artist and album typed in works for untagged files, and
**Fingerprint files** identifies them by audio through AcoustID. A release's
or release group's link or id typed in the search is looked up directly, and
files already tagged with a release start on it. Each version of a release is
its own candidate. Where the engine has a Discogs token, Discogs is asked
after MusicBrainz and its releases are listed after; nothing waits for it.

A MusicBrainz server of your own, set under Settings › Metadata services, is
asked instead of musicbrainz.org -- without the pause of a second between
requests, and with nothing kept, as it is as quick as the cache. The engine
asks it, so its address has to be right from the engine's computer.

A selection holding several albums is identified one album at a time
(**Previous**/**Next**, **Alt+Page Up/Down**); the albums ahead are looked up
in the background, on MusicBrainz first; those it does not have are then asked
of Discogs. **Skip** leaves an album as it is. **Apply N albums**
stages every album with a chosen version into the draft -- one undoable edit
each -- and nothing is written until the editor's Apply.

The CDs of a box are often tagged as albums of their own. **Identify all as one
album** looks them up as one release, and each goes on the disc its titles and
lengths fit; for some of them only, select those in the list first. The lookups
under way need not finish. Where the CDs share no title, the folder they are in
names the search, as `Artist - Album - Year`. **Split into its albums** takes
them apart again.

Choosing a version opens the pairing: the files on the left, the release's
tracks on the right in album order, each file beside the track it gets. The
suggested pairing is computed off the UI thread from titles, numbers and
lengths and is coloured by fit (fits, worth a look, likely wrong); a file whose
length is far from its track's says so. Files without disc numbers go on the
disc of a set their titles and lengths fit, not disc 1 by their track numbers
alone. To change it:

- **Move file up/down** (**Alt+Up/Down**) swaps a file with its neighbour;
  a picked-up file can be clicked onto another track, or dropped on a gap.
- **Leave unmatched** (**U**) takes a file off its track; it gets no tags.
- **Match by filename** pairs in natural filename order; **Reset file order**
  goes back to the selection's order.
- For a set with several discs, **Take the files of disc N** moves a disc's
  files onto another disc's tracks.

**Stage matches** stages the shown pairing. Review it: a suggestion for
untagged files is a guess.

Lookups go through the engine, which asks only its fixed list of metadata
hosts over HTTPS with Melody's own User-Agent, and retries a throttled request
at most twice, waiting as long as the service asks.

## Apply

The editor's **Apply** runs the actions checked in its popover, in this order:

1. **Convert**, with an encoder preset from the Convert window: the engine
   converts each track into a temporary folder, and the rest of Apply,
   staged covers included, is done to what was made. That goes beside its
   source, which is kept, or where **Move files** puts it. If Apply is refused,
   fix what it lists and apply again; closing the editor instead throws the
   converted files away.

   Where the tracks are a CUE sheet's, this is **Split into one file per
   track**: they share one file until then, and cannot be tagged one by one,
   renamed or moved. It is on unless you turn it off, and makes FLAC, which
   keeps the sound exactly, unless you choose another preset; both are
   remembered apart from Convert's. Where the file is lossy it is off until
   you turn it on: a FLAC of it is only bigger, and another lossy file worse.
   The sheet and its file stay as they are, beside the new ones. Subsongs, and
   a selection that also holds whole files, have Convert.
2. **Save tags**: the draft, as the grid shows it.
3. **Rename files** with a naming layout, **Move files** to a move destination
   of the engine holding the files.
4. **ReplayGain**, with its grouping and **Skip existing**; see
   [replaygain.md](replaygain.md).

Apply first builds one plan of everything, against tags and paths read fresh
from the files. If anything in it is blocked -- a file changed since it was
read, a format that cannot be written, a target that exists -- nothing is
written, and a feedback window lists only the files at fault. A ready plan runs
at once, with progress and **Stop** in the footer. **Stop** lets the files in
progress reach a safe point and admits no more.

Files are written one by one; a batch is not one transaction. Files written
before a failure or a stop stay written, and the feedback window lists what
failed or was never started. **Retry failed / stopped files** retries only the
unfinished tag writes with the same plan; files that changed meanwhile stay
blocked. Only unsaved covers remain pending. The editor stays open for undo
after a successful Apply. If you close it while Apply is saving covers, it
waits for the save to finish.

With **Save tags** off, Rename and Move use the tags in the files, not the
unsaved edits, and scripts do not feed the path.

**Undo write** puts the files back as they were before the last write: tags,
covers, renames and moves. It is offered while the editor is open; the copies
it needs are let go of when it closes, and nothing else keeps any. Where each
engine keeps them (its own folder, a folder on its machine, or beside each
file) is under Settings › File operations › Undo. Undo is refused for a file
that is no longer what was written.

## Tagging scripts

A script is an ordered list of steps, each seeing the result of the ones before
it: set, add, copy, remove, transform, split and join values, number tracks,
capture fields from a filename or another field, keep or delete lists of
fields, convert another player's rating. The steps and their text form are in
[tagging-scripts.md](tagging-scripts.md).

Scripts are Melody's presets, kept in `presets.sqlite`. In the editor's
popover, checked scripts are staged as coloured draft edits when the files load
and when suggestions arrive, so Apply writes exactly what the grid shows and
runs nothing hidden; the status line offers to undo them. The script editor
(**Open script editor…**) builds a script on **Steps** or as text on **Raw
script**; both edit one script. Its preview updates as you edit and nothing
reaches the draft until **Add to draft**.

**Paste script…** turns a small Picard-style cleanup subset (`$set`, `$unset`,
`$delete`, `$if`, `$left` and plain field references) into steps; the pasted
source is neither stored nor run, and anything outside the subset is an error
with its position. `$unset` means removing the field. **Import…** and
**Export…** read and write a script as versioned JSON (`*.tbtags.json`); an
imported script is unsaved until you save it.

Capture patterns are `tkcapture-1`, not title formatting: `%field%` captures a
value, a repeated field adds values, `%%` captures and discards, a backslash
quotes the next character. The pattern must match the whole input; an
ambiguous or failed match blocks the preview rather than guessing. Filename
capture drops the extension and takes one parent folder per `/` in the
pattern.

## How tags are held

A file's tags are read into a `MetadataDocument`
(`src/metadata/include/trackknife/metadata/document.hpp`): ordered fields, each
with ordered values, its exact native identity and its provenance (embedded,
stream, segment, sidecar, annotation, cached), plus pictures and what the
reader could not interpret. Technical properties -- codec, length, rate,
channels, bit depth, bitrate -- are read-only and are not tags.

A field gets a semantic name only from a format's explicit mapping table;
everything else keeps its native name, case-folded, with separators and
punctuation intact. So `ALBUMARTIST` is album artist and `ALBUM ARTIST` is a
separate field, and an ID3 `TXXX` frame never becomes `TPE2` because its
description looks similar. A logical edit touches only the native fields mapped
to it; an edit of a native field touches only that exact name. The FLAC/Vorbis
table is `src/metadata/src/flac_mapping.cpp`.

The one pairing: `TOTALTRACKS`/`TRACKTOTAL` and `TOTALDISCS`/`DISCTOTAL` are
one field each. Reading, the primary spelling wins when a file has both;
writing, both spellings are written where the format has both, and removing
deletes both.

Empty values are dropped from a file being written, and the plan shows it.
Names that are not valid keys, invalid UTF-8 and values a format cannot
represent are refused, not sanitised.

The first rows of the tag grid are only shown; a write's baseline is always the
file's own tags, read fresh, because the library index does not keep native
names.

## Formats that can be written

| Format | Tags | Covers |
|---|---|---|
| FLAC | Vorbis comments | picture blocks |
| MP3 | ID3v2 | `APIC` |
| MP4 / M4A | atoms, freeform `----` items | `covr` |
| Ogg Vorbis, Opus | Vorbis comments | `METADATA_BLOCK_PICTURE` |
| WavPack | APEv2 | -- |

Every other format is read only. A writer must prove, for every write, that it
kept what it did not change: the audio, the tags and pictures not touched, and
the format's other data compared in its own way (FLAC blocks, Ogg packets, MP4
chunk offsets, trailing ID3v1 and APEv2 tags). Without that proof a format is
not writable. MP4 freeform names with a colon of their own (`AB:GENRE`) are
written by Melody itself, because TagLib alone would lose them. Ogg covers are
written only when every cover already in the file can be read back.

FLAC, MP3 and MP4 tags are written in place when the new tags fit the existing
padding: the replaced bytes lie outside the audio and are saved and journaled
first. Everything else is written as a new copy beside the file.

## Artwork

The field pane shows the front cover of the files in scope. Drop or paste an
image on it, use **Fetch cover**, or choose a file from its menu, to stage a new
front cover; **Cover settings…** opens Settings › Covers.

The **Artwork** tab, under the same file list, shows every cover: embedded
ones and the folder images beside the files (`cover`, `folder`, `Folder`,
`front` as JPEG or PNG), each with a thumbnail, role, size and where it is.
Equal images in several files are one row. Actions:

- **Add image…** adds a PNG or JPEG to every selected writable file.
- **Replace…** and **Remove** act on selected embedded covers; removing never
  deletes an image file.
- **Copy to Selection** adds the selected cover to the other selected files.
- **Fetch cover…** takes a front cover from the Cover Art Archive, then, if
  Settings › Covers allows it, from the Bandcamp page MusicBrainz links to the
  release. Bandcamp is never searched: a wrong cover is worse than none.
  Fetching a front replaces every front in the file and keeps other roles.
- **Export…** writes the selected images into a folder, never over a file that
  exists.

The pending list shows **Before** and **After** for each change; **Undo
selected** drops entries, **Discard changes** drops all. Covers are written by
the same Apply as tags, one prepared file each with one undo; Save tags off
writes the covers alone. Apply becomes available once Identify has finished
fetching covers for all the albums.

Settings › Covers chooses embedding, a folder image (`cover.jpg` by default),
or both, and a longest-edge limit for each. A new cover over its limit is
scaled down from the original to JPEG, or PNG when it has transparency; one
within its limit is written as it is. Covers already in the files are left
alone. A folder image is planned like a file: its destination and whether it
creates or replaces are in the plan, the image it replaces is kept for undo,
and two different images for one folder are refused.

## Renaming and moving

A **naming layout** is a pair of `tkfmt-1` expressions, one for the folder and
one for the file name, and a naming policy; layouts are Melody's presets.
Rename changes only the file name in its folder; Move puts the files below a
**move destination** -- a folder on the engine holding them, kept per engine --
by the folder expression, keeping each file's name; both together use both.
The extension is the file's own. **Manage naming layouts…** shows a live
preview of each selected track's resulting path.

The naming policies are versioned, because changing one would rename libraries:

- `linux-v1`: `/` in the folder expression makes folders; `/` in a generated
  name and NUL become `_`; an empty or `.` component becomes `_`, `..` becomes
  `__`. No Unicode normalisation, transliteration or trimming.
- `portable-v1`: also replaces ASCII controls, characters Windows forbids,
  trailing dots and spaces, and reserved device names.

The plan shows the raw and sanitised result side by side. Before anything
moves, the engine checks every path component from `/` without following
symlinks, and refuses: two files to one target, a target that exists, a
symlinked or hard-linked source, a source that changed, a component or path
too long for the target filesystem, and an unusable parent. Missing folders
are listed and made only during the write.

A move never replaces a file. On one filesystem it is a no-replace rename. To
another, the file is copied beside its target, compared byte for byte with the
source, published by a no-replace rename, the library and lists follow it, and
only then is the source removed. When the tags change too, the new file is
prepared and verified directly at its destination rather than written in place
and then moved.

A track's own files -- its `.tkmeta` sidecar and its `.lrc` lyrics -- go with
it on every rename and move, named as it is. Where every audio file of a folder
goes to one other folder, the folder's images, CUE sheets, playlists, logs
(`.log`, `.nfo`, `.accurip`) and checksums (`.md5`, `.sfv`, `.ffp`) go with
them, planned and checked like the audio; anything else stays. A CUE sheet
naming a renamed file has its `FILE` lines rewritten and every other byte kept.
Save folder covers before moving files away from them.

### Empty folders

A folder a move leaves empty is removed; one that holds anything stays. What
file managers write (`Thumbs.db`, `.DS_Store`, `desktop.ini`) does not count,
and goes with the folder. How far up this goes is a **top folder**: it is never
removed itself, and every folder emptied below it is. A folder is one when it

- holds a file named `.nodelete`, or
- is a music folder of the library or a move destination, unless it is the home
  folder or above it.

The nearest one counts. Below none, only the folder the files were in goes. To
keep a download folder and have it cleaned up, put a mark in it once:

```
touch ~/Downloads/Music/.nodelete
```

Melody only reads the mark; it never makes or deletes one. **Empty folders**,
below **Move files** in the Apply actions, says what will happen to the folders
of the files being edited. Undo makes the removed folders again.

After a move the engine's library, lists, history and playback follow the new
path; playback does not stop, and the queue and Up Next follow. Other engines
whose lists hold the file are told (`list.relocate`). A CUE track, a chapter or
a subsong shares its file with others: the file moves once and every reference
follows. Splitting a CUE track into a file of its own is conversion, not a
move.

## How a write is made safe

For each physical file:

1. Lock it; no two writes hold one file at a time, however many logical tracks
   point at it.
2. Check it is the file the plan was made from (path, size, time). A file that
   changed is refused, never merged or overwritten.
3. Write the journal record durably before anything changes.
4. Prepare a copy beside the file (or the in-place ranges), with owner, mode,
   times and extended attributes kept where the filesystem allows. A refused
   owner or mode is not a failure.
5. Read the prepared file back: every planned field, and the preservation
   proof for everything not changed.
6. Publish it by rename, keep the replaced file for undo, and update the
   library and lists in one transaction.

A failure before publication restores the original. On its next start the
engine finishes or rolls back an interrupted write when the evidence is
unambiguous; otherwise it keeps everything and marks the record
`needs_reconciliation`. It never guesses and never deletes what it does not
recognise. Recovery that succeeds is silent; an operation it could not settle
is shown once in the window's feedback window.

Undo copies and the `.trackknife-` prepared and retained files carry that name
on purpose: renaming them would break recovery.

## Sidecars

The one sidecar is `<file>.tkmeta`, versioned strict JSON for ReplayGain
results a format cannot embed ([replaygain.md](replaygain.md)). It is matched to
its file by size and time, so it survives a copy, and a stale one is ignored.
CUE tracks keep their gain in the sheet as `REM REPLAYGAIN_*` lines. There is
no general sidecar for tags or covers.

## Tests

Each writable format has round trips over real files asserting that:

- the intended fields changed and multiple values survived;
- unknown frames, atoms and blocks survived;
- the audio is byte-identical after a tag-only write;
- covers and ReplayGain not targeted survived;
- invalid encodings and malformed but readable files fail safely;
- cancellation and injected failures leave the original or a recoverable
  journal;
- a file changed from outside is detected;
- a file shared by several CUE tracks is written once.
