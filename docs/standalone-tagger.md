<!-- SPDX-License-Identifier: GPL-3.0-only -->
# Standalone tagger

**Proposal** · First of the two [planned features](roadmap.md#proposed-features).

Select an album folder in the file manager, choose **Edit tags with Melody**
and land in the familiar **Edit tags** window. Change a field, check the
draft, apply it and close the window. This should work on a computer that
has never run the Melody player. There is no library import or setup wizard.

## One editor, two ways in

| How the editor opens | What it edits |
| --- | --- |
| **Alt+Return** in Melody | The selected rows on the tab's engine, just as today |
| File manager or `melody-tagger -- FILE…` | Files and folders on this computer, resolved by its engine |
| Launch without arguments | A small drop target with **Open files** and **Open folder** |
| **Open from engine…** | A selection made on a configured engine, using that engine's paths |

Use the existing editor as soon as the selection is known. Show progress
while folders are enumerated and tags arrive. Allow cancellation. Opening
another selection creates another window with its own draft and undo history.
A drop on the file list opens a new selection. Dropping a cover on the artwork
area keeps its existing meaning. Closing the last standalone window exits the
application once pending operations are safe to close.

Keep the [field grid, scope checkboxes, shortcuts and Apply menu](metadata-and-files.md#the-tag-editor).
Unchecking a file changes the scope of future edits. Changes already staged
on that file still appear in the review and are applied. An editor remains
bound to its original engine even if the user switches tabs or libraries.
Open selections from different engines in separate windows.

## Where the API belongs

Today [the main window](../src/bench/bench_metadata_operations.cpp) opens
`MetadataPropertiesDialog` and wires up settings, status and tab refresh.
[Workspace::taggerServices](../src/workspace/workspace_file_work.cpp) builds the
services. [TaggerSession](../src/workspace/tagger_session.hpp) already owns much
of the editing behaviour, including some state that only makes sense in Qt.

Extract the following boundary one operation at a time. Both applications
link the same editor. Opening it inside Melody stays an in-process action.

| Owner | Responsibility |
| --- | --- |
| Application | Supply selection, engine connection, presets and a parent window. Handle settings, status and committed changes. |
| Shared Qt editor | Draw the grid, artwork, identification, review and progress. Keep focus, selection models, dialogs and shortcuts here. |
| Editing API | Own one draft, file scope, original revisions, staged operations, review and undo history per editor. Expose data and operations without requiring widgets. |
| Engine | Read the sources, perform lookups, revalidate, write, journal, recover and update the library, lists and playback. |

Start with an internal C++ API. Reuse the metadata and operations libraries
and [RemoteFileWork](../src/engine/include/trackknife/engine/remote_file_work.hpp).
The following describes the contract. Names and data types can evolve during
extraction.

1. **Open** binds an engine and ordered source identities. Return per-file
   snapshots and read failures. Retain raw path bytes, stream or segment
   identity, and original revisions separately from display text.
2. **Stage** changes the draft. Preserve ordered values, duplicates, empty
   values and removal as distinct cases. Scripts, identification, artwork
   and manual edits participate in the same review. Draft undo stays local.
3. **Review** returns the proposed actions, affected files, destinations and
   blockers for this draft revision. Further edits invalidate the review.
4. **Apply** accepts only the reviewed revision. Recheck sources and targets
   on the engine. Report progress and per-file outcomes. A caller cannot
   supply an arbitrary replacement plan or bypass the checks.
5. **Undo write** asks the same engine to undo its recorded writes. **Close**
   handles pending work and releases only this editor's undo copies.

Keep long work on bounded workers. Tie completions to the originating editor
and draft revision so a late lookup cannot overwrite a more recent edit.
Keep the existing preview and Apply interaction, with no extra confirmation
for an ordinary ready plan.

## Standalone installation

Package the editor and its launcher independently of the desktop player.
Depend on the engine package. Reuse [engine startup](../src/bench/engine_launcher.hpp)
and the user's existing local socket, including on first use. Opening a folder
does not add a library root. The engine can keep its normal state directory
for journals and recovery without requiring a configured music collection.
Never start a competing writer if an engine is busy or its database is broken.
Show the engine's error and offer to retry.

The standalone host needs access to tagging scripts, naming layouts, encoder
presets, metadata services, artwork and undo settings. Reuse their existing
stores and settings pages. Resolve move destinations on the source engine.
Melody refreshes open tabs after a write. The standalone host updates its
file list and reports the result without constructing a player window.
Both surface unresolved recovery work.

## Failure cases worth proving

- Two editors open the same track. After the first writes, the second keeps
  its draft and reports a conflict. Reloading must never silently discard it.
- Keep the [Apply order and partial failure rules](metadata-and-files.md#apply).
  A blocked plan writes nothing. Stop admits no new files. Show what finished,
  what failed and what was skipped. Retry only eligible unfinished work.
- A connection drops during Apply. Reconcile the job and journal with the
  owning engine before offering a retry. Never blindly repeat a write.
- A close during a write waits for a safe outcome. A later external edit
  blocks undo. Unknown tags, audio and container data must survive.

## Delivery order

1. Extract the shared editor opening code and service construction. Exercise
   Melody's current editor with multiple windows, remote selections and moves.
2. Move draft and review operations behind the API. Drive them without a
   window and compare plans, results and undo against real audio fixtures.
3. Add the executable, file associations and package. Test a clean install,
   an already running engine, paths containing non-UTF-8 bytes, cancelled
   folder loads and crash recovery. Verify that opening a folder leaves the
   library roots unchanged.
4. Exercise remote selection and the same settings in both hosts. Document
   launching from other players. Consider a public automation API once a
   third-party caller can exercise the entire review and undo lifecycle.
