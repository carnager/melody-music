# Protocol levels

`engine.info` answers `protocol` and `level`. The protocol is 1
for all of 1.x; the level goes up with every release that adds to it, and
each level's additions are listed here, newest first. A client compares the
engine's level with its own: an engine at its level or newer is used, an
older one is not -- the client says once that it is older and to update it,
as it does for another protocol. Every user runs the latest of both, so no
client keeps a path for what an older engine lacked.

## Protocol 1

### Level 59 (2027-01-02)

Tracks of the queue that Random plays one after another.

- `playback.link {entries}` and `playback.unlink {entries}` join
  entries of the queue and part them, and answer the state.
- `playback.links -> {groups: [[entry]]}`. `queue_revision` moves when it
  changes.

### Level 58 (2027-01-01)

The engine fetches missing artist images unasked.

- `metadata_services.set` takes `artist_image_fetch`, on unless turned off, and
  `metadata_services.status` answers it.
- `artist_images.fetch` and the event `artist_images.fetching` say `{running,
  done, total, fetched}`, of the artists looked at this time. `on` is gone.

### Level 57 (2027-01-01)

A tab and a playlist are two lists. One of kind `working` is a tab's, one of
kind `saved` a playlist, and neither becomes the other.

- `list.open {id, as?, revision?}` copies a playlist into a working list: a new
  one, named `as` if given, or the one there is at `revision`. It answers as
  `list.get` does, with `playlist: {id, revision}`.
- `list.store {id, name, playlist?, revision?}` copies a list into a playlist:
  a new one, or `playlist`, which has to be at `revision` when that is given.
- `list.edit` has no `kind` any more, and `list.save` refuses an `id` of the
  other kind.
- `list.play` of a playlist loads a copy: `list` is null in `playback.state`
  and `playback.queue`, and `playlist` names it. Of a working list, the queue
  follows it as before.
- `playback.replace_queue` takes `playlist`. `require_empty` is gone.

### Level 56 (2027-01-01)

The engine fetches missing artist images by itself, whoever asked.

- `artist_images.fetch {on?} -> {running, done, total, fetched, existing,
  missing, failed, cancelled, error}` starts or stops the fetch of every
  library artist's missing photo, or only answers how it stands. It does not
  end with the client that started it, and an engine stopped in the middle goes
  on with it when it starts again.
- `artist_images.fetching`, with the same, is broadcast while it runs and once
  it ends.
- The job `artist.fetch_missing` is gone.

### Level 55 (2026-12-31)

The tagger converts the tracks of a CUE sheet.

- `convert.apply` with `held` takes `tracks` in place of `paths`: `[{path,
  stream?, subsong?, start?, end?, tags?}]`. A track with any of the middle
  four is that part of its file, in samples, and needs `tags`, the metadata
  document its file gets; a whole file has none, its own are read. The answer's
  `files` are the tracks' in the order asked. A part is named by its number and
  title, after the file's name where the folder holds parts of several files.
- A `replaygain.apply` item whose `stream`, `subsong`, `start` or `end` is not
  a whole number is refused.

### Level 54 (2026-12-31)

A CUE sheet's tracks keep what else the sheet says of them.

- A list's item, and one `files.open` answers, can carry `fields`: an object
  of texts by name, `TRACKNUMBER`, `DISCNUMBER`, `TOTALDISCS`, `GENRE`,
  `COMPOSER` and `ISRC`. Other names are ignored. Only a CUE sheet's track has
  them; any other's are its file's tags.

### Level 53 (2026-12-30)

A MusicBrainz server of one's own.

- `metadata_services.set` accepts `musicbrainz_server` (string, empty for
  musicbrainz.org), and `metadata_services.status` answers it. The engine asks
  it wherever a `musicbrainz.fetch` or a lookup of its own names
  `https://musicbrainz.org/ws/2/`: clients go on naming that.

### Level 52 (2026-12-29)

A `.nodelete` is only read.

- `folders.tops {folders}` -> `{tops: [path | null]}`: the top folder of each,
  in place of level 51's answer.
- A path plan's `folder_top` and the issue `folder_top_unusable` are gone.

### Level 51 (2026-12-29)

What a move leaves empty is cleaned up to a top folder.

- `folders.tops {folders}` -> `{choices, top, differing, none_possible}`: for
  files in `folders`, the folders that can be their top folder, nearest first,
  and the one that is now -- null for none, or with `differing` when it is not
  the same for all. `none_possible` is false below a music folder or a move
  destination, which always is one.
- A path plan (`paths.preflight`, `preparation.apply`) takes `folder_top`: the
  top folder chosen, marked with a `.nodelete` before anything moves; an empty
  path, none; null, as it is. Where it cannot be marked the preflight answers a
  blocking `folder_top_unusable`.
- `preparation.apply` answers `removed_folders`.

### Level 50 (2026-12-29)

A kept list asks what its files are.

- `catalogue.technicals {paths}` -> `{technicals: [[codec, sample_rate, bits,
  channels] | null]}`, one for each path in the order asked: an indexed track
  from the index, any other file read from its file and not indexed. Null for
  one that cannot be read; zero for what is not known.

### Level 49 (2026-12-28)

What the tagger converts is held by the engine until it is put in place.

- `convert.apply` takes `held`, in place of `to`, `layout` and level 38's
  `beside`, which is gone: a new id the asker makes. The files are converted
  into a folder of the engine's own, named as they would be beside their
  originals -- with a number where both names are taken. The answer's targets
  are the files there, to be tagged and moved as any file is. If one of them
  is not converted, or the job is stopped, none is held.
- `convert.discard {held}` -> `{}`: what is left under the id is removed.
  An engine that starts removes all of them.

### Level 48 (2026-12-25)

- The `artist.set_image` job accepts `{artist, image}` and returns
  `{result: {}}`. Send a base64-encoded image up to 16 MiB decoded, or
  `null` to restore automatic selection. The engine broadcasts
  `artist_image.changed {artist}` after saving or clearing the choice.
- `artist.image` and `catalogue.artist_artwork` prefer the chosen photo
  for that library artist name. The former reports `source: "custom"`.

### Level 47 (2026-12-23)

[Playing when a speaker is offline](outputs.md#when-a-speaker-goes-offline).

- `playback.play`, `playback.resume`, `list.play` and `dynamic.play` accept
  an optional `fallback_output` ID. For an explicit start, the engine keeps
  an online selection or switches to the named visible, online output.
  Omit the field to leave routing alone. An empty ID asks for a choice if
  the selected speaker is offline. Loading with `start: false` ignores it.
- A switch adds `output_switch: {from, to}` with the speakers’ display
  names to the reply. If neither output is available, the reply is
  `{choose_output: true}` and the request does not start playback.
  For an asynchronous `dynamic.play`, these fields are in the requesting
  client’s `job.finished` outcome.

### Level 46 (2026-12-21)

[One output per engine](outputs.md). All clients address the same player.

- `outputs.select {id}` switches that player to the chosen speaker.
  `outputs.control`, playback IDs and swap confirmations are removed.
  Output listings report the selected speaker and availability.
- `playback.state` and `playback.changed` identify the active playlist
  with `list`. Queue revisions and sequence numbers belong to the engine.
- Working and saved playlists keep the level 45 editing methods.
  `require_empty` applies to `list.play` only.

### Level 45 (2026-12-21)

[Shared playlists](playback-library-conversion.md#lists) and independent playback.

- `list.save` with `kind: "working"` creates a playlist without a file.
  Its expected revision is zero. Items can carry artist, album, album
  artist and date under `group` as in queue entries.
- `list.all`, `list.get`, `list.changed` and the revision-checked editing
  methods cover both kinds. `list.edit` with `kind: "saved"` promotes a
  working playlist in place. A saved playlist cannot be demoted.
- `list.play` accepts `start: false` to load a playlist without playing.
  A missing requested entry fails before replacing the current queue.
- `playback.state`, `playback.changed` and each output in `outputs.list`
  and `outputs.changed` include `list`, the playlist ID or null. Edits
  update every player following that ID. `list.delete` detaches those
  players and leaves their queues intact.

### Level 44 (2026-12-21)

Independent playback on one engine, superseded by level 46.

- `playback.*`, `list.play`, `dynamic.play`, `favorites.toggle`, `lastfm.love`,
  `listenbrainz.love`, `together.host` and `together.join` accept a string
  `playback`, defaulting to `main`.
  Playback replies and `playback.changed` identify the playback. Compare
  sequence numbers and queue revisions within that playback only.
- `outputs.list {all?, playback?}` marks the output of the requested playback
  as `selected`. Each output includes `playback` (empty if unassigned),
  `status`, `track`, `occupied` and an opaque `stamp`. On `outputs.changed`,
  match `playback` to the client's current ID. The event's `selected` is
  relative to `main`.
- `outputs.control {id} -> {playback}` returns the player assigned to the
  output, creating an empty one if needed. The client then requests
  `playback.state` with that ID.
- `outputs.select {id, playback?, source?, destination?} -> {playback}`
  moves music. An empty source targeting an occupied speaker takes control
  of the destination. Exchanging two occupied queues requires the reviewed
  `stamp` of each as `source` and `destination`. A stale review returns
  `conflict`. Refresh the output list before asking again.
- `playback.replace_queue`, `dynamic.play` and `list.play` accept `require_empty: true`.
  A second controller attempting to start music on a previously empty
  queue gets `conflict` if another controller has filled it.

### Level 43 (2026-12-11)

Library artist avatars: instant local/cached lookup, live change events, and batch fetching.

- `catalogue.artist_artwork {artist, size?} -> {image: base64|null}` returns an
  artist's local (`<Artist>/artist.*`, `<music_root>/.melody/artists/`) or
  engine-cached photo without making network requests.
- `artist.image` accepts optional `force` (bool) to retry past a negative cache
  entry, and resolves indexed `MUSICBRAINZ_ALBUMARTISTID` tags when queried by
  artist name alone.
- The `artist.fetch_missing` job walks library artists, skips those with a local
  or cached image, fetches missing photos with progress
  `{done, total, fetched, existing, missing, failed, current}`, and finishes
  with `{result: {total, fetched, existing, missing, failed, cancelled}}`.
- `artist_image.changed {artist}` is broadcast whenever the engine downloads a
  new artist photo so open library views update in place.

### Level 42 (2026-12-11)

Artist images resolved and cached by the engine, for every client and `melody-cli`.

- `metadata_services.set` accepts optional `fanart_key` (string, empty to forget),
  `artist_image_store` (bool: save fetched artist images in the music library),
  and `artist_image_location` (`"artist-folder"` or `"library-hidden"`).
  `metadata_services.status` adds `fanart`, `artist_image_store`, and
  `artist_image_location`.
- The `artist.image` job `{path?, artist?, mbid?, size?}` resolves an artist
  photo on demand -- checking `<Artist>/artist.*`, `<music_root>/.melody/artists/`,
  the engine's `<state_dir>/artist-images/` cache, and then fanart.tv, Discogs
  and Wikipedia -- and finishes with `{result: {image: base64|null, source:
  string|null, mime?: string}}`.

### Level 41 (2026-12-09)

Listens to ListenBrainz, or a server speaking its API.

- `listenbrainz.set_account {server, token, library_only?} -> status`: the
  engine checks the token with the server (`/1/validate-token`), then keeps
  the account and submits what it plays. Write-only: the token never comes
  back out.
- `listenbrainz.status -> {user, server, enabled, pending, message,
  library_only}`; `listenbrainz.set_options {library_only}`;
  `listenbrainz.clear` forgets the account and drops unsent listens.
- `listenbrainz.love {artist?, title?, recording_mbid?, loved}`: feedback for
  a recording, by its MusicBrainz id, else by artist and title; with
  neither, the one playing.

### Level 40 (2026-12-09)

Files sent into another engine's library; speakers always stream.

- `files.receive_ticket {path, size} -> {id, port}`: the engine takes a
  file at `path`, inside one of its library folders, not there yet. The
  bytes come as `PUT /receive?id=` on its stream port (`Content-Length`
  required; 204 when written), and `files.receive {id, sha256} ->
  {revision}` publishes them -- never over a file that is there -- and
  indexes them, or drops them when the digest differs.
  `files.unreceive {path, revision}` takes one back while it is as it
  came.
- The `files.send` job `{address, password, files: [{path, target}]}`:
  this engine sends its files to another, as above, answering `{sent:
  [{path, target, revision}], failed: [{path, reason}]}`; what is sent
  stays here.
- `files.outbox {folders?: [name]} -> {path}`: where the tagger moves
  files on their way to another engine, with the folders asked for made
  in it; `files.release_sent {paths}` removes them, in the outbox only,
  and takes them out of the working lists, but for the entry playing.
- An output agent registers no `files` and a source has no `path`: every
  agent plays from the engine's stream URL.

### Level 39 (2026-12-08)

What a library folder holds, and an engine that cannot open its database.

- `catalogue.roots` gives each folder's `tracks`: how many are indexed
  under it, what removing it takes out of the library.
- `engine.info` answers `problem` when the engine cannot open its database
  -- too old to upgrade, or from a newer Melody -- and every other request
  answers that as its error (`database`). The engine stays up saying so; a
  client says it and does not use the engine.

### Level 38 (2026-11-29)

The tagger's Convert, by the engine holding the files.

- The `convert.apply` job takes `encoder`, in place of `preset`: the
  encoder preset itself, as the asker holds it -- `{id, name, codec,
  container, extension, lossless, sample_format, artwork, version?,
  bit_rate? | vbr_quality?, sample_rate? | sample_rate_cap?, bit_depth?
  (16 or 24) | keep_source_bit_depth?}` -- checked as saving one is, and
  refused (`unsupported`) when the engine's FFmpeg cannot make it. A
  preset's rate and depth are what is made.
- `beside: true`, in place of `to` and `layout`: each file converted into
  its own folder, named as it is with the preset's extension -- or, that
  being the file itself or taken, with ` (preset name)` added -- the
  source left as it is and nothing that is there replaced; a file whose
  names are both taken is said in `problems`.

### Level 37 (2026-11-28)

Outputs named, hidden, ordered and given icons by the user.

- `outputs.list` and `outputs.changed` give each output's `name` as the
  user named it, `reported_name` as it calls itself, and `hidden`. A hidden
  output is left out unless it is the one playing; `outputs.list {all:
  true}` gives every output.
- `outputs.configure {id, name?, hidden?, icon?}` -> `{}`: a name of at
  most 100 bytes, empty or null for the output's own, refused (`conflict`)
  when another output calls itself so or was given it; hidden true or false;
  icon one of speaker, headphones, tv, computer, laptop, phone, car, radio,
  living-room, kitchen, bath, bedroom, office, garden, music, or empty or
  null for none.
- Each output also has `icon`: the name chosen, or empty.
- A client choosing an output by name asks for all of them and matches
  `name`, then `reported_name`, then `id`.
- `outputs.list` and `outputs.changed` give the outputs in the user's order;
  `outputs.arrange {ids}` -> `{}` sets it, first to last, outputs not named
  keeping their place after.

### Level 36 (2026-11-18)

An imported playlist is read by this computer's engine.

- `playlists.read {path}` answers `{entries: [{path, title,
  duration_ms?}]}`: an M3U8 file's entries, in order, repeats and missing
  files kept; an error for a file that is not a valid playlist.

### Level 35 (2026-11-18)

One ReplayGain round, in the engine, for every client.

- `replaygain.apply` takes `{items, grouping?, expression?, true_peak?,
  sidecar?, preview?}`: an item is an encoded path or `{path, cue?: {sheet,
  file, track}, stream?, subsong?, start?, end?}`, at most 100,000;
  grouping is `release` (the default), `discs`, `album`, `track` or
  `expression`. `paths` is gone.
- Its result adds `groups: [{album_artist, album, tracks}]`, `more_groups`,
  `track_only`, `unreadable: [{path, message}]`, `measured`, each track's
  `album_key` and `peak_kind`, and `applied` (what was written, as
  `metadata.apply` answers). With `preview`, only the groups and the
  unreadable files.

### Level 34 (2026-11-18)

Files and folders opened in a window are walked and read by this
computer's engine.

- `files.open {paths}` answers `{items, issues: [{path, reason}],
  truncated}`: a folder's audio files and CUE sheets, each sheet's tracks
  as items with their `logical` reference, `segment`, words and ReplayGain,
  the files a sheet names not again, any other file a bare item (`path`
  and `entry`) for the list to fill through `catalogue.read_tracks`. A
  sheet's track that is its whole file -- the only one in its `FILE`, from
  the start, as rippers write beside one file per track -- is that file, a
  bare item. At most 100,000 items.

### Level 33 (2026-11-18)

Every tab fills its rows from its engine.

- `catalogue.read_tracks {paths}` answers as `catalogue.cached_tracks`
  does, in the order asked: an indexed track from the index, any other
  file read from its file, as a scan reads it, and not indexed. A file
  that cannot be read is left out rather than failing the rest.
- The tracks of both carry `revision: [device, inode, size, seconds,
  nanoseconds]`, the file as it was read or indexed.

### Level 32 (2026-11-11)

A scan names the files it could not read.

- The `catalogue.scan` job's outcome carries `unreadable: [{path, reason}]`
  -- the first 1000 files it could not read, paths encoded, each with why.
  Absent when there were none; `failed` still counts them all.
- A track's description (`list.describe`'s and `catalogue.describe`'s
  `library`) carries `title`, `artist`, `album` and `date` as the library
  shows them, a tag absent: an untagged file is titled by its name, as in
  the library, rather than described with no title at all.

### Level 31 (2026-11-11)

The queue knows which auto queue it is.

- `playback.state` and `playback.changed` carry `dynamic_rule`: the id of
  the rule whose selection `dynamic.play` made the queue, or null. Kept
  through pause, seek, next and previous; null once the queue is replaced,
  edited, consumed to empty or the rule removed.
- `playback.queue` answers `dynamic_rule` beside `list`.

### Level 30 (2026-11-10)

Last.fm auto queues are the engine's.

- The job `dynamic.pick {rule}`: what a rule, saved or not, picks from the
  engine's library -- for a Last.fm rule, what Last.fm suggests that the
  library has, asked with the account given by `lastfm.set_session`.
  Reports `{done, of}` while matching; its outcome is `{paths, matched,
  unmatched}` (paths encoded), `{cancelled}` or `{error}`.
- `dynamic.play {id}` plays a Last.fm rule as a job and answers `{job_id}`;
  its outcome is `{playing, tracks}` or `{error}`. A tkq-1 rule is answered
  at once, as before.

### Level 29 (2026-11-10)

The auto queue rules are the engine's.

- `dynamic.rules` answers `{rules}`, the shipped ones first. A rule is
  `{id, name, shipped, source, query, artist, track, user, tag, limit,
  shuffle, group_by, groups, per_group}`; `source` is `rules` (a tkq-1
  query the engine runs) or a Last.fm source (`similar`, `loved`, `top`,
  `tag`) that Melody fetches (the engine, from level 30).
- `dynamic.save {rule}` answers `{rule}` as kept: without an id a new rule,
  named by the engine; with one, that rule replaced. A shipped rule is not
  changed.
- `dynamic.delete {id}`; a list continuing with the rule ends.
- `dynamic.adopt {rules}` answers `{adopted}`: the rules whose ids the
  engine does not know yet are kept, the others left as they are. Removed
  2026-11-17 with the hand-over it served.
- `dynamic.play {id}`: the queue replaced with the rule's selection from the
  engine's library, of no list, playing from its first track; answers
  `{playing, tracks}`. A Last.fm rule, or one that finds nothing, is
  refused.
- The `dynamic.rules` event, with every rule, as one changes.
- `list.continuation.set` takes `rule` as the rule's id, not a copy of it.
  An engine of an older level is not given rules by a newer window.

### Level 28 (2026-10-28)

The queue, Up Next and a list, shown as lines.

- `playback.queue`, `playback.requests` and `list.get` take `format`, a
  tkfmt-1 expression: each entry (each item) then has `text`, formatted
  with the library's row for its file as `catalogue.find` formats it, or,
  for a file the library does not index, with what the entry says of
  itself. `playback.requests` with a format answers the entries in full,
  as with `details`. An older engine ignores `format`.
- `playback.queue` answers `list`: the identity of the list the queue plays
  from, or null.

### Level 27 (2026-10-27)

Naming layouts are Melody's.

- `layouts.list` and `layouts.put` are gone: an engine keeps no naming
  layouts.
- The `convert.apply` job's `layout` is the layout itself, `{name?,
  directory, basename}` -- two expressions -- not a name.
- The `convert.files` job of level 26 is gone.

### Level 26 (2026-10-26)

Conversions by the engine on the asker's computer. Gone at level
27: Melody converts in its own process.

- The `convert.files` job `{items: [{item_index, source, selection, range?,
  destination, metadata}], options: {preset: {id, version, display_name,
  codec, container, extension, lossless, bit_rate?, vbr_quality?,
  sample_format, carries_artwork}, maximum_parallelism, target_sample_rate?,
  sample_rate_cap?, target_bit_depth?, keep_source_bit_depth, channels:
  keep|mono|stereo, gain: none|track|album, gain_preamp_db, artwork,
  artwork_edge}}`: each item converted to its destination with its tags --
  the folders made -- reporting `{item_index, completed_items, total_items}`,
  finishing with `{result: {items: [{item_index, source, destination, state,
  source_revision, issue}], cancellation_requested}}`, every item answered
  in order. Paths are encoded raw paths.

### Level 25 (2026-10-26)

The covers of lossy conversions fitted.

- The `convert.apply` job takes `artwork_edge` (default 1000): the cover a
  lossy output carries is at most that on its longer side, a JPEG where it
  was made smaller; 0 carries it as it is, as lossless output always does.
  An older engine ignores it and carries the cover as it is.

### Level 24 (2026-10-24)

A rescan of only some of the library.

- The `catalogue.scan` job takes `paths` -- encoded, the engine's own: only
  those are scanned. A folder is walked as a library folder is, what is no
  longer in it dropped and the rest of the library left as it was; a file is
  read as `catalogue.refresh` reads it; a path holding a library folder
  scans that folder whole. Its outcome answers `outside`, the paths in no
  library folder, when there are any. An older engine ignores `paths` and
  scans everything.

### Level 23 (2026-10-24)

Scrobbling only the library's tracks.

- `lastfm.set_options {library_only}` -> the status: whether only tracks
  this engine's library indexes are scrobbled and said to be playing -- not
  a file played from elsewhere, nor a stream. Love is not affected.
- `lastfm.set_session` takes `library_only` too, and `lastfm.status`
  answers it.

### Level 22 (2026-10-20)

A listening party.

- `together.party {party}` -> the state: the host makes its room a party,
  or ends it.
- `together.suggest {path}` -> `{id}`: a listener suggests a track of its
  library, its copy then sent.
- `together.vote {id}` -> `{voted}`: a listener's vote, or taken back.
- `together.remove {id}` -> `{removed}`: the host removes a suggestion.
- `together.state` and the event `together.changed` also carry `party` and
  `suggestions` -- `[{id, name, title, artist, votes, voted, ready}]`, most
  wanted first.

### Level 21 (2026-10-20)

Listening together, through a melody-together server.

- `together.host {server, password}` -> `{invite}`: a room on the server,
  made with its password; this engine its host, telling the room what it
  plays. The invite is `SERVER/rooms/ROOM#KEY`, for friends.
- `together.join {invite, name}` -> `{joined}`: into the room, as `name`;
  this engine plays the host's track from its own library where the host is.
- `together.leave {}` -> `{left}`: out of the room; as its host, closing it.
- `together.state {}` -> `{role, invite, listeners, track, message}`: `role`
  is "host", "listener" or empty; `message` says what is wrong, if anything
  -- a track not in this library, the room closed. Event
  `together.changed` carries the same when any of it changes.

### Level 20 (2026-10-19)

The folder chooser for an engine elsewhere.

- `folders.list {path?, links?}` also answers `linked` -- of `folders`, those
  that are links to a folder, listed only when `links` is true -- `home` and
  `roots`, the library's music folders: where browsing starts.
- `folders.make {path, name}` -> `{path}`: a new folder there; one already
  there is a conflict, a name with a slash refused.
- `favorites.toggle {path?, favorite?}` -> `{favorite, list}`: the
  track at `path` (the one playing when absent) into the saved playlist
  Favorites -- made with the first -- or out of it; `favorite` says which,
  else it turns over. `favorites.state {paths}` -> `{favorites: [bool],
  list}`: whether each is one.

### Level 19 (2026-10-19)

The saved playlists are the files in the engine's playlist folder.

- `playlists.folder {}` -> `{folder, default, chosen, style}`: the folder its
  playlists are in (null without one), the default -- Playlists in the first
  music folder -- the folder chosen (empty: the default), and how the files
  it writes name their tracks: `root` (relative to the music folder, as MPD
  names them), `playlist` (relative to the playlist) or `absolute`. Folders
  are encoded raw paths.
- `playlists.set_folder {folder?, style?}` -> the same: another folder --
  empty, the default -- or style. The lists are written to a new folder, and
  its files read.
- `playlists.sync {}` -> `{}` once the folder is read; the engine also reads
  it every few seconds.
- Every saved list is its file: `list.save`, `list.edit`, `list.rename`,
  `list.delete` and a move followed write it; a file another program put,
  changed or took away makes, changes or drops its list, with `list.changed`.

### Level 18 (2026-10-17)

- `catalogue.albums_added {albums: [{key, artist, album, date, folder,
  paths}]}`, an event: albums new to the library -- every track of each came
  after the engine started -- said once each when whole, no track of it
  having come for 30 seconds (`$MELODY_ALBUM_SETTLE_SECONDS`). An album that
  only grew is not new. A library's first scan dates its tracks by their
  files, so a library being made is not said album by album. Keys and paths
  are encoded raw paths. `melody-cli watch albums` follows it.

### Level 17 (2026-10-17)

Conversion where the files are, as `melody-cli convert` asks it.

- `convert.presets {}` -> `{presets: [{id, name, extension, available,
  detail}]}`: what the engine's FFmpeg can make.
- The `convert.apply` job `{paths: [file or folder], to, layout?, preset?,
  gain?, artwork?, dry_run?}` (`artwork_edge?` from level 25): the files and the audio files in the folders
  converted beneath `to` with the window's converter -- named by the
  engine's naming layout of that name, else kept below their music folder --
  tags and cover carried and verified, one there already passed over;
  reporting `{completed, total}`, finishing with `{result: {files: [{source,
  target, converted, error}], passed, problems}}`. All paths are encoded
  raw paths, the engine's.

### Level 16 (2026-10-17)

Undo copies only for a tagger, while it is open.

- `metadata.apply`, `artwork.apply` and `preparation.apply` take `keep_undo`
  (default false): kept, what the write replaced can be undone; without it,
  it is let go of once written. An older engine keeps everything within
  its limits.
- `backups.release {operations: [{kind, id}]}` -> `{released, error}`: the
  undo copies of those writes let go of; one with none kept is passed over.
- `backups.retention` and `backups.set_retention` are gone; a write is no
  longer kept within limits.

### Level 15 (2026-10-16)

Tabs are Melody's; only saved playlists live on the engine.

- `list.save` makes saved lists (`kind` defaults to `saved`); `kind:
  "working"`, there and in `list.edit`, is refused as `unsupported`.
  `list.from_query` makes a saved list. `list.draft` and `list.commit` are
  gone (no client used them).
- Schema 56 sets the working lists and drafts there were aside:
  `list.retired {}` answers `{lists}` as `list.all` does, `list.retired_get
  {id}` one with its `items`, `list.retired_drop {ids}` drops them once a
  client has dealt with them.
- `catalogue.describe {paths}` (at most 2,000): `{items: [{path, library}]}`,
  `library` as `list.describe` gives it, null for a file the library does not
  index.
- `catalogue.resolve_moves {items: [{path, revision}]}` (at most 2,000):
  `{items: [{path, moved}]}`, `moved` `{path, revision}` for a file this
  engine moved since it was at that path and revision, else null.
- `playback.edit_queue {list?, edits}`: the queue changed in place with
  `list.edit`'s edits -- a long queue sent in parts after
  `playback.replace_queue`, and a tab's edits after. An edit naming an entry
  the queue no longer holds leaves it out; an insert after one goes at the
  end. Answers `{queue_revision}`; refused as `conflict` when the queue plays
  another `list`.

### Level 14 (2026-10-16)

- `engine.info` says whether a service manager runs the engine: `service`,
  true when systemd handed it its socket or runs its unit. An
  older engine leaves it out, which reads as false.
- The engine's own `melodyd.conf`: `config.get {}` answers `{path,
  exists, settings, secrets, engines: [{name, settings, secrets}],
  from_flags}` -- a password is never sent, only named among `secrets` --
  and `config.set {changes: [{key, value, engine?}]}` sets each, a null
  `value` taking it out, all or none, checked as melodyd reads the file and
  written with the rest of it kept: `{path, restart, overridden}`.
  `engine.restart {}` answers, then stops the engine for its service manager
  to start again with what the file says; `engine.stop {}` stops it for good,
  exiting with 64, which melodyd.service does not restart after.

### Level 13 (2026-10-15)

- `playback.now_playing` answers what plays as fields, for a client that lays
  it out itself (Home Assistant's media card): `{track: {entry, instance,
  path, title, artist, album, album_artist, date, track_number, disc_number,
  genre, duration_ms, rating}}`, a field not known being null, or `{track:
  null}` when nothing plays. From the engine's library, or the queue entry for
  a file it does not index -- as `playback.format` reads them. Asked when the
  playing `entry` or `instance` changes; its cover is `catalogue.artwork
  {path}`. An older engine does not know the method.

### Level 12 (2026-10-14)

- A track's description -- `list.describe`'s `library` -- says when it, and
  its album's newest track, came into the library: `added`, `album_added`
  (Unix seconds, 0 when not known), for a list to show and sort by. An older engine says neither, and they read as not known.

### Level 11 (2026-10-14)

- The `catalogue.listened` event `{path}`: a listen was recorded for that
  file, so play counts and last-played times shown of it follow.
  An older engine records them without saying so.

### Level 10 (2026-10-11)

- A file-work result names what was written, not its tags: a commit
  (`metadata.apply`, artwork, publication, undo) no longer carries its
  `document`, nor a publication its `published_metadata`. Every file's tags
  made the result of a large Apply megabytes, past the 4 MiB a connection
  holds for its events, and the client was let go ("the engine closed the
  connection"). A client wanting the tags reads the files. An
  older client expecting them reads none and keeps the rows it had.

### Level 9 (2026-10-10)

- `catalogue.lyrics {path}` answers a track's lyrics, read where the files
  are: `{lyrics: {source, synced, lines: [{time_ms?, text}]}}`, or
  `{lyrics: null}` when it has none. An older engine does not
  know the method.

### Level 8 (2026-10-06)

- `agent.register` takes `report`: what the agent plays now, as its
  `audition.changed` reports say it. The same `instance` back after a drop,
  still on what the engine plays (or what it armed), is taken as it is --
  nothing loaded again. An older engine takes it up where it
  dropped.

### Level 7 (2026-10-05)

- A view's `catalogue.query` that names a file (`path`) answers the way to
  it -- its node at each level below `view_path` -- with `located: true`,
  for a client to locate a file in the view shown. An older
  engine answers the node's children and no `located`.

### Level 6 (2026-10-05)

- The protocol as a WebSocket at `/protocol` on the stream port (`--http`),
  for a client behind an HTTP proxy: one message in each text message, both
  ways, the password asked as on TCP; refused where the engine has no TCP
  listener with a password.

### Level 5 (2026-10-05)

- Playback states carry `requests_revision`, which moves whenever Up Next
  does -- added, reordered, played, cleared -- and `playback.requests
  {details: true}` answers the entries themselves with that revision, not
  only their identities. Without `details` it answers as before.

### Level 4 (2026-10-04)

- The `catalogue.changed` event `{paths, albums, everything}`: what changed
  in the library -- the paths re-read or dropped, the album keys they
  touched (a cover written names the albums of its folder), or after a scan
  or a change of folders, everything. An older engine says
  nothing; its clients see changes when they ask again.
- `files.missing {paths}` answering `{missing}`: which of these files are
  not there, looked for on the engine's machine.

### Level 3 (2026-10-04)

- `backups.location` and `backups.set_location {place: "engine"|"folder"|
  "beside", folder?}`, answering `{place, folder?, kept_in}`: where the
  engine keeps the files writes replace, moving every undo copy there when
  it changes. An older engine keeps them beside each file.
- Undo and a failed write's rollback no longer need an atomic exchange, so
  both work on NFS and SMB.

### Level 2 (2026-10-04)

- The `operations.undo` job: `{operations: [{kind: "metadata"|"publication",
  id}]}`, undone in the order given, answering `[{kind, id, from, to}]` or
  `[{kind, id, issue}]` for each.
- A publication that writes a new file keeps the source it replaced, and
  backups are kept within the retention policy rather than released at the
  engine's start: the journal ids `metadata.apply` and
  `preparation.apply` answer can be undone.
- `backups.retention` and `backups.set_retention {max_age_days?,
  max_writes?, max_gigabytes?}`: how long the files writes replaced are
  kept for undo; a lower limit lets go of the rest at once.

### Level 1 (2026-10-03)

The protocol as it stood when levels began,
among the latest of it

- `list.describe {id, entries}`, `list.draft {of}`, `list.commit {id,
  force?}`, `list.from_query {query, name, words?}` and the `draft_of` and
  `draft_base` of list summaries;
- `catalogue.select` and the selection fields of a list's continuation;
- `engine.info` answering `level` and `release`.

### Level 0

An engine that answers no `level`: anything from before 2026-10-03.
