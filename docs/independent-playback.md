<!-- SPDX-License-Identifier: GPL-3.0-only -->
# Independent playback

**Proposal** · Second of the two [planned features](roadmap.md#proposed-features).

Music is playing in the living room. On the phone, open **Speakers** and
choose **Control this output** beside **This phone**. Play another album.
Both keep playing. Choose **Control this output** beside **Living room** to
turn the volume down there. The phone keeps playing its album.

On a different day the phone is idle and you want to take the living room
music with you. Click **This phone** itself. The music follows you, just as
it does today.

## One list, two actions

Keep the existing speaker order, names, icons and visibility settings.
Each visible output appears once. A check marks the one this client controls.
The second line tells you what you would interrupt. Hide it on idle outputs.

```text
Speakers
  ✓  Living room                           ⋯
     Pink Floyd — Echoes
     Office                                ⋯
     Massive Attack — Teardrop
     This phone                            ⋯
     Kitchen (offline)                     ⋯
```

| Action | Result |
| --- | --- |
| Click an empty output | Move the current queue there, preserving position and play or pause state. |
| Click an occupied output | Offer to control it or move playback there. Show the consequences before moving. |
| Choose **Control this output** | Point this client's controls at that output. Leave every queue and speaker untouched. |
| Click the checked output | Leave playback alone. |
| Choose an audio device below the speaker list | Change the device on the controlled output, as today. |

On desktop, reveal a remote-control button on hover or keyboard focus in
the space marked **⋯**. One click controls that speaker. On touch screens
keep **⋯ → Control this output** visible. Give the button an accessible
name such as **Control Office** and its own hit target.
Selecting it must never also trigger a move. Keep the existing single-output
menu when there is no other speaker to choose. No session list or creation
dialog is needed.

Controlling an idle speaker shows an empty queue. **Play** starts there.
**Queue next** and **Queue at end** leave it silent until asked to play.
Switching control updates Now Playing, artwork, seek, volume, modes, queue,
Up Next and media keys together. Keep the user's library, open tabs and
selection in place. Other clients can still control the same playback.

## When both speakers have music

Treat a paused or stopped queue with tracks or pending requests as occupied.
If the source is empty, simply control the destination. Otherwise, when
moving from Living room to Office, offer this choice.

> **Office is playing Massive Attack — Teardrop**
>
> Moving here will pause the Office queue and leave it in Living room.
> You can resume it there.
>
> **Control Office**　 **Move here**　 **Cancel**

Use the actual state and names. Default to **Control Office**. Escape cancels.
The proposed rule exchanges the two queues and keeps the displaced one
paused. Nothing from Office starts playing in Living room. Moving to a
vacant speaker leaves the source empty. Never replace or merge queues
silently. Test this wording and the exchange with people before shipping it.

Clients following the moving music follow it to the new speaker. A client
following the displaced queue sees its new location and paused state.
Show the new speaker name before accepting further transport commands.
An output's volume, device settings and ReplayGain mode stay with the output.

## What changes in melodyd

The engine [already streams](melody.md#headless-melodyd) to agents and
renderers. Today [Outputs](../src/engine/include/trackknife/engine/outputs.hpp)
routes one player and [PlaybackStore](../src/engine/include/trackknife/engine/playback_store.hpp)
saves one queue. Keep one engine and one catalogue. Give each independent
playback its own player, with a stable identity inside that engine.

| Lifetime | State |
| --- | --- |
| Engine | Catalogue, shared lists, ratings, history, account credentials, stream server and transcode cache |
| Playback | Queue and revision, current entry, position, modes, shuffle history, [Up Next](up-next.md) and its return point, continuation and listening time |
| Output | Agent, local audio or renderer, availability, volume, gain and device settings |
| Client | Which playback it controls, or which idle output it intends to use |

1. **Control** reads a snapshot and changes the client's subscriptions.
   An idle output needs no running player. Create one on the first action
   that needs a queue. If another client got there first, refresh and show
   what it started. Never silently replace its queue.
2. **Play and edit** address the chosen playback explicitly. Include its
   identity in snapshots, commands, replies and events. Keep existing queue
   revision checks. Discard late replies after a switch. A client reconnects
   to its last known playback if present. If it has gone away, show the
   last speaker's current state before accepting new commands. Never replay
   an uncertain edit. A new client defaults to the original engine playback,
   preserving ordinary single-player use.
3. **Move** is one engine operation. Check both output assignments and the
   reviewed queue revisions again. Reserve the destination, prepare the audio
   handoff, then publish the new assignments together. A stale choice returns
   fresh state for review. If the handoff fails, retain both queues and restore
   the original routing where possible. Pause safely if a device vanished.
   After an ambiguous network failure, read back state before doing anything.
4. **Persist** each queue separately from its frequent position updates.
   Commit both sides of a move together. Migrate today's saved queue, Up Next,
   position and selected output into the first playback. Restore paused,
   rechecking track identity. Keep empty players and worker counts bounded.

Use the existing agent and UPnP paths. Scope stream access to the playback
assigned to the requesting output, including during handoff. One agent must
never gain access to every other queue. Keep one active owner per output.
Local device selection and arbitration between engines still apply.

## Cases that must stay predictable

- Closing a controller leaves playback running. Losing a speaker leaves its
  music waiting there. Deliberately choosing an offline output still sends
  the queue there to wait. Never redirect it to another room or displace a
  newer owner on reconnect.
- Bind the phone's sleep timer to the playback it was set on. Looking in on
  Office before bed must never cause the timer to pause Office. If the
  original playback ended, there is nothing to pause.
- A saved list can feed two players. Keep their playheads, queue edits,
  undo and continuation independent. File moves and tag changes reach every
  affected player. A path is always resolved by its own engine.
- Record each actual listen once, regardless of controller count or speaker
  changes. Keep scrobbling accounts and submission queues per engine.
  For simultaneous listens, propose submitting each eligible listen and
  using the most recently started audible track for the single Now Playing
  field. Validate that policy before enabling concurrent scrobbling.
- Bind a [Together](together.md) room to the playback that joined it.
  Switching control never joins or leaves a room. Keep one room per engine
  initially. Independent playback supplies no clock synchronisation between
  speakers. Albums played offline on Android stay local to the phone.

## Delivery order

1. Prototype the selector with two occupied speakers and one empty one.
   Check that people can move music, control Office and start separate
   music on the phone without interrupting the living room.
2. Route the existing player through explicit playback identity. Exercise
   command routing, reconnects and saved-state migration with a single
   player. Follow the [protocol level](protocol-levels.md) and database
   [upgrade rules](decisions.md#library-and-schema) in the commits that change them.
3. Run two players against test outputs. Cover concurrent edits, two clients
   claiming an idle output, paused queues, failed moves, disconnects, stream
   isolation, restart during transfer and accurate listening time.
4. Wire [OutputChoices](../src/workspace/output_choices.cpp) and the
   [desktop selector](../src/bench/bench_transport.cpp), Android and
   `melody-cli` to the same operations. Give scripts an explicit target and
   refuse ambiguous destructive moves. Check media keys, the phone widget,
   agents and UPnP with two real outputs before enabling this by default.
