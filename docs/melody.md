# Engines, agents and the phone

```
  Melody ──┐                         ┌──► its own speakers
  phone app  ──┼──►  melodyd (engine)  ──┼──► agent: another computer, a Pi
  melody-cli ──┘     library, queue,     ├──► agent: the phone
                     history, Last.fm    └──► UPnP network speaker
```

- **The engine**, `melodyd`, owns the library and playback: the queue,
  Up Next, ratings, listening history and scrobbling. It runs whether or not
  anything is connected to it.
- **Clients** such as Melody, the Android app and `melody-cli` control
  playback. All clients of an engine see the same queue.
  [Melody Tagger](standalone-tagger.md) also uses the engine to read and
  edit files.
- **Outputs** are where the sound comes out: the engine's own speakers, an
  *agent* on a machine or phone, or an optional UPnP network renderer. [Choose a
  speaker](outputs.md) to move the music there mid-track.

## Finding each other

Engines announce themselves on the local network by name (multicast DNS), so
clients and agents find them without addresses. Where that doesn't reach,
over a VPN say, give the address instead: `HOST:6603`.

Every connection over the network gives the engine's password. Use one
password for all your engines and agents: an engine playing for another, or
lending its speakers with `--agent`, uses its own unless told otherwise.

## Headless melodyd

On a desktop the engine is a user service too, started the first time
Melody connects: the package enables `melodyd.socket` for every user, and
Melody hands it its settings (`melodyd.conf`). It goes on playing with
the window closed. On macOS Melody starts it itself. On a server or a Pi,
run it as a user service:

```sh
melody-cli config password 'the one all your engines share'
melody-cli config name myserver
```

That writes `~/.config/melody/melodyd.conf`, started from a commented
skeleton of every setting; `melody-cli config --edit` opens it,
and takes it only when melodyd would. A setting is `key = value`, the
options below without their `--`.

```sh
systemctl --user enable --now melodyd
loginctl enable-linger $USER
```

or with Docker ([Installation](install.md#docker)). Useful options:

| Option | What it does |
| --- | --- |
| `--name NAME` | What clients see it as. Default: the host name. |
| `--password-file FILE` | The password every network connection must give. Without one the engine stays on this machine. |
| `--local-only` | No network at all, just the local socket. The default without a password. |
| `--agent` | Also lend this machine's speakers to other engines on the network. |
| `--transcode-cache MB` | Space for converted tracks. Default 2048. |
| `--upnp` | Discover UPnP MediaRenderers and offer them as outputs. Requires a LAN-reachable HTTP stream listener. |
| `--upnp-interface NAME` | Enable UPnP and restrict discovery to one interface. |
| `--no-watch` | Do not watch the library's folders for changes (`watch = no` in `melodyd.conf`); Refresh finds them. Watching is on by default, on Linux. |

With a password it listens on port 6603 for clients and agents, 6604 for
streams, and 5353/udp for multicast DNS. There's no encryption, so keep these
ports off the internet and use a VPN from outside -- or, if you want TLS, put
a proxy (stunnel, an nginx or Caddy stream proxy) in front of an engine
listening on `127.0.0.1`. `melodyd --help` lists everything.

### The phone through a web proxy

A phone away from home that does not run the VPN can reach an engine through
a web server that does. The engine's stream port serves the
protocol as a WebSocket at `/protocol` beside its streams, so an ordinary
HTTPS site in front of that port carries both -- with Caddy:

```caddyfile
music.example.org {
	reverse_proxy 10.10.10.200:6604
}
```

In the app, give the engine as `wss://music.example.org`, with its password
-- without the port: the proxy's is the usual one. The engine needs a
password (`--password-file`) for this, as for its TCP port.

At home the app finds the engine on the network by the id it announces and
connects to it there directly, streams too, and goes back through the proxy
when the phone leaves.

## A NAS that can't run the engine

When the music is on a NAS and the engine runs on another machine, the engine
reads the files over the network mount, and a scan walks the whole library
across it. `melody-watch` runs on the NAS instead and tells the engine which
files changed, so it re-reads just those.

```sh
melody-watch --server myserver:6603 --password-file ~/.config/melody/password \
    /volume1/music=/mnt/nas/music
```

Each folder is `WHERE_IT_IS_HERE=WHERE_THE_ENGINE_SEES_IT` (one path if they
are the same), and the engine's library must include the second. At start it
compares the folder with the engine's library, so changes made while it wasn't
running are found without a scan. It needs only `libutf8proc`: build it on the
NAS with `cmake -DMELODY_CLI_ONLY=ON`, which also builds `melody-cli`.
There's a user unit, `melody-watch.service`, reading its options from
`~/.config/melody/watch.conf` (`MELODY_WATCH_OPTIONS=...`).

A large library may need more inotify watches than the default; the watcher
says so, and `sysctl fs.inotify.max_user_watches=524288` raises the limit.

## Agents

There are three kinds:

- **Another engine** started with `--agent` (in Melody: **Settings →
  Engine → Let other engines play on this computer's speakers**). Use this on
  a machine that runs an engine anyway.
- **`melody-agent`** on a machine that only plays: a Pi next to the stereo.
  Without `--server` it plays for every engine it finds; with
  `--server HOST:6603` only for that one.
- **The phone**, which offers itself unless you turn it off in the app: to
  its engine and to every engine under **Other engines** in its settings.

When two engines want the same speakers, the one that started playing last
gets them and the other pauses.

**Streams.** The engine streams every track to its speakers: the original
files on its own network, Opus through a VPN or a router (`--agent-stream-home`
and `--agent-stream-away` change that). The phone on mobile data gets Opus
too.

## UPnP speakers

When UPnP support was included at build time, enable **Settings → Engines →
Discover UPnP speakers**. Melody sets `upnp = yes` and a LAN-facing stream
listener in its engine's `melodyd.conf` and restarts it. A headless setup uses, for example:

```sh
melodyd --upnp --http 0.0.0.0:6604
```

Each renderer appears as an ordinary output and keeps the stable id
`upnp:<UDN>` even if its address changes. The engine sends originals when the
renderer advertises their MIME type; otherwise it caches a lossless FLAC or
WAV conversion. Logical segments are always converted. Artwork and basic
track metadata accompany the stream when available.

UPnP playback uses the speaker's own volume and plays at unity gain. The
engine reports ReplayGain as unsupported for these outputs. Renderers that
reject `SetNextAVTransportURI` still advance, with a gap, and devices without
usable events are tracked by polling.

## The phone app

The phone can control an engine, play through its own speaker or play
albums stored on the phone. Four tabs stay within reach, even in Settings
and Now Playing. Turn the phone sideways to move them to the left.

- **Library** opens Artists, Newest, Played and Offline. An artist's page
  lets you play or shuffle all their music. Offline holds albums kept on
  this phone.
- **Search** finds artists, albums and tracks by name, title or year.
  Tap a track to play it in its album. Back returns to the results.
- **Playlists** opens shared working and saved playlists across your
  engines. Create a playlist or use its menu to rename it, save it as a
  file or delete it for everyone. Long-press a track to move or remove
  it. Choose **Dynamic** to play a selection from a rule.
- **Queue** shows the current queue and Up Next, even when stopped.
  Tap the playlist name to edit the playlist or an album heading to
  visit that album in the main library. When the header says **Shared
  playlist**, dragging or swiping a track edits that playlist for
  everyone. Clearing the queue leaves the playlist in Playlists. Undo
  a replacement, clear or removal from the message that follows.

Library and Playlists remember the page you left. Tap the selected tab
again to return to its top level. Back retraces links, including links
from the player and queue. Tap **⋮** or long-press a track for more
actions such as adding it to a playlist, Up Next or favourites.

- **Now Playing** opens from the mini-player. Swipe the cover to skip,
  tap the artist or album to browse, or tap the next track to open Queue.
  The lyrics button switches between cover and words. Stop leaves the
  queue intact. Pull down or tap the down arrow to close the player.
- The [speaker button](outputs.md#on-android) shows the current output
  by name, including in Search, on album pages and in Now Playing. Tap
  it to move playback. The gear opens Settings, where **Playback options**
  gives access to Single, Consume, ReplayGain and the sleep timer even
  while stopped.
- **Volume keys** adjust the selected speaker when a track is loaded.
  When the phone is the speaker they adjust its media volume.
- **Outside the app**: a home-screen widget and a quick settings tile play,
  pause and skip.

Page transitions, the slide into Now Playing and the fade between
cover and lyrics follow Android’s animation duration setting.

## melody-cli

For scripts, key bindings and status bars. It finds the engine like the
others do: `--server`, `$MELODY_SERVER`, the one on this machine, or one on
the network (`--engine NAME` if there are several). An engine on the network
wants its password: `--password`, `$MELODY_PASSWORD`, or kept in a file with
`--password-file FILE` or `$MELODY_PASSWORD_FILE`, as melodyd reads its own.
`melody-cli help` lists every command, `melody-cli help COMMAND` says one in
full; bash and zsh complete commands, their words, and the speakers, lists,
layouts and engines the engine names.

```sh
melody-cli status
melody-cli current                    # "Artist - Title", or nothing when stopped
melody-cli current --format '%artist% — %title% \(%playback_time%/%length%\)'
melody-cli find 'genre IS jazz SORT BY %date%' --format '%date% %artist% - %title%'
melody-cli play album doors 1967      # every word must match
melody-cli insert track riders storm  # plays after the current track
melody-cli lists                      # the engine's lists, saved and working
melody-cli lists road trip            # one list's tracks
melody-cli list create Sunday         # a new working playlist
melody-cli --keys lists               # playlist IDs for editing
melody-cli list add ID /music/a.flac  # path on the engine
melody-cli list rename ID Sunday mix
melody-cli list save ID               # give the playlist a file
melody-cli queue                      # the queue, what plays marked
melody-cli upnext                     # Up Next, in the order it plays
melody-cli play list road trip        # one of them, by name or its words
melody-cli dynamic                    # the engine's dynamic playlists
melody-cli play dynamic random album  # one, picked and played by the engine
melody-cli outputs                    # list speakers
melody-cli status                     # check the engine’s queue
melody-cli output "Pixel 10 Pro"      # move the current queue to the phone
melody-cli rating 8                   # what plays, 1-10; 0 clears
melody-cli albumrating 9              # its album
melody-cli cover --size 512 /tmp/cover.jpg  # its cover, 512 pixels across at most
melody-cli lastfm love                # on Last.fm, with the engine's account
melody-cli listenbrainz love          # on ListenBrainz, by its recording id
melody-cli replaygain album doors 1967  # measured and written by the engine
melody-cli --json watch               # a line each time something changes
melody-cli watch --all                # the same, for whichever engine plays
```

`current` and `find` print tracks as the engine formats them, with a
[tkfmt-1](title-formatting.md) expression given by `--format` -- the language
Melody formats with. The engine has each track's whole library row, so
every tag is a field (`%replaygain_track_gain%`, `%genre%`, `%composer%`, ...),
the technicals come through `$info(codec)`, `$info(samplerate)`,
`$info(bitspersample)`, `$info(channels)`, and `%path%`, `%length%` and
`%rating%` (1-10; absent when unrated) are there too. `current`
adds `%playback_state%`, `%playback_time%` and `%playback_remaining%`.
`find` takes a [Melody query](query-language.md) -- plain words, or
`artist IS "Alice in Chains" SORT BY $num(%tracknumber%,2)` -- and prints a
line for each track, in the query's order; `--keys` adds a tab and each
track's key for `add --key`. There are no
optional `[...]` sections; `$if(%date%, \(%date%\))` does that, and a literal
`(`, `)`, `,`, `$` or `%` is escaped with a backslash. Stars:

```sh
melody-cli current --format '%artist% - %title%$if(%rating%, $repeat(★,$div(%rating%,2))$if($mod(%rating%,2),½))'
# Songs: Ohia - Farewell Transmission ★★★½
```

There's a bar widget for DankMaterialShell built on these in
[`packaging/dms/melody`](../packaging/dms/melody/), and
[`packaging/rofi/melody-rofi`](../packaging/rofi/melody-rofi) picks an album (or,
with `melody-rofi tracks`, a track) in rofi and puts it in Up Next, adds it to
the list that plays, or replaces that list and plays it (`melody-rofi tracks
--engine gemenon` for a particular engine).

`melody-pick` does the same without rofi -- on macOS too -- with the
window's own Quick album picker, in a window of its own:
`melody-pick` for albums, `melody-pick tracks` for tracks, and `melody-cli`'s
engine options (`--engine gemenon`, `--server HOST:PORT`, `--local`). Enter
adds, Shift+Enter replaces and plays, Ctrl+Enter plays next,
Ctrl+Shift+Enter adds to Up Next, Escape leaves. Bind it to a key.

On DankMaterialShell, `melody-dms` (it comes with `melody-cli`) is the same
picker in the shell's own launcher, through `dms dmenu`: `melody-dms` for
albums, `melody-dms tracks` for tracks, `melody-cli`'s options after them,
and the same keys. The list is kept between runs until the library
changes, as `melody-rofi` keeps it. On niri:

```kdl
binds {
    Mod+M { spawn "melody-dms" "--engine" "gemenon"; }
    Mod+Shift+M { spawn "melody-dms" "tracks" "--engine" "gemenon"; }
}
```

## melody-musiclist

Every album of an engine's library with its rating, as one sortable HTML
page, copied with `scp` to where a web server serves it. It asks the engine
through `melody-cli`, so it needs that and Python. Configured in
`~/.config/melody/melody-musiclist.toml` (or the `melody-musicpage.toml` of
earlier releases); the first run writes one to fill in:

```toml
[engine]
name = "gemenon"        # or server = "HOST:PORT"; neither: this computer's
password_file = ""      # for a TCP connection

[upload]
host = "webhost"
path = "/srv/http/list"
```

An album's computed rating is the mean of its tracks' ratings, once at least
70% of them are rated. `melody-musiclist --output page.html` writes the page
and uploads nothing.

## When something doesn't work

- **The engine cannot open its database.** The local socket stays available
  so Melody can show the error. Check the engine log and the permissions
  on its state directory, then restart the engine after fixing the problem.
- **The engine isn't found by name.** Multicast DNS needs 5353/udp between
  the machines and doesn't cross a Docker bridge (use host networking).
  Connecting by address always works.
- **"Could not play: …"** is the engine's own reason: an output it couldn't
  open, a file it couldn't read.
- **An output shows as offline.** Check the agent's log. Each line names the
  engine it's about. For a UPnP output, check that multicast SSDP is allowed
  on the LAN and that the renderer can reach the engine's HTTP stream port.
- **Converted tracks** are kept in `transcodes/` in the engine's state
  directory. Deleting that folder is safe.
- **"… speaks protocol 2; this Melody speaks protocol 1"**, or **"…'s
  melodyd is older than this Melody"**: the engine and the client are
  of releases too far apart. Update the side the message names.
  Within 1.x any client works with any engine, without what an older engine
  lacks.

## Going back to an older melodyd

A `melodyd` opens a database only at its own schema version; one made by a
newer release is refused ("created by a newer application version"). Keep
the `lists.sqlite` of the release you go back to, or start that release
with an empty state directory.
