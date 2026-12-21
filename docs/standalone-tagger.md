<!-- SPDX-License-Identifier: GPL-3.0-only -->
# Melody Tagger

Choose **Open With → Melody Tagger** on an album folder or a selection of
audio files. The same [Edit tags](metadata-and-files.md#the-tag-editor)
window you get with **Alt+Return** in Melody opens. You can use it without
starting the player, creating a playlist or adding a library root.

From a shell or another player, pass each file or folder as a separate
argument. The optional `--` ends option handling.

```sh
melody-tagger -- "$HOME/Music/An Album"
melody-tagger -- "01 - First.flac" "02 - Second.flac"
```

## Choosing files

- Start **Melody Tagger** without arguments to drop a selection, **Open
  files…** or **Open folder…**. These paths belong to this computer.
- **Open from engine…** appears when you have engines saved in Melody.
  Pick one and browse its folders. Files and move destinations belong to
  the chosen engine for the life of that window.
- **Open…** (**Ctrl+O**) or dropping files on the file list opens another
  editor. Dropping a cover on the artwork area still sets the cover.
- Cancelling an opening discards its result. The engine can finish a folder
  scan already in progress. If only some tracks opened, you can review the
  count before continuing. If the engine is unavailable, use **Retry**.

## Editing

Each window has its own draft and undo history. Unchecking a file changes
the scope of future edits. Changes already staged on that file still appear
in the review and are applied. The usual [Apply rules](metadata-and-files.md#apply)
cover tags, artwork and moves. Keep the editor open while you need to undo
its writes. Closing the last window exits the tagger.

The tagger shares Melody's scripts, layouts, encoder presets and preferences.
**Settings** shows file operations, covers and metadata services. Use Melody
to manage engine connections or to send files to a different library.

## Installation

The tagger needs `melodyd`. It reuses Melody's local engine and can start it
on first use. The desktop player is optional. On Arch Linux,
[install `melody-tagger-git`](install.md#arch-linux) to get the tagger and
engine together. To build both in a [configured checkout](install.md#from-source)
with Qt enabled, run

```sh
cmake --build --preset release --target melody_tagger trackknife_engine_daemon
build/release/src/bench/melody-tagger
```

The CMake install component `tagger` includes the executable, file manager
entry and icon.

## Shared editing API

Both applications use [createTaggerWindow](../src/bench/metadata_properties_dialog.cpp)
and [TaggerSession](../src/workspace/tagger_session.hpp) in process. The
[internal C++ interface](../src/workspace/tagger_services.hpp) pairs a source
reader with the services of one engine. The standalone host uses
`taggerFileSources` and `taggerForEngine`. Melody supplies playlist rows and
adds callbacks for refreshing tabs and sending files to a library.

The session keeps the original revisions and raw paths, draft, review and
undo history. The engine reads files, checks revisions again, journals writes
and handles recovery. Both hosts show interrupted file work. For other
applications the supported entry point is the executable. A stable public
automation API remains future work.
