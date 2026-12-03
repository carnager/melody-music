# Up Next

Up Next is a temporary request queue over normal playback. If A is playing in
`A → B → C`, queueing X and Y gives `A → X → Y → B → C` without adding X or Y to
the list.

Right-click selected tracks and choose **Queue next** to put them first, or
**Queue at end** to append them. Library entries and dynamic-playlist results
offer the same actions. Selected tracks keep their order, and intentional
duplicates are separate requests. To change a list itself, use **Copy to
list** or drag. Every list tab, whichever engine it belongs to, has the same
track menu.

Click **Up Next** in the transport, or press **Ctrl+Shift+U**, to open it
below the lists; the divider stays where you leave it. It shows the engine it
belongs to, the pending tracks, and where normal playback returns to. Rows
are single-line: artist, title, length. Drag rows to reorder requests, or drag
tracks from a list into it at the insertion line; the source list is left
alone. Dropping onto the transport button appends. The toolbar and the
right-click menu offer Remove, Move up/down, Clear and Undo. Ctrl/Shift-click
selects several rows; Delete removes them, and moves keep their order. A
batch is one Undo step. Enter or double-click plays a request now. **Back to
the list** skips the active request, clears the pending ones and returns at
once. Opening and closing slide briefly; turn that off in **Settings ›
General › Animate panel opening and closing**.

## Rules

- Up Next belongs to the engine that is playing and holds only that engine's
  tracks, because a path means a file only there. Each engine has its own:
  this computer's and a server's are separate, and the panel says whose it
  shows. The engine plays through its requests with Melody closed, and the
  phone and `melody-cli` see and edit the same list.
- Enqueueing does not start stopped playback or unpause it. Clear leaves the
  playing request alone.
- Next serves pending requests before normal playback. During a request,
  Previous restarts it. Explicitly playing a list ends the detour; browsing
  another tab does not.
- Requests play once, first in first out; shuffle and repeat of the list are
  suspended meanwhile. Single still stops at a boundary, and repeat-current
  does not keep a request repeating.
- A missing file is a playback error, never a replacement; Next skips a
  failed request.
- The engine keeps Up Next with its queue and restores it paused after a
  restart, never starting sound. A changed file is not resumed. The return
  point is used only if its list and track still match; otherwise no
  unrelated list is chosen.
- Edits carry the queue's revision, so two clients never overwrite each
  other, and an uncertain network edit is never silently replayed. Undo is
  one step, gone once playback moves on or another client edits Up Next, and
  does not survive a restart.
- Up Next holds at most 500 tracks.

To keep a list going past its end rather than queueing by hand, use
**Continue with** a rule ([dynamic playlists](dynamic-playlists.md#continuing-a-list)).
