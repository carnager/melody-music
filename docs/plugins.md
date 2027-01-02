# Plugins

A plugin adds an entry to the context menu of track lists and of the library
-- "Share album", "Send to …" -- a side panel, lyrics, or a program run on the
library's news. A few official ones come with Melody
([`plugins/`](../plugins): the web search, a panel about the playing artist
and album, lyrics from LRCLIB, and Scripts, your own commands); everything
else is written and published apart. A plugin is a program of its
own, in any language; Melody runs it, tells it what was chosen in JSON, and
shows what it answers.

## Where

A folder per plugin, with a `plugin.json`:

```
~/.local/share/melody/plugins/albumshare/
    plugin.json
    share            (the program, executable)
```

On macOS your folder is `~/Library/Application Support/melody/plugins/`.
Plugins under `$XDG_DATA_DIRS/melody/plugins` are found too, and the official
ones installed beside Melody (`share/melody/plugins` next to its `bin`); one of
the same name in your own folder wins. `MELODY_PLUGIN_PATH`, a list of folders
like `PATH`, replaces all of these -- for working on a plugin elsewhere. A plugin found is **off** until you tick it
under **Settings → Plugins**. A plugin runs with your rights, like
any program you start: enable only those you trust.

## plugin.json

```json
{
  "schema": 1,
  "name": "Album share",
  "description": "A download link for an album, from your albumshare server",
  "actions": [
    {
      "id": "share",
      "label": "Share album",
      "for": "albums",
      "run": ["./share", "--quiet"],
      "result": "notify-and-copy",
      "timeout": 300
    }
  ]
}
```

| Key | Meaning |
| --- | --- |
| `schema` | `1`. |
| `name`, `description` | What Settings shows. |
| `icon` | An SVG in the plugin's folder, named relative to it: beside its name in Settings, and on its panels' tabs. Drawn in the text colour -- its `currentColor` -- as [Lucide](https://lucide.dev)'s icons are. |
| `actions` | One or more menu entries. |
| `id` | The action's name, given back in the input. |
| `label` | The menu entry. |
| `for` | `albums` (the default): run once for each album chosen. `tracks`: run once with everything chosen. |
| `run` | The program and its arguments, without a shell. A first word starting with `./` is in the plugin's folder; any other is looked up in `PATH`. |
| `result` | What the output is for: `notify` (the default), `copy` (to the clipboard), `notify-and-copy`, `none`, `list` (rows in a window of their own, below), or `url` (one or more `http`, `https` or `melody` URLs printed on stdout, one per line, for Melody to open). |
| `timeout` | Seconds before it is stopped, 1 to 3600 (default 120). |
| `settings` | Optional: what it asks to be set (below). |

An unknown key, or a value out of place, makes the plugin unusable, and
Settings says why.

### Settings

A plugin that needs an address or an account says so, and Melody asks for
it behind the plugin's **Settings…** button in **Settings → Plugins**, in a
dialog of its own:

```json
"settings": [
  {"key": "url", "label": "Address", "default": "http://localhost:8080"},
  {"key": "token", "label": "API token", "kind": "secret",
   "help": "dropwatch: settings -> Account"},
  {"key": "covers", "label": "With covers", "kind": "toggle", "default": true},
  {"key": "site", "label": "Site", "kind": "choice",
   "choices": ["musicbrainz", "discogs"]}
]
```

| Key | Meaning |
| --- | --- |
| `key` | Its name in the input: `a`-`z`, `0`-`9`, `-` and `_`. |
| `label` | What Settings shows beside it. |
| `kind` | `text` (the default), `secret` (shown as dots, with a show/hide toggle), `toggle` (on or off), `choice` (one of `choices`), `number` (an integer, optionally bounded by `min`/`max`), `multiline` (multi-line text), `folder` (a folder path with a Browse button). |
| `default` | Its value until one is set: text, `true`/`false` for a toggle, an integer for `number`, one of the choices. A secret has none; a choice's is its first; a number's is `0` (or `min` when set). |
| `choices` | A choice's, as text. |
| `min`, `max` | Optional integer bounds for a `number` setting (`min <= max`). |
| `help` | Said beneath it, and when the pointer is over it. |
| `requires` | The `key` of a toggle listed before it: an optional feature it belongs to. It stands beneath that toggle, indented, greyed until the toggle is ticked. |
| `link` | A page about it, `http` or `https`, shown as a link beneath it -- for a feature, where to get what it works with. |

An optional feature is a toggle and the settings that require it -- About's
artist, a fanart.tv key beneath it:

```json
{"key": "artist", "label": "About the artist", "kind": "toggle", "default": true},
{"key": "fanart_key", "label": "fanart.tv key", "kind": "secret",
 "requires": "artist", "link": "https://fanart.tv/get-an-api-key/"}
```

The toggle is told like any other setting, and so are those requiring it,
ticked or not: whether to use them is the program's to read from the toggle.

Every run is given them all, set or not, as `"settings": {"url":
"http://localhost:8080", "token": "…", "covers": true, "site":
"musicbrainz"}`. A secret is kept apart from Melody's other settings, in a
file only you can read (`plugin-secrets.conf` beside them).

In a list's track menu the entries stand under **Plugins**, unless **Settings ›
Track menu** puts one in the menu itself or hides it; in the library's menu they
stand at the end. With more than three of them, from every plugin enabled, each
plugin's go in a submenu of its own, under its name, so the menu stays short
however many there are.

## What the program is told

It runs in its own folder and gets the choice on stdin, as one JSON object:

```json
{
  "schema": 1,
  "action": "share",
  "state_dir": "/home/you/.local/state/melody/plugins/albumshare",
  "cache_dir": "/home/you/.cache/melody/plugins/albumshare",
  "engine": {"name": "gemenon", "address": "192.168.0.200:6603", "here": false},
  "settings": {"server": "https://share.example.org"},
  "albums": [
    {
      "artist": "Air Supply",
      "album": "Making Love… The Very Best of Air Supply",
      "date": "1983",
      "music_folder": "/srv/music",
      "folder": "/srv/music/Air Supply/1983 Making Love",
      "relative_folder": "Air Supply/1983 Making Love",
      "tracks": [
        {
          "path": "/srv/music/Air Supply/1983 Making Love/03 The One That You Love.mp3",
          "relative_path": "Air Supply/1983 Making Love/03 The One That You Love.mp3",
          "title": "The One That You Love",
          "artist": "Air Supply",
          "track_number": "3"
        }
      ]
    }
  ]
}
```

- Paths are the engine's: on a library elsewhere, the server's.
  `relative_folder` and `relative_path` are within the library's music
  folder, and empty for a file outside it.
- `state_dir` and `cache_dir` (also set in the environment as
  `MELODY_PLUGIN_STATE_DIR` and `MELODY_PLUGIN_CACHE_DIR`) are per-plugin
  directories for persistent state and disposable cache files. Melody does not
  pre-create them; a plugin creates them when it writes.
- When `melody-cli` is installed beside Melody (or on `PATH`), Melody sets
  `MELODY_CLI` in the plugin's environment, resolves `"run": ["melody-cli", …]`
  directly to it, passes `MELODY_SERVER` (when talking to a remote engine) and
  `MELODY_PASSWORD` (when set in Settings), and appends any missing fallback
  bin directories to the end of `PATH` (never shadowing the user's own `PATH`).
- `MELODY_MUSICBRAINZ` is the MusicBrainz server set in Settings, such as
  `http://server:5000`: ask it instead of `https://musicbrainz.org`, and as
  often as you like. Unset, there is none.
- An album is its album artist, title and date; tracks without an album tag
  are an album of their folder.
- `engine` is where the files are; a plugin that wants more can ask it
  itself over Melody's protocol.

## What it answers

- **Success:** exit 0. What it printed on stdout, trimmed, is the result:
  notified, copied, or both, and shown in the status bar.
- **Failure:** any other exit. What it printed on stderr is shown in the
  status bar.
- It is stopped at its time limit, and when Melody closes.

### A list

An action with `"result": "list"` answers in JSON, and Melody shows it in a
window of its own -- a heading, then a row for each item, its detail beneath.
A row with a link opens in the browser on a double click; Copy puts the whole
list on the clipboard.

```json
{
  "title": "Testament: 12 missing",
  "items": [
    {"text": "The Legacy", "detail": "1987 · Album",
     "url": "https://musicbrainz.org/release-group/…"},
    {"text": "Souls of Black", "detail": "1990 · Album"}
  ]
}
```

`text` is the one key an item needs. A link is a web page's, `http` or
`https`: nothing else is opened from a plugin. The parts are Melody's to draw
-- text, detail, link -- and none of a plugin's own, so a list looks like the
rest of Melody; the same parts will fill a side panel later.

## Panels

A plugin can also keep a side panel current with what plays -- the artist's
missing albums, a biography, credits:

```json
"panels": [{"id": "artist", "label": "About the artist", "run": ["./about"]}]
```

A panel that is a tool used now and then -- a search, say -- rather than
something about what plays may say `"window": true`: it is then a window of
its own, opened from Workspace, from its status or from a link, and asked
while it is open -- not a side panel shown with the rest. Its title is the
panel's label, Ask again stands in its header, and Close stands at its foot.

A panel may name an `icon` of its own, as the plugin's above; without one it
has the plugin's. A panel with an icon shows it alone on its tab, its label
in the tip -- side panels sit side by side as tabs, and labels are cut short
once there are a few. Without an icon, the tab is its label.

A panel may hold controls:

| Part | Keys |
| --- | --- |
| Input | `input` -- its key -- `label`, `value`, `placeholder`, `secret` (shown as dots), `action` (run on Enter) |
| Toggle | `toggle` -- its key -- `label`, `detail`, `on` |
| Button | `button` -- its text -- one of `action` (with optional `value`), `url` (opens a page), or `copy` (copies text to the clipboard), plus optional `role`; buttons side by side are a row, and those right after an input stand beside it |

and an item may carry `"buttons": [{"text", "action" | "url" | "copy", "value", "on", "role"}]`
at its right -- a vote, one that is on drawn as chosen. Pressed, the panel's program
runs again, told `"action": {"id", "value"}` -- a toggle's key and `on` or
`off` -- and `"inputs"`, every input's text; its answer is the panel's new
content. What was typed stays unless the answer gives the input a new value.
A panel of controls says `"always": true` and is asked with nothing playing
too, `playing` then null.

Some parts say what they are, and Melody draws them as it draws its own:

| Part | Keys |
| --- | --- |
| Track | `track` -- its title -- `artist`, `detail`, `cover` (an image's absolute path, an `http`/`https` URL, or an array of up to four fallback sources tried in order), `url`, `playing` (tinted in the accent), `buttons`, `progress` (0 to 100, a thin bar along its foot: a download, say) |
| Status | `status` -- its text -- `detail`, `live` (a dot in the accent), `buttons` at its right |
| People | `people` -- a list of names, drawn as chips with coloured initials |
| Filters | `filters` -- badges in a row, `[{"text", "action", "value", "on"}]`, those on drawn as chosen; pressed, the panel runs again -- what it shows, and keeping the choice, are the plugin's |

A button's `role` is `primary` (the accent), `normal`, or `quiet` (flat; on a
row, shown only under the pointer). A row's or a status's buttons stand at
its right while there is room beside its words; in a narrow panel they go on
a line of their own beneath them, quiet ones shown, so none is ever out of
reach. A row's or a status's button may open a
page, `"url"`, in place of an `action`. A toggle may say what it does beneath
its label, `"detail"`. A toggle is drawn as a switch. There is no CSS and no
colour of a plugin's own: a panel looks like the rest of Melody under every
colour scheme.

A panel that shows a listening room says `"refresh": ["listening-room"]`,
and is asked again whenever the room changes -- a vote, a friend arriving --
not only with the track.

An answer still waiting for something -- a download or rip moving on --
says `"again_after": 3`, whole seconds from 1 to 60: the panel is asked
again about the same after so long, if it still shows, keeping what it
shows and where it was scrolled to until the new answer comes. A side
panel ten times running at most, a new track starting again; a panel in a
window of its own as long as the window is open. Remote `image` and `cover`
URLs (or fallback arrays of them) are fetched, cached on disk and decoded
asynchronously by Melody itself without polling.

A plugin needs actions, panels, or both -- or triggers, lyrics providers or
status entries, below. Enabled, its panel is beside
Lyrics, shown and hidden with the other side panels by **Panels**. It asks only while
it shows: when the track changes, when it is shown, and on its refresh
button. Its program is given

```json
{"schema": 1, "panel": "artist", "engine": {…}, "settings": {…},
 "playing": {"path": "…", "relative_path": "…", "title": "…", "artist": "…",
             "album": "…", "album_artist": "…", "date": "…",
             "track_number": "…", "duration_ms": 250000,
             "tags": {"albumartist": ["Testament"],
                      "musicbrainzalbumartistid": ["05106775-…"], …}}}
```

`tags` is every tag the library has of the track, named as queries
name them -- a field Melody knows folded, lowercase without spaces, `_` or
`-` (`musicbrainzreleasegroupid`), another as it is spelled, lowercase --
each a list of its values. A file outside the library has none.

A panel that says `"library": ["artist-albums"]` is told, too, the playing
artist's albums in the library -- the library's engine's, whichever engine
plays the file -- by album artist, else artist, and by MusicBrainz id where
the track has one; one for each release group, else album and album artist;
oldest first. Where the library's engine could not be asked, there is no
`artist_albums` at all, rather than none:

```json
"artist_albums": [{"album": "Low", "album_artist": "Testament", "date": "1994",
                   "folder": "/srv/music/Testament/Low", "relative_folder": "Testament/Low",
                   "tracks": 11, "tags": {"musicbrainzreleasegroupid": ["c28ee416-…"], …}}]
```

An album's `tags` are those every track of it shares. Melody asks the
engine for them; the plugin never needs to.

A panel that says `"provided": ["discography"]` is told, too, the playing
artist's albums as an enabled provider lists them -- dropwatch's -- where one
knows the artist (below):

```json
"discography": {"source": "dropwatch",
                "albums": [{"title": "The Legacy", "id": "c28ee416-…", "date": "1987-04-21",
                            "kind": "Album", "url": "https://musicbrainz.org/release-group/…"}]}
```

Absent, none does: About then asks MusicBrainz.

and answers what to show, in parts Melody draws:

```json
{"title": "Testament",
 "parts": [
   {"heading": "Missing albums"},
   {"text": "The Legacy", "detail": "1987 · Album", "url": "https://musicbrainz.org/…"},
   {"paragraph": "Thrash metal from Berkeley, California."},
   {"image": "/home/you/.cache/about/testament.jpg", "caption": "Live, 1988"}
 ]}
```

| Part | Keys |
| --- | --- |
| Heading | `heading` |
| Paragraph | `paragraph` |
| Item | `text`, and `detail` beneath, a `url` it opens |
| Image | `image` -- an absolute path, an `http`/`https` URL, or `melody://artist-image?…` / `melody://album-cover?…` (resolved asynchronously by the engine) -- and `caption`, `url`; as wide as the panel, no wider than it is |
| Link | `link`, its `url`, and `detail` -- what it is about, its tip; links side by side are a row of small buttons |

An `image` whose first source is `melody://artist-image?artist=…` gets
Melody's [artist photo menu](ui-workspace.md#the-window), even when a
fallback supplied the picture. Use the library artist name in `artist`.
Melody handles the choice itself. The plugin never receives the chosen
file or link.

The title is the panel's heading; a heading opens a section; a paragraph
longer than six lines is folded, More beneath it. Links are `http` or
`https` -- or Melody's own `melody://together/…`, a vote at a listening
party, which Melody opens itself. Remote `http`/`https` URLs in `image` and
`track.cover` are fetched and cached on disk asynchronously by Melody; a plugin
that needs fallback sources or custom headers can still pass a local file path.
`timeout` is 1 to 300 seconds, 30 by default.

## In the status bar

A plugin can keep a few words in the status bar -- new releases, downloads
under way -- pressed to show its panel:

```json
"status": [{"id": "new", "run": ["./releases", "--status"], "every": 15,
            "panel": "releases"}]
```

| Key | |
| --- | --- |
| `every` | Minutes between askings, 1 to 10080 -- or the key of a setting that holds them. Absent, it is asked only when the plugins are made. |
| `panel` | One of the plugin's own panels: pressed, it shows, raised, and is asked. Without one, pressing asks the status again. |
| `timeout` | 1 to 120 seconds, 30 by default. |

It is asked when Melody starts or Settings are saved, every `every`
minutes, and after its plugin's panel answered a press -- a release marked
read, a download started. It is told

```json
{"schema": 1, "status": "new", "engine": {…}, "settings": {…}}
```

and answers

```json
{"text": "New releases", "count": 34, "detail": "34 unread: 27 albums, 7 EPs"}
```

-- a few words (40 characters at most), a count drawn after them in the
accent, and what it is about, under the pointer. `{}` -- no words, no count
above 0 -- and it is not shown. A plugin may have status entries and
nothing else.

## Links a panel hands on

A panel's link or button may open, besides web pages, four of Melody's own -- only from within Melody, never from a browser:

- `melody://library/show?artist=Band&album=Record&title=Track&mbid=…&fallback=https://…`
  (and `/play` or `/queue`) looks up an artist, album or track on the
  configured library engine (`tkq` query by MBID/artist/album/title).
  `show` reveals the track or album in the Library panel (or filters the
  Library to the artist); `play` appends and starts playing without clearing
  the open list; `queue` adds to Up Next. When the library does not hold a
  match, `fallback` (an `http` or `https` URL) is opened instead, or Melody
  reports that it is not in the library.
- `melody://panel/<plugin>/<panel>?action=search&value=Band%20Record`
  shows another plugin's panel and asks it, told
  `"action": {"id": "search", "value": "Band Record"}` as if one of its own
  buttons had been pressed. `<plugin>` is the plugin's folder name. A
  button with such a link shows only while that plugin is enabled and has
  that panel, so a plugin can offer it always.
- `melody://list/add?name=Downloads&path=/home/you/Downloads/Band%20-%20Record`
  puts the files and folders -- on this computer, named whole, `path` once
  for each -- into this computer's list of that name, made when there is
  none, and shows it: from there they are tagged and moved like any other.
- `melody://choose/release?panel=audiodump/rip&action=release&artist=Band&album=Record&length=245000&length=212400`
  opens Melody's Identify for tracks that are no files yet -- a CD's: its
  search by artist and album or a release's link, every version a
  candidate, the tracks paired with the version chosen to show how they
  fit. `length` is given once for each track, in milliseconds and in order;
  `title` as often, or not at all; `release` (an MBID or link) starts on that
  release and its album's other versions. Only MusicBrainz releases are
  offered. **Choose** asks the panel named by `panel` again, told
  `"action": {"id": "release", "value": "<release MBID>", "medium": 2}` --
  `medium` the disc of the release the tracks are on.

## Lyrics providers

When the files have no lyrics for what plays, Melody asks the enabled
lyrics providers in turn, and shows the first that finds them:

```json
"providers": [{"id": "lyrics", "provides": "lyrics", "run": ["./lrclib"]}]
```

It is told what a panel is -- `playing`, `engine`, `settings` -- with
`"provide": "lyrics"`, and answers

```json
{"lyrics": "[00:12.00]You are my sweetest downfall\n[00:15.40]…", "source": "LRCLIB"}
```

or `{"lyrics": null}` when it has none. Timed lines (LRC) are synced and
followed as the music plays; text without timings is shown as it is. What a
provider finds is shown, never written into the files. `timeout` is 1 to 120
seconds, 30 by default. The official one, `lrclib`, comes with Melody.

## Providers of the artist's albums

A provider can instead list the playing artist's albums, for a panel that
asks (`"provided": ["discography"]`, above) -- About's missing albums:

```json
"providers": [{"id": "albums", "provides": "discography",
               "run": ["./dropwatch-plugin", "discography"]}]
```

It is told what plays, with its `tags` -- the artist's MusicBrainz id among
them -- and `"provide": "discography"`, and answers `{"source": "dropwatch",
"albums": [{"title", "id", "date", "kind", "url", "master"}]}` -- `id` a
MusicBrainz release group, `url` a web page, `master` a Discogs master, each
text -- or `{}` for an artist it does not know, when the next is asked.
Melody asks before the panel, once for what plays. The official dropwatch
plugin is one.

## Triggers

A plugin can also run on its own -- when albums come into the library, when
it changes, every so often, when Melody starts, or from **Workspace › Run**:

```json
"triggers": [{"id": "page", "label": "Write the music page", "run": ["./page"],
              "on": ["library-changed", "hand"]},
             {"id": "nightly", "on": "every", "every": 1440, "run": ["./backup"]}]
```

| Key | |
| --- | --- |
| `on` | One or more of `albums-added`, `library-changed` (once the library has been still half a minute), `every`, `start`, `hand`. |
| `every` | With `every`: minutes, 1 to 10080 -- or the key of a setting that holds them. |
| `label` | With `hand`: its entry under Workspace › Run. |
| `result` | `none` (the default), `notify` -- what it prints, as a notification -- `copy`, onto the clipboard, or `notify-and-copy`. |
| `timeout` | 1 to 21600 seconds, 600 by default. |

Its program is given what started it, the engine holding the library and its
music folders -- and, for new albums, the albums, as an action gets them:

```json
{"schema": 1, "trigger": "page", "on": "library-changed", "engine": {…},
 "music_folders": ["/srv/music"], "settings": {…}}
```

One run of a trigger at a time: started again while it runs, it runs once
more after. Triggers run while Melody does; for the window closed, use
`melody-cli watch albums` or cron.

The official **Scripts** plugin needs no `plugin.json` of your own: a shell
command for each trigger, set under Settings → Plugins → Scripts. For each
new album it runs once, `{}` the album's folder and `MELODY_ALBUM_FOLDER`,
`_ARTIST`, `_TITLE`, `_DATE` set; every command is told `MELODY_TRIGGER`,
`MELODY_ENGINE`, `MELODY_MUSIC_FOLDERS` and -- the library on another engine
-- `MELODY_SERVER`, which melody-cli follows. A music page written whenever
the library changes:

```sh
melody-musiclist --output ~/public_html/index.html
```

## Example

[`examples/plugins/copy-folder`](../examples/plugins/copy-folder) is a whole
plugin to start from: a `plugin.json` and a dozen lines of Python that answer
with the album's folder, which Melody copies to the clipboard. Copy the folder
into `~/.local/share/melody/plugins/`, enable it, and change it.

To try a program by hand, give it what Melody would:

```sh
echo '{"schema": 1, "action": "copy-folder", "engine": {},
       "albums": [{"artist": "A", "album": "B", "date": "", "music_folder": "/srv/music",
                   "folder": "/srv/music/A/B", "relative_folder": "A/B", "tracks": []}]}' |
    ./copy-folder
```

## Publishing a plugin

A plugin is not part of Melody and does not need to be: give it a repository
of its own, and it is installed by putting its folder in the plugin folder --

```sh
git clone https://github.com/you/melody-albumshare ~/.local/share/melody/plugins/albumshare
```

-- then enabling it under Settings → Plugins. Give the repository the GitHub
topic **`melody-plugin`**, so it is found with the others. Say in its README
what it sends where: whoever enables it runs it with their rights.

`schema` 1 is what Melody promises: a plugin written for it keeps working, and
anything that changes the manifest or the JSON comes as a new schema, with 1
still read.

## Later

Providers of more than lyrics -- covers, biographies for the tagger -- are
for later, in the same form.
