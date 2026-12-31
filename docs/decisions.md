# Decisions

The rules behind Melody that the code does not explain by itself, and that a
change could break without anyone noticing: formats and stored data, the
safety of files, and things deliberately not done. How the system is built is in
[architecture.md](architecture.md); how to work on it is in
[AGENTS.md](../AGENTS.md).

Add an entry only for a choice that is hard to reverse or easy to undo by
mistake, and say why. Change or remove an entry when the rule changes; this file
keeps no history. The decision records it replaces are in git, at the commit
before their removal: `git log --diff-filter=D -- docs/adr`.

## Shape of the system

- **One engine owns a library and all file work; every client asks it.** See [architecture.md](architecture.md), "The rules". The window's own converting is the one exception, because its result lands on its computer.
- **One engine per state directory, held by a lock.** Two would both play and write it.
- **An engine is known by its id, not its name or address.** Those change, and one engine has several addresses.
- **melodyd is found beside the program or through `MELODY_ENGINE`, never in `PATH`**, because another program there may have the same name.
- **`melodyd.conf` is strict**: an unknown or repeated key stops the start, so a typo is never a silent default.

## Lists and identity

- **An entry's identity is not a track's.** An entry id names one slot in one list, so the same track can be there twice. Code that rebuilds a row must keep it.
- **Entry ids are unique within a list and left out of equality.** A copy is a new entry.
- **Paths stay raw bytes in SQLite, M3U8 and on the wire.** Escaped or lossy text is for showing only, because Linux paths need not be UTF-8.
- **A list belongs to the engine that has its files**, because a path means a file only there. Up Next holds one engine's tracks for the same reason.
- **No path is translated between machines.** There is no mount setting: another engine's files are reached through it, speakers always stream, and this computer's files reach the library by being sent (`files.send`), not moved through a share. A mapping made every setup a puzzle and every path a guess.
- **A playlist and a tab are two lists.** Opening a playlist copies it into a tab, and only Save writes the tab over it: a tab was once the playlist itself, so tidying up a tab emptied the playlist, and every tab ever closed stayed among the playlists. A tab's list is on its engine too, whose queue follows it by its ID, and is deleted when the tab is closed.
- **Lists travel as edits against a revision.** A stale revision is refused whole as `conflict`, so two clients never overwrite each other.
- **A saved list is its file in the playlist folder.** Its style of paths is kept, and `#MELODY-LIST:` and `#MELODY:` carry what a playlist cannot say; other players skip them, so they must stay comments.
- **A missing playlist folder drops no list, and a chosen folder is never made**, because a share may not be mounted. Deleting a list moves its file to `.deleted/`.
- **The playlist folder is read leniently; an explicit M3U8 import is strict and all or nothing**, because the folder holds other programs' files.

## Files: writing and undo

- **Nothing is written without a plan that was previewed and is checked again.** A file that changed since is refused, never merged or overwritten.
- **Write a copy beside the file, verify it, then publish it by rename.** A crash then leaves the old file or the new one.
- **In place only when the length stays the same**, the bytes are outside the audio and the replaced bytes are saved and journaled first. Otherwise a copy.
- **The journal record is durable before the files change** (`synchronous=FULL`). The library index may use `NORMAL`, because a scan rebuilds it.
- **A failure or a crash restores the original; ambiguous evidence is kept** as `needs_reconciliation`. Recovery never guesses and never deletes what it does not recognise.
- **A new tag write must prove it kept what it did not change**: audio and foreign data compared in each format's own way, MP4 chunk offsets, Ogg packets and covers included. Without that proof a format is not writable.
- **Symlinked and hard-linked files are refused**, because a rename would break the link.
- **Moves never replace a file that is there**, and follow no symlinked folder.
- **A moved album takes its covers, CUE sheets, playlists, logs and checksums, and a track its sidecar and lyrics**, the sheet's FILE names rewritten and every other byte kept.
- **Emptied folders go only below a top folder**: one with a `.nodelete`, a music folder or a move destination. Below none only the files' own folder goes, never a parent, because nobody said the parent may. The mark is a file and not a setting, so that it is where the folder is, for every engine. Only a person makes or deletes one: Melody reads it, so a mark always means somebody wanted that folder.
- **Undo copies live only while the tagger that made them is open.** Nothing is retained or checked at start, because checking old copies once held an engine's start for minutes.
- **Undo is by renames and is refused when the file is no longer what was written.** It needs no atomic exchange, so it works on NFS and SMB.
- **Inodes are not compared where the filesystem invents them** (SMB, FUSE, some renames). Use `core::same_file` with the path, or the descriptor for an open file; elsewhere another inode is another file.
- **A refused owner, mode or lock is not a failure**: shares decide these, and the revision check is what keeps a write safe. Melody's own password files still fail.

## Tags and ratings

- **Every format has an explicit mapping; names that look alike are not the same field.** `ALBUMARTIST` and `ALBUM ARTIST` stay apart, because guessing would edit the wrong tag.
- **The only paired spellings are the totals**: `TOTALTRACKS`/`TRACKTOTAL` and `TOTALDISCS`/`DISCTOTAL` are one field, both written where the format has both.
- **Multiple values stay an ordered list**, never split or joined: the separator may be part of a value.
- **Empty values are dropped from any file being written**, and the plan shows it.
- **The tag grid's first rows are only shown, never a write's baseline.** A plan comes from the file's own tags, because the index lacks native names.
- **Providers and scripts only propose.** Edits go through the visible draft; Apply writes what the grid shows and runs nothing hidden.
- **Rename or move without Save tags uses the tags in the files**, not the unsaved edits.
- **A rating is 0-10, 0 meaning unrated and stored as nothing.** Stars are only drawing; half stars must survive.
- **Ratings are keyed by a hash of tags, not by path**: album artist, album, title and track number; albums by artist, album and year. Changing the hash or its fallbacks loses every stored rating. A retagged file takes its ratings to its new identity when the library reads it again; the old identity keeps them while another file still has it.
- **The library's rating is the authority; tags are copies.** Writing is opt-in as `FMPS_RATING` (plus `POPM` in MP3, with a fixed byte table other players share). A rating in a file wins only when it changed since it was last read, so clearing one is not undone by an old tag.
- **The backup rating tag is written and never read**, so two tags never disagree.
- **Ogg covers are written only if every stored cover can be read back**, because an older `COVERART` would be lost.
- **No cover is found by searching Bandcamp; it is reached from MusicBrainz links**, because a wrong cover is worse than none.

## ReplayGain

- **A scan never changes audio.** Every decodable format can be scanned; results that cannot be embedded go to a sidecar.
- **The reference is -18 LUFS, measured at the source's own rate.** Album loudness is measured over the programme, not averaged, and an incomplete album gets no album gain.
- **Opus uses `R128_*`** (Q7.8, -23 LUFS, relative to the header gain, no peaks). When present, they win over `REPLAYGAIN_*` in the same file.
- **CUE tracks keep their gain in the sheet as `REM REPLAYGAIN_*`**, all other bytes unchanged, the form other players read.
- **`<file>.tkmeta` is versioned, strict JSON; unknown keys fail.** It is matched by size and time, without inode, so it survives a copy; a stale one is ignored.
- **A gain the entry carries (from a sidecar or CUE sheet) wins over the embedded one** at playback, because it belongs to that part of the file.

## Conversion

- **FFmpeg writes the audio, the tag layer writes the tags**, then everything is reread and must match, or the output is discarded.
- **Loudness tags are always stripped from converted files**: the signal may have changed.
- **Permanent gain is off at every start and preset, and confirmed each time**, because it cannot be undone by deleting tags.
- **The tagger's Convert keeps the source and replaces nothing.** If one file fails, no other Apply action runs. The files are made in a folder of the engine's own and are among the music only once Apply puts them there: made beside the originals, a refused Apply left them behind, and they blocked the next one.

## Library and schema

- **One schema script and a chain of automatic upgrade steps.** A schema change edits the script, bumps the version and adds its step at the end; an engine updated after skipped builds runs every step it missed. Steps are cut only deliberately, replacing `tests/fixtures/state-schema-oldest.sql`. Until 2026-12-08 only the step from the version before was kept, and a user who skipped a build had an engine that would not start.
- **An engine whose database will not open stays up and says why** -- in `engine.info`'s `problem` and to every other request -- rather than exiting into a restart loop that no window can explain.
- **Removing a library folder keeps when its tracks were added** (`local_library_departed`, by path), so adding it back restores the newest albums. Ratings are kept by content anyway.
- **The index is a cache; files are the truth for tags.** Queries read it only and never the filesystem. Exceeding a field limit is an error, or `MISSING` would answer wrongly.
- **In the index, a file is unchanged when its size and time are.** Device and inode are left out, or a remount rereads the whole library.
- **A missing file is dropped only when the folder above it is on the mount it was found on.** An unmounted share must never empty the library. melody-watch sends no deletions when over half of its files seem gone.
- **Hidden files, hidden folders and symlinks below a library folder are not scanned**, and folders may not overlap, because a file must have one owner.
- **Listening history is keyed by physical source (path and revision), plus the range or subsong**, not by tags as ratings are. Engine writes and moves link the new file to the old source in the same transaction.
- **A listen is half the track or four minutes, only over 30 seconds**, counted once; pauses and seeks earn nothing.
- **Presets are Melody's (`presets.sqlite`), never an engine's.** A request carries the layout or encoder it needs.
- **Dynamic playlist rules are the engine's; shipped ones keep fixed `shipped:` ids**, because lists continue with a rule by its id.

## Protocol and versions

- **One JSON object per line, readable with `nc`.** No binary framing and no code generator, because it must be written in C++, Go and Kotlin.
- **Every change raises `protocol_level` in the same commit and is listed in** [protocol-levels.md](protocol-levels.md). A client refuses an engine below its level, so there is no compatibility code.
- **The Unix socket is trusted; every TCP and WebSocket peer gives the password**, loopback included, because any local user can reach it.
- **The engine has no TLS.** A VPN or reverse proxy does that.
- **Unauthenticated peers get no events and 1 MiB lines; admitted ones 64 MiB.**
- **Stream URLs open little**. An agent's token opens only files held by the player currently assigned to that agent, a ticket one library track for an hour. UPnP renderers never get the token.
- **A job's outcome goes to the client that asked**; others hear only that it finished: they can be large.
- **An engine fetches only its fixed list of metadata hosts over HTTPS**, so a client cannot use it as a proxy. Service keys stay readable by the owner only.

## Playback and outputs

- **One player per engine.** Each client controls the same playback.
  Switching speakers changes the output and keeps the queue, position
  and Up Next. Playlist identities belong to the engine, so selecting
  a speaker never changes which playlist a client edits.
- **Outputs implement `audio::Audition`; the player decides everything.** An agent is a device without a queue, so nothing can fall out of step.
- **The audio callback never allocates, locks, decodes or does I/O.**
- **Positions are samples on one contiguous timeline**, not container timestamps, because gapless and CUE ranges need exact boundaries.
- **A lost output leaves playback paused on it.** Only an explicit play
  request can fall back to the requesting device. The engine checks that
  the selected speaker is still offline before switching, so a stale
  client cannot move music away from a working speaker.
- **Volume and ReplayGain mode belong to the output and the engine keeps them.** A client never sends its own setting on connecting, or it overwrites another's.
- **UPnP plays at unity gain**, because stepping the renderer's volume fights the user.
- **Agents get parts of a file as a converted track of their own**, so they need no knowledge of CUE sheets. Transcodes are whole cached files, because seeking, length and gapless need one.
- **Restoring never starts sound**, and a changed file is not resumed.
- **Multi-room playback in sync is out of scope.** Listening together is one timeline on its server's clock, and a listener's own copy comes first.

## Formatting and queries

- **`tkfmt-1`, `tkq-1` and `tkcapture-1` belong to Melody.** No foobar2000 or Picard compatibility. A stored expression never changes meaning: extend only with syntax that failed before, otherwise start a new dialect.
- **Expressions have no side effects.** Pasted Picard scripts become typed steps, and only those are saved.
- **A malformed query is an error, never a word search.** `HISTORY(name)` is explicit, so `playcount` stays a tag.
- **`linux-v1` and `portable-v1` file naming are versioned**, because changing one would rename existing libraries.
- **Exported formats keep their old names** (`trackbench-…`, `trackknife-…`), as do the artwork hash domain and the `.trackknife-` work files; renaming them breaks old exports or recovery.

## Plugins

- **A plugin is a program run with JSON, never code loaded into Melody.** There is no ABI to freeze and a crash cannot take the window down.
- **Off until the user enables it, and run only by the window.** The engine runs nobody's plugins.
- **Melody draws what a plugin answers**: no HTML or widgets, web links only. Unknown keys make it unusable.
- **`melody://` links that download or fill a list work only from within Melody**, because a web page can open such a link.

## Licence and dependencies

- **`GPL-3.0-only`, with an SPDX line in new files.** New dependencies must be compatible and keep their notices.
- **The engine and its libraries do not link Qt**, so it runs headless. The Qt part of `musicbrainz` is the window's; the engine links `MusicBrainzCore`.
- **Builds fetch nothing from the network.** Playback and conversion use libraries, not an `ffmpeg` process.
- **`melody-together` is the one Go program**, so it copies to a server as a single static binary.
