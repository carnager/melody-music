# Workspace, views and performance

The window: its layout, the lists as tabs, how a track list is drawn, the
keys, and the performance rules every part of it keeps. The library panel and
its searches are in [local-library.md](local-library.md), Up Next in
[up-next.md](up-next.md), side panels from plugins in [plugins.md](plugins.md).

Melody should be usable at once: nobody designs an interface, installs panels
or learns title formatting before they can browse, queue and play. Views and
expressions are there for those who want them; a customisable part is never an
excuse for a weak default.

## The window

```text
+---------------------------------------------------------------------+
| controls | cover | title / artist -- album | rating  output  Up Next |
| elapsed  ================= seek =================   volume  Panels   |
+----------------------+----------------------------------------------+
| Library | Playlists  | engines | list tabs of the one chosen        |
| search               |                                              |
| tree / results       | the current list                             |
|                      +----------------------------------------------+
|                      | Up Next (when shown)                         |
+----------------------+----------------------------------------------+
| messages, selection         Repeat Random Album shuffle Single      |
|                             Consume  RG: mode                        |
+---------------------------------------------------------------------+
```

- One layout, no layout editor. The sources are on the left, the lists on
  the right, and the divider stays where it was left. Up Next is a section
  under the lists, its height kept.
- The sources are a tab bar, **Library | Playlists**: the library of the
  engine chosen as the library, and that engine's playlists. Below them,
  under a heading that folds, are the playlists of every other engine that has
  some, this computer's among them. Choosing a playlist opens it in a tab, or
  shows the tab it is open in; dropping library rows or files on one adds them
  to that tab; its menu opens, renames and deletes.
- Files from this computer come in through File › Open files… and Open
  folder…, dropped from a file manager, or on the command line. They become
  rows through this computer's engine (`files.open`); there is no folder
  browser.
- The side panels -- Lyrics, a plugin's -- are docks. Open together on one
  side they share it as tabs, keeping the last active panel in front across
  restarts; **Panels** in the header (`Ctrl+Shift+L`) hides or brings them all.
- The header holds the transport, the cover, artist and title over album and
  date, the rating of what plays, a wide seek line, volume and mute, the
  output, and the Up Next button with its count.
- The status bar shows transient messages and the current selection on the
  left, and the playback modes on the right: Repeat, Random, Album shuffle,
  Single and Consume as one-click buttons (Single and Consume cycle, the
  tooltip saying what comes next), and ReplayGain as `RG: mode` with a popup,
  because it is changed less often. They act on the engine that plays.
- A failure that needs no answer is a status-bar message that goes by itself.
  It never replaces the title, the selection or another lasting piece of
  information.
- Right-click an artist photo in **About** to choose a file from this
  computer or paste a direct HTTP or HTTPS image link (up to 16 MiB).
  If there's no photo, click **Set artist image…**. The playing engine
  keeps a JPEG copy up to 2048 pixels on its longest side, separate from
  library files and the download cache. The choice applies to that artist
  name across the engine's library. **Use automatic image** removes the
  copy and restores the usual lookup.
- An artist's row in the library shows a circular artist photo when the engine
  has one locally (`<Artist>/artist.*`, `.melody/artists/`) or in its cache,
  falling back to the artist's initials on a quiet grey circle -- or with
  **Settings › General › Colour the artists' initials in the library** on a
  circle of the name's own colour, as a list draws an album without a cover.
  The engine fetches missing photos by itself, with every window closed too:
  once it is up, and when the library has new artists. The library's status
  line shows how far it is. An artist no service has a photo of is asked about
  again after a week, and after an hour when a service did not answer. It asks
  MusicBrainz, fanart.tv, Discogs and Wikipedia for the artists by name;
  **Settings › Covers › Fetch missing artist images** turns it off. **Fetch
  artist image** in an artist's context menu asks at once.

## Lists as tabs

Tabs are working surfaces, as in foobar2000, not a way to switch screens. What
is in one is a copy: [a playlist](playback-library-conversion.md#lists) is
written only by saving, and a closed tab is gone.

- The tab bar shows the tabs of one engine at a time. With more than one
  engine, a symbol for each stands before the tabs -- a server, or a screen for
  **This computer** and its own files -- and its tooltip names it. Clicking one
  shows that engine's tabs, at the one last looked at. A dot on a symbol says
  that one of the tabs not shown is playing. Anything that goes to a tab, such
  as **Jump to playing**, shows its engine's tabs too. A new tab goes at the
  end of its engine's, and dragging moves a tab among them.
- Every engine always has a tab, as its tracks go into no other engine's.
  Closing its last one opens an empty **Untitled** in its place, and **Now
  playing** takes the place of an **Untitled** nothing was put into.
- Files of this computer dropped on another engine's list go into a new list
  named after their folder.
- New, rename, pin, duplicate, save, save as and close, from the menus, the tab's own
  menu or the keyboard. Open tabs, their order, duplicates and view state come
  back after a restart. This window keeps the order, pins, view settings
  and a recovery cache.
- Files the tagger moved into the library of another engine leave this
  computer's tabs when the tagger closes, as they are not here any more. A
  playlist keeps them, greyed.
- Closing the playlist that is playing or paused asks first, then stops
  playback and empties the engine's queue.
- A tab of another window or client that is open here because it plays is only
  closed here.
- Edit › Sort list (by a shipped key or a custom expression), Reverse list,
  Shuffle albums, Remove duplicate entries, Remove selected.
- Tag editing, ReplayGain, Identify and Convert take the selected rows, or the
  whole tab where the action says so.
- Copy and move between tabs by menu (**Copy to list › New tab…**, **Move to
  list › New tab…**, with a name), clipboard or drag. Dragging moves; holding
  `Ctrl` copies. Dropping on empty tab-bar space makes a new **Selection** tab
  at once; dropping on a tab appends there. These move list entries, never
  files.
- Clicking an album's header selects the tracks under it. `Home` and `End`
  select the first and last row; with `Shift` they extend from the anchor, as
  `Shift`+arrow does, and plain navigation starts a new selection.
- The playing row has a quiet tint and outline; the selection keeps the
  stronger system highlight.

### Undo of list edits

Removing and rearranging rows can be undone: Edit and the row menu, or with
the list focused `Ctrl+Z`, and `Ctrl+Shift+Z` or `Ctrl+Y` to redo. Restored
rows are selected and show any tag changes Melody saved while they were
out of the list. Undoing never restarts playback. History is per tab
and session, at most 100 edits and 64 MiB; older edits are dropped beyond
that. A change the history cannot replay safely -- a removed file's revision
changed, a removed logical track needs fresh metadata -- clears it, and the
status bar says why. The search field and the tag editor have their own undo.

### Find in the current list

`Ctrl+F` opens a find bar over the list. Next and Previous (`Enter` and
`Shift+Enter`, `F3` and `Shift+F3`) select the matches in turn from the
current row, wrapping around; `Escape` closes it. Changing tab points it at
the new list. It matches every value a row carries, its length, its format
and its path, in one cancellable, bounded pass off the UI thread; moving the
selection abandons a running search. It never filters rows, changes playback
or edits the list.

### Following playback

- **Workspace › Cursor follows playback** (`Ctrl+Shift+J`), off by default
  and remembered: when the playing row changes and its list is the tab shown,
  it becomes the selected row and is scrolled into view. It never switches
  tab, and does not keep taking back a selection made while the same track
  plays.
- **Workspace › Jump to playing** (`Ctrl+J`) switches to the tab that is
  playing and centres its row. During an Up Next request it shows Up Next
  instead.
- Neither changes playback.

## How a list is drawn

Every list -- a library search kept as a list, a saved playlist, files opened,
a working playlist -- is the same model and view (`LocalListModel`,
`ui::QueueTableView`) over rows from its engine. There is one presentation,
not one per kind of list.

A **list layout** says how: its columns, how rows group, the artwork, how many
lines a row has (one to three) and a row style. Layouts are declarative data
(`lists::ListView`, compiled once and shared by every tab using it), not code.
Melody ships four, which cannot be changed:

- **Albums with side artwork**, the default: rows grouped by album, the
  header saying artist, album and date, the cover beside the album's rows;
  each track its number, title and length, and its artist when it differs.
- **Plain columns**: no grouping or artwork, compact rows.
- **Two-line tracks**: each row the title and length over artist, album and
  date, with year and genre, length and format, rating and play count.
- **Codecs**: the album view with a Codec column. Clicking its header brings
  each codec together and keeps its albums whole. Lossless codecs are green,
  MP3, AAC, Opus and Vorbis each a colour of their own. The search preset
  **Everything, sorted by codec** opens the whole library in it.

The user's own layouts are kept in Settings (`lists/views`). **Workspace › List
layout**, and the same menu on a right-clicked column header, lists the shipped
layouts and the user's own under headings of their own, chooses one for the
current tab, shows and hides columns, and sets the layout new lists start in.

**Manage layouts…** opens a window with every layout, how many tabs use each,
and an editor. **New** and **Copy** make one, **Remove** deletes one of the
user's -- asking first when a tab or a saved search uses it; those then look as
new lists do. Shipped layouts can be copied, not changed. A layout cannot take
a name another has. **Make default** has new lists start in the chosen one.
Nothing changes until **Save**; **Use in this tab** also
shows the current tab in the chosen one. The editor previews the current list's
first rows as the list draws them.

A column is a `tkfmt-1` display expression with an optional sort expression of
its own, alignment, width and an optional second line; grouping is by album,
none, or an expression with a header, details and a subgroup.

A row's or a column's **Style** is an expression too, and answers with words:
`bold`, `italic`, and a colour of the [theme's](themes.md) -- `quiet` (its
`muted`), `accent`, `link`, `link_visited`, `success`, `warning` or `error`.
Being the theme's, they change with it. Of several colours the one last in that
list is drawn, and a column's goes over its row's. Empty, nothing is coloured.
The Codecs layout's Codec column is an example;
`$if($eq($info(codec),mp3),error,)` colours one codec.

Column widths are kept per tab. A column moved, shown or hidden in a list is so
in that tab only: the layout and its other tabs stay as they were, and no layout
is ever made without being asked for. The menu then says the layout is
**changed in this tab** and offers **Save as new layout…**, which asks for a
name, **Save to this layout**, for the user's own and every tab in it, and
**Back to the layout**.

A folded group is kept with the tab. Clicking a column header sorts the list by
that column. Cells and group labels stay on their lines and elide rather than
wrap.

Saved layouts that cannot be read -- written by a newer Melody, say -- are an
error, and are then not written over.

Expressions in layouts, like every `tkfmt-1` expression, have no side effects:
they cannot touch files, the network or processes. Those are commands with
their own previews. The language is in [title-formatting.md](title-formatting.md).

## Track menu

Right-clicking a list's tracks offers what is done with tracks: **Play**,
**Play next**, **Add to Up Next**, **Edit tags…**, and submenus for the other
tools, ratings, locating, copying, moving and plugins. What is done with the
list -- sorting, reversing, shuffling albums, removing duplicates, undoing -- is
in **Edit**.

**Settings › Track menu** puts each entry, every plugin's actions among them,
in the menu itself, in its submenu, or nowhere. Entries keep their order, a
submenu without entries is not shown, and **Play** always stays. An entry hidden
that is not in the menu bar either says so beside it. **Reset to default**
brings the shipped menu back. **Link tracks** shows only where there is
something to link: two or more tracks, or linked ones, of the list that plays.

## Keyboard

Settings › Shortcuts lists every action that has a key by default and every
workspace command with or without one, so Convert, ReplayGain and the rest can
be given a key. Save applies and keeps them; Cancel leaves the bindings alone;
Restore defaults edits the form until Save. An empty binding turns a shortcut
off. A duplicate, or a key that is the start of another's chord, is refused.
These are the window's shortcuts, not desktop-wide ones. The command palette
(`Ctrl+Shift+P`) offers every menu entry.

| Action | Default |
| --- | --- |
| Play / Pause | Space |
| Stop | Ctrl+. |
| Previous / Next track | Alt+Left / Alt+Right |
| Play next / Add to Up Next | Ctrl+Return / Ctrl+Shift+Return |
| Show Up Next | Ctrl+Shift+U |
| Jump to playing | Ctrl+J |
| Cursor follows playback | Ctrl+Shift+J |
| Find in list / Search | Ctrl+F / Ctrl+Shift+F |
| Search the library | Ctrl+L |
| Quick pick album / track | Ctrl+Shift+A / Ctrl+Shift+T |
| Open files / Open folder | Ctrl+O / Ctrl+Shift+O |
| Open list (any engine's lists) | Ctrl+Alt+O |
| New / Duplicate / Pin / Close tab | Ctrl+N / Ctrl+Shift+D / Ctrl+Alt+P / Ctrl+W |
| Rename / Save list | F2 / Ctrl+S |
| Edit tags / Settings | Alt+Return / Ctrl+, |
| Side panels | Ctrl+Shift+L |
| Commands | Ctrl+Shift+P |

The queue shortcuts take the current selection and do what the row menu's Up
Next actions do.

Beyond shortcuts: every command has a name the palette finds; tables, tabs,
docks, menus, dialogs and custom delegates give accessible names and roles;
focus stays where it was when a panel updates; and everything -- navigating,
selecting, queueing, editing, previewing, applying -- works without a mouse.
Motion is restrained.

## Performance

The window must stay immediate while an engine does heavy work. No amount of
customisation makes up for a frozen window, selection lag or a late play
button.

What the user sees:

- Playback controls, tab switches and queue actions answer at once; a change
  still on its way to the engine looks pending until the engine confirms it.
- Scrolling stays smooth while scans, conversions and writes run.
- Opening a library or list never fetches the whole library.
- A search shows results as it is typed (200 ms after the last key) and drops
  results of a search that was replaced.
- Changing a view, sort or grouping never blocks the window.
- Cover placeholders appear at once and fill in without moving rows.
  Adding an album from the library reuses its visible cover. Lists check
  again for missing covers when the engine reports changed files or folders.
- Cancelling shows at once, even when the work takes a moment to stop.
- Resizing, switching tabs and restoring the window neither interrupt audio
  nor recompute the library.

Targets, on an ordinary desktop:

| Interaction | Target |
| --- | --- |
| Warm start to a usable window from cache | <= 1 s |
| Playback or queue command acknowledged | <= 50 ms |
| Switch to a loaded tab | <= 50 ms |
| Restore the workspace and first paint | <= 75 ms |
| First visible search update | <= 250 ms plus the engine's time |
| Frame work while scrolling, 60 Hz | <= 16.7 ms p95 |
| Selection to its details shown | <= 50 ms |
| Cancellation acknowledged | <= 100 ms |

Work may take longer than that; responsive means saying truthfully what is
happening, not pretending it is done. Report p50, p95 and the worst case, not
an average. Measurements against a real library are in
[release-measurements.md](release-measurements.md).

Rules for the code:

- Nothing on the UI thread touches a disk, the network, a decoder, a tag
  parser, an image decode, a large batch of formatting or an unbounded query.
  The window reads no files at all: it asks the engine.
- Track lists are custom `QAbstractItemModel`s in `QTableView` and
  `QTreeView`, with lean shared delegates; no object per row or cell.
- Rows are fetched in pages and only visible cells are painted. Filtering and
  searching are bounded requests to the engine; nothing pulls a whole library
  into the window.
- Formatting expressions are compiled once and shared. A change updates only
  the rows and roles it touched; no full model reset for an edit.
- Bursts of events -- a scan, a job, the library changing -- are coalesced to
  a useful redraw rate.
- Covers load asynchronously through one `CoverLoader` into bounded caches,
  a few at a time; covers scrolled out of view are not waited for. Expanding
  an artist never starts an unbounded burst of cover requests.
- Grouping and tree levels load lazily; nothing is built for a branch only
  because it could be expanded.
- No `ResizeToContents` over a large model; keep the user's widths or measure
  only visible rows.
- Plugin panels follow the same rules; a plugin is a separate program, so a
  slow or failing one cannot hold up or crash the window.
