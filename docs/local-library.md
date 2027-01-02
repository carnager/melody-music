# The music library

Each engine has a library: an index of the folders you chose for it. The
sidebar's **Library** shows the library of one engine, the one chosen under
**Workspace › Library engine** -- this computer's or another; Search and
auto queues work on the same one.

Press **Refresh** to scan for changes. Starting the app, searching, or opening
results uses the existing index and does not start a scan.

## Using the library

1. Select a list, then choose **Library** in the sidebar.
2. Open **Folders…**, add one or more music folders, then press **Refresh** to
   scan them in the background. The footer shows progress; **Stop** cancels the scan.
3. Click an artist to browse albums, and an album to browse files. Enter toggles
   branches; on a track it appends the selection to the current list.
4. Type in the search field to see separate **Albums** and **Tracks** results.
   Album matches use artist/album text; track matches also use titles. Each
   search word must match, ignoring Unicode letter case. Punctuation is literal.

Artist rows show the number of albums on the second line. The counts load in
the background, before you expand an artist.

Drag artists, albums, or tracks into a list's contents to copy them
at the insertion marker. Ctrl/Shift selects multiple entries. Right-click
offers **Append to current list**, **Insert next in current list**,
**Replace list and play**, **Open in new tab**, and branch **Expand/Collapse**.
The row under the mouse has buttons for the first three and for **Add to Up
Next**. **Settings › General › Library buttons** chooses which of the menu's
commands have one -- none, if you like -- and how large they are.
Insert next follows the playing row in that list, otherwise the selected row or
the beginning of an unselected list.

Right-click a track and choose **Locate › Artist** or **Locate › Album** to
open its indexed entry in the Library sidebar. The same two commands are in
**Edit** and so in the command palette, where they act on the open list's
current track. Navigation uses the exact file
path and album identity, clears the current search, and loads additional tree
pages when needed. It does not scan folders or change the track list. Files not
in the index show a message explaining how to add their folder.

Tracks show their tagged numbers, such as **03. Title**; tracks without a number
keep their title without a numeric prefix. Album rows show embedded covers or
fall back to sibling `cover`, `folder`, or `front` JPEG/PNG files. Covers load
one at a time for visible albums and keep the record placeholder when absent.
No network lookup or library scan is triggered. Press **Refresh** after changing
folder images outside Melody; in-app operation notifications refresh cached
covers automatically.

Children and search results arrive in pages of 200; **Show more…** loads the
next page. Opening an artist or album resolves its complete available selection,
not only its currently visible children. Up to 1,000 entries may be selected;
requests resolving more than 100,000 file references are rejected. Overlapping
artist/album/track selections insert each path once. Unavailable entries remain visible, and
partially available selections report skipped files.

The folder list reports disconnected folders and how many tracks each holds.
Removing a folder asks first, saying how many tracks leave the library, and
forgets its index entries without changing files, queues, or working lists;
ratings and when each track was added are kept, so a folder added back and
scanned brings its albums back where they were among the newest. Overlapping
folders are rejected; add their common parent or separate non-overlapping roots.

## Searching by tags and audio properties

Enable **Query** beside the library search field to use a structured filter.
For example:

| Find | Query |
| --- | --- |
| 24-bit files | `bitspersample EQUAL 24` |
| Files missing album ReplayGain | `REPLAYGAIN_ALBUM_GAIN MISSING` |
| Lossy files | `codec IS lossy` |
| Lossless files | `codec IS lossless` |
| Everything, sorted by codec, albums whole | `ALL SORT BY $info(codec)\|%albumartist%\|%album%\|$num(%discnumber%,2)\|$num(%tracknumber%,3)` |
| Files above 48 kHz | `samplerate GREATER 48000` |
| FLAC files without an album tag | `codec IS flac AND album MISSING` |

Keywords such as `EQUAL`, `MISSING`, and `AND` must be uppercase. Technical
values come from the last scan. If a query reports an incomplete index,
press **Refresh**, wait for it to finish, then run the query again.

Press **Enter** in the sidebar search to keep its results in a tab. The
tab uses cached metadata; cover images load separately. Right-click a result
and choose **Edit tags…** or **ReplayGain…** when you want to work on the files.
Those operations read the files they need before preparing changes.

The [query reference](query-language.md) describes all operators and limits.

## Saved searches

**Browse presets** in the Search window offers grouped starting points for years,
decades, artists, genres, ratings, listening, audio properties and missing tags.
Parameterized presets ask for a value and fill the editable Query field. They
work on every engine's library.
Choosing a built-in does not update a saved search. Use **Save as…** to keep your
own version. Missing ReplayGain presets check cached tags, not sidecar analysis.

Open **Workspace → Search…** (**Ctrl+Shift+F**), enter a word search or enable
**Query** for a `tkq-1` expression, choose **Library** or **Current tab**,
and press **Save as…**. Selecting its name in **Saved searches…** restores the
query, mode, and scope and evaluates it again. Current tab means the tab
active at that moment. Library queries use the cached index without scanning.

**List layout** chooses the layout that a new tab of the
results opens in. It is saved with the search, so each saved search can have its
own; **As new lists** uses the layout new lists start in. The presets about
codecs open in the Codecs layout. To give a preset
another layout, choose one and press **Save as…**.

Change the query or the layout and press **Update** to replace the selected definition;
**Rename…** changes its name and **Delete…** removes it. Names must be unique.
A search can be saved even when it has no results. **Open results in tab**
creates a snapshot; these tabs do not update automatically. Database-search tabs
use cached tags and technicals directly, without rereading every audio file. The same applies to Enter in the sidebar search. Automatically
updating playlists are not implemented yet.

## Indexing and consistency

The library is the engine's: roots and file records in its `lists.sqlite`.
Paths remain raw BLOBs and are escaped losslessly for presentation. The index
is a cache of file metadata; it does not become the authority for tags.

A scan walks and commits on one thread while a bounded worker pool
(half the cores, two to eight) prepares changed files in parallel —
probe, metadata read, tag and technical extraction; a
separate worker serves queries and folder configuration. The scan
compares size and modification time -- not device or inode, which a share
mounted again or sshfs changes -- prepares only changed files, and verifies the revision again under a short per-file database
write transaction; commits may land in any order. The library
connection uses WAL with synchronous=NORMAL. The database is a cache;
Refresh can rebuild metadata lost after a power failure.
Only plausible audio extensions are probed; directory and file symlinks are
skipped, and so are hidden files and folders below a library folder -- a sync
tool's fragments, macOS's `._` files, a trash. Scans stop after one million visited entries and report incompleteness.
Cancellation retains previously indexed entries; an incomplete traversal
retains every entry whose file is there, and removes those confirmed missing.

Track and album ratings live in the `local_ratings` table, an integer 0-10
keyed by sha256 hashes of tags, and each track row carries its precomputed
track and album hash so queries join stored ratings into track rows and album
aggregates. Because identity follows tags rather than paths, ratings survive
rescans, renames and moves without relocation bookkeeping. When the library
stores a file again -- after Melody's own write or a rescan of another
program's edit -- and its identity fields changed, the track's and the album's
ratings move to the new identity unless it has its own; the old identity keeps
them while another file still has it. Rate a track or album from its tree
context menu, or from a list row's **Rate** menu; the optional Rating column
shows stars. Writing ratings into the files is opt-in in Settings.

Covers come from the engine through the window's one cover loader, the same
one the lists use, which caches thumbnails and missing-image results. Reads are
cancelled on view changes. Images are not stored in SQLite.

A scan removes confirmed missing files from the index, so deleted albums
disappear even inside an online network mount -- also when some
other file could not be read. Cleanup requires an absent path and an
existing parent directory on the recorded filesystem, or on the one the scan
saw that filesystem's other files move to -- a share mounted again under
another device number; uncertain paths retain unavailable entries.
An inaccessible root marks its cached files unavailable without deleting them;
later reconnection restores them after an explicit refresh. Scans run only when
you press **Refresh**;
startup displays cached entries, and adding folders or completing operations
does not start a scan. External changes, newly converted files, and reconnected
folders appear after the next Refresh. Only changed files normally need
metadata probing. A file whose fields could not be indexed completely makes
full-field queries report an incomplete index until a Refresh succeeds.
Refreshing the view preserves expanded and selected entries.

Metadata and relocation commits update matching index entries in the same
transaction as persisted list/cache changes. A move between indexed roots
changes ownership; a move outside all roots removes the index entry. Failed
transactions and recovery follow the operation journal.
These committed changes reload the displayed index without scanning files.

MusicBrainz release IDs identify albums when present. Otherwise album artist,
album title, and parent directory identify an album. Tree labels are evaluated
by the engine using shipped `tkfmt-1` expressions.

## Library views

The dropdown above the search chooses how the library is grouped. **Artist ›
Album** is the usual tree, and **Recently added** lists albums newest first.
**Folders** browses the library's folders from its roots down, as the
engine indexed them, whichever machine it is on. A folder that
holds one album and no folders shows as that album.
The other views group by tag: **Genre › Artist › Album**, **Year › Album**,
**Decade › Artist › Album** and **Album**. A track with several genres
appears under each of them. Tracks with no value for a level are grouped
under **Unknown**, at the end.

Choose **Edit views…** (the pencil beside the dropdown) to make your own. A
view is a list of levels, and each level is a
[`tkfmt-1`](title-formatting.md) expression:

- `%label%` › `%albumartist%` › `%album%` groups by record label.
- `$each(composer)` › `%album%` puts a track under each of its composers.
- `$if(%rating%,%rating%,Unrated)` › `%album%` groups by rating.

**Sort by** orders a level by another expression, so `%album%` sorted by
`%date%` lists albums in release order. **Reverse** turns the order around.
Without a sort expression, a level is sorted by its labels, ignoring case
and with numbers in numeric order. The preview shows the library grouped by
the view as you edit it. Every shipped view is listed, Artist › Album
included, with the levels it groups by, so you can copy one and change it.
For example, copy Artist › Album and make its album level
`$if(%date%,$left(%date%,4) – ,)%album%` to show each album's year. Folders
has no levels, so it can't be copied. Parentheses and commas are part of
the expression syntax, so escape them to show them as text:
`%album%$if(%date%, \(%date%\),)` shows "Album (1999)", and just "Album"
when there is no date. The shipped views themselves can't be
changed.

With **Query** on, the query narrows the view before it is grouped. A word
search shows its results as usual. An album row in a view stands for what
the view shows of it, so adding "One" under Jazz adds only its jazz tracks.
**Go to album** and **Go to artist** return to the Artist › Album tree.

The engine groups the library, so a view works the same on every engine.
It keeps the result until the library or its ratings change, so opening a
row is immediate after the first grouping.

## Current limits

The index catalogs physical audio files. Search-result tabs retain those physical
file rows without probing or chapter/subsong expansion. Expansion still happens
when a file is opened into a list; CUE, chapter and subsong titles are not
indexed as tracks of their own. Structured `tkq-1` filters evaluate over the
field table and technical columns and require complete field evidence.
Autoplaylists and an album-cover grid remain future work.
Album cover thumbnails are available in the current tree and search results.

Device checks protect against an unmounted volume exposing a mountpoint on a
different filesystem; they cannot distinguish same-device bind-mount substitutions.

## Verification

The `local-library` tests use real FLAC files to check indexing, query results,
raw filenames, refresh, cancellation, offline folders, deletion cleanup, and
metadata/path updates. They also cover album counts, cached search tabs,
artwork, and navigation through paged results. The related window tests (`window-*`)
and `queue-table-view` suites check the workspace behavior.

These tests do not establish scan-time budgets for large collections or slow
network mounts.

### Managing indexed folders

Use **Settings → Engines**, or the sidebar’s **Folders…** shortcut, to add or
remove indexed folders and see their scan/availability status. Changes save
immediately; removing a folder asks first and leaves its files untouched. Only **Refresh** in
the Library sidebar starts a filesystem scan. These folders are separate from
Folders-browser bookmarks.
