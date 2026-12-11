# ReplayGain and loudness

The engine that holds the files measures them and stores the result; the
engine that plays applies the gain, on whichever of its outputs it plays. The
window only asks and shows. Measurement and proposals are one pipeline
(`src/loudness/replaygain.hpp`), so a gain is the same whichever screen asked
for it.

## Scanning

Two places start a scan:

- **Edit › ReplayGain…** on a selection opens a small window: choose the scan
  mode, **Preview groups** to see the album boundaries without measuring or
  writing anything, then **Scan and write tags**. The engine runs the whole
  round as one job (`replaygain.apply`): read, measure, plan, write. **Stop**
  before the write phase writes nothing; stopped while writing, what was
  already written stays.
- **The tag editor** has a ReplayGain scan in its side panel and a
  **ReplayGain** check in its Apply actions. There the results become
  ordinary draft edits in the grid, coloured like any other, and are written
  by Apply with everything else. **Skip existing** leaves albums alone whose
  files all have a gain already (tracks, for track gains only). After a scan
  the status line offers **Retry N failed** and **Export results** (CSV: title,
  path, loudness, track gain and peak, album key, album gain and peak,
  status, peak kind). **Loudness sources…** shows where each effective value
  comes from: the draft, a sidecar, a CUE sheet or the file's tags.

Scan modes, the same in both:

- **Albums by release tags** (the default): `MUSICBRAINZ_ALBUMID` makes an
  album; files without one fall back to album and album artist; files with
  no identifying tags get track gain only rather than joining an album they
  do not belong to.
- **Albums -- combine disc editions**: as above, but a trailing disc
  designator ("(Disc 2)", "CD2", "Vol. 2") is removed from the album text so
  a multi-disc release measures as one album.
- **Selection as one album**.
- **Track gain only**.
- **Custom album grouping…**: a `tkfmt-1` expression; equal non-empty results
  group, an empty result gets track gain only.

A scan never changes audio samples. Every format the decoder can read can be
scanned; whether the result can be embedded is a separate question (below).

## Measurement

- BS.1770 through libebur128, at the ReplayGain reference of -18 LUFS:
  `gain = -18 - integrated loudness`.
- Measured at the decoder's own sample rate, with no resampling, so the
  result does not depend on the output device.
- Album loudness is measured over the whole album programme, not averaged
  from the tracks. An album with a member that failed or was cancelled gets
  no album gain, and the problem is shown.
- Both sample peak and true peak are measured. **True peak as ReplayGain
  peak** (Settings › File operations › ReplayGain; also in the scan window as **Use
  true peak for clipping protection**) decides which one
  the `*_PEAK` values carry; sample peak by default. The sidecar and the CSV
  record which kind it was; tags and CUE `REM` lines cannot say.
- A CUE track, a chapter or a subsong is measured over its exact sample
  range.
- Files are decoded on a bounded pool (1-16 workers, one decoder each, so
  codec threads do not multiply). A failure is the item's own; the others go
  on.
- Every result is tied to the file's revision as seen before decoding and
  checked again afterwards. A file that changed gets no stale value.

## Where gains are stored

| What was scanned | Where its gain goes |
|---|---|
| A whole file with a proven tag writer | `REPLAYGAIN_TRACK_GAIN/PEAK`, `REPLAYGAIN_ALBUM_GAIN/PEAK` in its tags |
| An Opus file | `R128_TRACK_GAIN`, `R128_ALBUM_GAIN` (RFC 7845: Q7.8 dB, -23 LUFS, relative to the header's output gain, no peaks) |
| A CUE track | `REM REPLAYGAIN_*` lines in the sheet, every other byte of it kept |
| A chapter, subsong or other range of a file | the file's `.tkmeta` sidecar, keyed by stream, subsong and sample range |
| A whole file without a safe tag writer (WAV, AIFF, APE, ...) | the file's `.tkmeta` sidecar, as a whole-file entry |

**Keep audio files untouched -- store in sidecar files** (in the scan window;
**Store scan results in sidecar only** in Settings › File operations ›
ReplayGain) sends every non-CUE
result to the sidecar, Opus included. CUE tracks keep their gains in the
sheet in every mode.

`<file>.tkmeta` is versioned, strict JSON beside the audio file. It is
matched to the file by size and modification time, not inode, so it survives
a copy; a sidecar written for another state of the file is stale and
ignored.

Writes of tags, CUE sheets and sidecars go through the same write plan as any
tag edit ([metadata and files](metadata-and-files.md)): previewed, checked
against the revision, journaled where they replace existing data, and
undoable while the tagger is open.

When reading, `R128_*` in an Opus file are lifted 5 dB onto the ReplayGain
scale and win over `REPLAYGAIN_*` in the same file.

## Playback

The ReplayGain button beside the transport chooses **Off**, **Track**,
**Album** or **Automatic**; **Preamp…** there and Settings › Playback hold the
two preamps (up to ±20 dB): one stacked on the gain of a track that has one,
one applied alone to a track that has none.

- The mode and preamps belong to the output, and the engine keeps them. The
  window sends them to the engine that is playing when you change them, never
  on connecting.
- **Automatic** is resolved by the window before sending: Track while
  Random is on, Album otherwise.
- Album falls back to Track where a file has no album gain. No usable gain
  plays at the without-data preamp (unity by default).
- A known peak matching the chosen gain limits the gain to full scale. With
  no peak there is no clipping protection.
- **Off** passes samples through unchanged.
- The engine reads the gain for each track itself when it plays it: a fresh
  `.tkmeta` sidecar entry for the track's file and range first; then what the
  client sent with the track, which is only a CUE sheet's `REM` gains; then
  the file's own tags.
- Agents apply the gain the engine chose in real time. UPnP renderers receive
  a gain-adjusted FLAC or WAV stream from `melodyd`'s transcode cache whenever
  the active ReplayGain mode, preamps, and peak limit resolve to a non-unity
  gain, and keep direct streaming when ReplayGain is `Off` or resolves to unity.
  Changing ReplayGain mode or preamps on a UPnP output applies to subsequent
  tracks (re-arming any queued gapless next track) without interrupting the
  currently playing stream.

## Conversion

The Convert window's **Permanent volume adjustment** bakes a track's or
album's gain into the converted audio. It starts off at every opening and
every preset change, and turning it on asks for confirmation each time,
because it cannot be undone by removing tags. A source without a usable gain
fails rather than converting at an unknown level. Converted files never carry
the source's ReplayGain or R128 tags: the conversion strips them and checks
that none survived. Scanning the converted output is not done automatically.

## Not done

Classic (pre-BS.1770) ReplayGain analysis, removing ReplayGain data as its
own action, changing an Opus header's output gain, and clipping protection
beyond the peak limit above.
