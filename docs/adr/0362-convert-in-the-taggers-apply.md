# ADR-0362: Convert in the tagger's Apply, by a preset with its rate and depth

## Status

Accepted, 2026-11-29. Amends ADR-0262 (what Apply does) and ADR-0340 (who
converts): the tagger's conversion is the engine's. Extends ADR-0134
(downsample-only cap, kept depth) to saved encoder presets.

## Context

- **A hi-res release is tagged and downsampled together.** A 24-bit 96 kHz
  download is identified, tagged, renamed and moved into the library as
  FLAC 16/44.1. Melody did each part, but the conversion only in the
  Convert window: convert first, open the made files in a tab, then tag
  them -- two windows and a hunt for the files made.
- **A preset did not say rate or depth.** The Convert window's encoder
  presets held a format and a bit rate or quality; sample rate and bit
  depth were per-run choices of the window, remembered beside a saved
  preset in the window's settings. "FLAC 16/44" could not be made as a
  preset another place could use.
- **The tagger's file work is the engine's** (ADR-0237): tags, moves and
  ReplayGain are done by the engine the files belong to, at its paths --
  this computer's files by this computer's engine, the server's by the
  server's. A conversion done by Melody here would fetch every file of an
  engine elsewhere and need a way to put the result back.

## Decision

1. **Encoder presets carry a sample rate and a bit depth**, as the Convert
   window's choices count them: a rate, or a downsample-only cap
   (ADR-0134), or neither; 16 or 24 bits, or the source's kept, or the
   encoder's default. The preset editor (Convert window, New…) sets them,
   prefilled from the window; choosing a preset that sets them sets the
   window's choices, which stay changeable for one run. State schema 59
   adds the four columns to `encoder_presets`; the step from 58 adds them
   empty, so every saved preset converts as before.
2. **Convert is the first of the tagger's Apply actions**:
   `[x] Convert [preset ▾]` in the Actions popover, the built-in presets
   then the person's saved ones, the person's first offered until one is
   chosen. Remembered with the other choices.
3. **The engine holding the files converts them** (`convert.apply` with
   `beside` and `encoder`, protocol level 38), with the preset as Melody
   holds it, sent along as a naming layout is (ADR-0339) -- this
   computer's engine for this computer's files. Its FFmpeg must be able
   to make the preset; it says so when it cannot.
4. **Each file is converted beside the file it is made from, which is left
   as it is.** The made file takes its source's name with the preset's
   extension; when that is the source itself or taken, the preset's name
   is added (`01 Song (FLAC 16-44).flac`). Nothing that is there is
   replaced; a file whose both names are taken is not converted, and
   said.
5. **The rest of Apply is done to what was made.** Once every file is
   converted, the editor reads the made files, its draft carried onto them
   row by row; ReplayGain is measured on them, and their tags, renaming and
   moving follow as ever. One file not converted, and nothing else is done:
   the files made stay beside their originals, and which were not is shown.
   Converted once, an editor does not convert again -- it holds what was
   made.
6. **Whole files only.** A selection holding a CUE sheet's tracks, or a
   stream or subsong of a file, does not offer Convert.
7. **The Convert window is unchanged**: it converts in Melody's process
   into a folder here (ADR-0340), now with presets that may set rate and
   depth.

## Consequences

- Downsampling a release is one Apply: Convert with "FLAC 16/44", the
  tags, Rename and Move into the library.
- The originals are never touched by Convert, so nothing about it needs
  undoing; Undo write undoes the tag write and the move of the made files
  as before. The originals stay where they were, for the person to keep or
  delete.
- Files made in a library folder and left there are found by that engine's
  library as any new file is; moved into the library, they are taken in as
  a move's are.
- The made files' paths are new rows of the editor; lists holding the
  originals keep the originals.

## Verification

- `engine-file-work`: a 24-bit 96 kHz WAV and a FLAC converted beside
  themselves with a FLAC 16/44 preset -- names, s16 at 44.1 kHz, tags
  carried, originals byte for byte as they were, nothing replaced when both
  names are taken, a preset with a rate and a cap refused.
- `list-repository`: presets keep their rate and depth; a rate and a cap
  together, and a depth other than 16 or 24, are refused; the database
  from schema 58 upgrades.
- `metadata-patch`: drafts carry onto rows named as moved.
- `window-convert`: the preset editor saves rate and depth and choosing the
  preset sets them; the tagger converts with a saved FLAC 16/44 preset
  through this computer's engine, writes its draft to the made file and
  leaves the original as it was.
