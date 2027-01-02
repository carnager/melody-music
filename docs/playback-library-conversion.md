# Playback, lists and conversion

What the engine does when it plays, what can be done to a list, and how
Melody converts files. How the pieces fit is in [architecture](architecture.md);
the library itself is in [local library](local-library.md), requests that jump
the queue in [Up Next](up-next.md), and gain in [ReplayGain](replaygain.md).

## Playback

The engine plays; the window, `melody-cli` and the phone only ask it to.
Closing the window never interrupts playback, and an engine that restarts
restores its queue and position paused. [Changing speakers](outputs.md)
keeps the active playlist, position, modes, Up Next and continuation.
A file that changed or is missing is not resumed.

If reading or decoding a seekable HTTP stream fails, Melody tries once to
reopen it at the next sample. If playback still fails, Play reloads the
track at the last position heard.

On Linux, Melody sends the decoded speaker positions to PipeWire, which can
play surround audio on matching speakers or mix it down for stereo. When a
file omits speaker positions, Melody uses FFmpeg’s default for its channel count.

### Modes

The status bar and the Playback menu offer Repeat, Random, Album shuffle,
Single (`1`) and Consume (`C`). The engine keeps them; the window sends the
whole set together, so the buttons and the engine agree after a reconnect.

- **Repeat** loops the list. **Random** visits each entry once per cycle;
  Previous retraces the cycle. Tracks that belong together -- an intro and
  the song it leads into -- can be linked: select them in the list that plays
  and choose **Link tracks** from their menu. Random then plays them one after
  another in the list's order, and a bracket beside them shows it;
  **Unlink tracks** parts them again. Links are the queue's alone: playing
  another list forgets them, and nothing of them is written to a playlist, the
  library or the files. A linked track started by hand plays as any does.
- **Album shuffle** finishes the current album in list order, then picks
  the next album at random. Albums are grouped by album artist (artist when
  there is none), album and date; a track with no album is an album of its
  own. Random and Album shuffle exclude each other. It never reorders the
  list -- that is Edit › Shuffle albums, below.
- **Single** and **Consume** cycle Off, On, One-shot (`×`). Single stops
  after the current track, or repeats it with Repeat on. Consume removes
  played entries from the list and never touches the files; with Single it
  removes one entry and stops. One-shot switches itself off after one track.

Stop, and the end of the list, close the file that played, so it and its folder
can be deleted. Pause keeps it open.

Up Next requests play once, in order, and suspend these modes while they
play.

### ReplayGain at playback

Off, Track, Album or Automatic. Automatic is the window's choice, not the
engine's: it resolves to Track while Random is on and to Album otherwise, and
the engine is only ever told Track or Album. Album falls back to track gain
when an album has none; a track with no gain plays unchanged, or at the
"without gain" preamp. A matching peak keeps gain from clipping; without a
peak that protection is unknown. Mode and preamps belong to the output and
the engine keeps them; a client never sends its own on connecting.

### Buffer

Settings › Playback sets the buffer of the engine's own speakers: Responsive
(250 ms, starting at 50 ms), Balanced (750/100 ms, the default), Resilient
(2000/250 ms), or exact values. A change takes effect at the next track. This
is a safety buffer of decoded PCM, not a claim about device latency.

### Rules for the player

- Output is PipeWire on Linux and CoreAudio on macOS, behind one bounded PCM
  ring. The real-time callback copies prepared PCM, fills silence when the
  ring runs dry and counts the underrun; it never allocates, locks, decodes,
  does I/O or tells the UI.
- Gapless comes from the codec and container -- encoder delay, padding,
  FFmpeg's skip-sample data -- never from trimming silence.
- Positions are samples on one contiguous timeline, not container
  timestamps: a seek decodes from before the target (the codec's preroll)
  and trims to the exact sample, and CUE and chapter ranges end exactly.
- Container chapters become tracks only when they partition the whole
  duration exactly; any gap, overlap or partial table leaves the file one
  ordinary track. Alternate audio streams are never expanded on their own; a
  tracker module's songs (through libopenmpt) and a codec's subsongs are
  tracks of their own.
- An explicitly chosen sink that goes away pauses playback on it; it does not
  move to another device or room.

## Lists

A **playlist** is saved: it has a file in the engine's playlist folder, and
every client finds it under **Playlists**. A **tab** is what you work in. The
**queue** is what plays: the tab you pressed play in, or what was started from
a phone or `melody-cli`. A list can hold the same file twice. Each occurrence
has its own identity, so a player can follow it even when you change the order.

- **Opening a playlist** puts its contents into a tab. What you then add, move
  or remove changes the tab, and the queue if the tab plays, but not the
  playlist. A star after the tab's name says that it differs.
- **Save playlist** (Ctrl+S) writes the tab over its playlist. A tab that came
  from none asks for a name, as **Save playlist as…** (Ctrl+Shift+S) always
  does. If the playlist was changed elsewhere since it was opened, or the name
  is taken, you are asked before it is overwritten.
- **Close** ends a tab for good, and stops playback when it is the one
  playing. What was not saved is gone; a playlist it came from stays as it is.
- **Delete…** under Playlists removes a playlist for everyone on that engine.
  Its file moves to `.deleted/`. The tab opened from it, the current queue and
  the music files stay.
- Playing a playlist from the phone or `melody-cli` copies it into the queue.
  Editing the queue there leaves the playlist alone.
- Two clients can edit the tab that plays. Edits use the revision you saw: the
  engine refuses a stale one, and the desktop lets you resolve the conflict.
- Consume removes an entry from the remaining queue and leaves it in the tab.

### Editing a list

- **Undo list edit** (Ctrl+Z) and **Redo** (Ctrl+Shift+Z, Ctrl+Y) step
  through edits made in this window, including a move between tabs. The
  history does not survive closing Melody.
- **Edit › Sort list** sorts by Title; Artist / album / track; Album / track;
  Track number; Path; or a custom `tkfmt-1` expression, ascending or
  descending. Digit runs compare as numbers (2 before 10), case is ignored,
  and equal keys keep their order.
- **Reverse list**.
- **Shuffle albums** reorders the whole list by album, in a random album
  order, keeping each album's track order and duplicates. It does not
  restart the playing entry or change playback modes; turn Random off to
  hear the new order.
- **Remove duplicate entries** keeps the first entry of each exact source:
  the same path, logical track, stream or subsong and range. Different
  tracks of one file stay.

Each is planned off the UI thread from a snapshot, can be cancelled, is
abandoned if the list changes meanwhile, and becomes one undo step. None of
them touches a file.

**Find in list** (Ctrl+F; F3 and Shift+F3 for next and previous) searches
every value a row carries, its length, format and path, from the current row
on, wrapping round. It selects the match and changes neither the order nor
playback.

### M3U8 import and export

**File › Import M3U8 playlist…** makes a new list from a playlist read by this
computer's engine. Order, duplicates and missing files are kept. It accepts
UTF-8 with or without a BOM, CRLF, plain paths (relative ones against the
playlist's folder), percent-escaped `file://` URIs, and `#EXTINF` titles and
lengths. Remote URIs, other directives and malformed lines refuse the whole
import, with the line number. An import does not expand chapters, subsongs
or nested playlists.

**File › Export list as M3U8…** writes paths relative to the output folder,
titles and lengths; a name that cannot be a line is written as an escaped
`file://` URI. A list holding CUE ranges, chapters, streams or subsongs is
refused, with the row. Export makes a new file and never replaces an
existing one. Both can be cancelled and leave no partial list or file.

Saved lists in the playlist folder are read leniently and keep their style
of paths; see [decisions](decisions.md#lists-and-identity).

## Listening history and ratings

The engine that plays counts a listen after half the track or four minutes,
whichever comes first, for tracks over 30 seconds, once per play; pauses and
seeks earn nothing. The **Play count** and **Last played** columns show it, and
`HISTORY(...)` queries it ([query language](query-language.md#listening-history)).
History follows a file through the engine's own writes and moves.

Ratings are 0-10, drawn as five stars in half steps, and kept by the library,
keyed by a hash of album artist, album, title and track number. A retagged
file takes its ratings to its new identity when the library reads it again,
unless that identity has its own; the old identity keeps them while another
file still has it. Writing them into files as `FMPS_RATING` (and
`POPM` in MP3) is opt-in in Settings.

## Conversion

There are two ways to convert.

- **Convert…** on a selection opens the Convert window. The window converts
  in its own process, because the result lands on this computer. It reads
  this computer's files where they are, and downloads another engine's from
  it first, into a temporary folder removed afterwards.
- **Convert** in the tag editor is an Apply action done by the engine holding
  the files: it converts them into a temporary folder of its own, the editor
  then holds what was made, and the rest of Apply works on that and puts it in
  place, beside the originals or where it is moved to. A CUE sheet's tracks
  become files of their own (**Split into one file per track**).
  It is all or nothing: if one file fails, no other Apply action runs. The
  source is kept and nothing is replaced. Until Apply succeeds nothing is
  among the music, and Apply can be repeated without converting again; closing
  the editor throws away what was not put in place.

### What a conversion does

```text
decode the exact track (CUE range, chapter, stream or subsong)
  -> optional permanent gain -> resample / bit depth / channels
  -> FFmpeg encodes and muxes, with the cover
  -> the tag layer writes the tags
  -> reread: format, length, tags and cover must match
  -> rename into place without replacing anything
```

- FFmpeg writes the audio; the tag layer (TagLib) writes the tags. The
  finished file is reread and must match what was meant, or it is discarded.
- Every output is written as a hidden temporary beside its destination and
  renamed into place only after the check. An existing file is never
  replaced; two outputs of one run that land on the same path fail the second
  as a conflict. Cancelling or failing leaves no partial output and never
  removes a file that was there before.
- The source is checked before and after decoding; one that changed meanwhile
  fails its item.
- ReplayGain and R128 tags are always stripped from the output: the signal
  may have changed. Scanning the output for fresh values is not done yet.
- **Permanent volume adjustment** (Track, or Album with track fallback) bakes
  gain into the samples before resampling, read from tags, sidecars or R128
  comments; a matching peak keeps it from clipping. It is off at every start
  and preset, and Convert asks for confirmation each time, because removing
  tags cannot undo it. A file with no usable gain fails rather than
  converting at unity.
- Resampling can force a rate or cap it (downsample only); encoders that
  accept only some rates still decide, so Opus maps into its 48 kHz family.
  Bit depth can be 16, 24 or the source's, for encoders that store one
  (FLAC); going to 16 bits dithers. Channels: keep, mono or stereo.
- **Embed cover art** carries one cover per file: embedded pictures first,
  then a cover file beside it. In lossy output it is scaled down to the
  embedded-cover limit of Cover settings; lossless output carries it as it
  is. WAV carries none.

### Presets and destinations

Built-in encoder presets are WAV, FLAC, Opus 192 kbps, MP3 V0 and Vorbis q6;
each is probed against this build's FFmpeg and shown unavailable when its
encoder is missing. **New…** saves a preset of your own from the selected one
(built-ins never change), with a bit rate or VBR quality, sample rate and bit
depth; **Export…** writes one as JSON. Presets are Melody's, in
`presets.sqlite`, and the engine is handed the one a tagger Convert needs.

The Convert window writes below a destination folder (typed, or a saved
destination root), named by a `tkfmt-1` naming layout of folders and file
names, or **Mirror source folders**, which recreates each source's whole
folder path below the destination and keeps its file name. A track of a larger
file, such as a CUE sheet's, is named by its number and title there, after the
file's name where a folder holds several such files. Every target path
is previewed before Convert, beside the format the file is in and what it
becomes, each in its codec's colour in the Codecs layout.

The window counts the selection by format, and says when some of it is lossy
already: compressing that again costs quality, and making it lossless only
makes it bigger. **These files** decides for all of them -- **Convert anyway**,
**Copy unchanged** (the same bytes, under the name the layout gives, with the
extension they have) or **Leave out** -- and is remembered. They come first in
the list. A track of a larger file, such as a CUE sheet's, cannot be copied
alone and is converted. A file whose format its list does not know is looked
at first; Convert waits for that.

**Parallel files** runs 1 to 16 conversions at once (4 by default). The window
keeps the computer awake while it runs and lists only the problems.

Not available: one output holding several tracks as chapters, merging a
selection into one file, carrying more than one embedded image, and a DSP
graph. They are on the [roadmap](roadmap.md#3-album-conversion).

## Planned collection tools

On the [roadmap](roadmap.md#7-collection-maintenance), not built: integrity
scans, duplicates found by audio content, relinking missing files and album
completeness. Rules they must keep:

- An integrity scan tells a decode error, a checksum mismatch (such as a
  FLAC's audio MD5) and a missing checksum apart.
- Two lossy files are never called identical from their tags or length.
- Finding two copies of a recording helps someone review them; it never
  implies that one is safe to delete.
