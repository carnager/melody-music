<!-- SPDX-License-Identifier: GPL-3.0-only -->
# Independent playback

Music is playing in the living room. On Android, open **Speakers** and
choose **⋮ → Control this output** beside your phone. Play an album. The
living room keeps playing. Use the same menu beside **Living room** to turn
it down while your phone carries on.

On desktop, use **Control** beside a speaker. The check mark shows which
speaker the controls, queue and Up Next belong to. Anyone else controlling
the same music sees the changes. Your library, tabs and selection stay put.

The desktop and Android speaker lists show online speakers. If the one
you're controlling disconnects, it stays checked and marked **offline**.
You can move its queue to another speaker or wait for it to reconnect.
Other offline speakers reappear when they reconnect, with their queues
intact. You can still rename or hide them in desktop Settings while offline.

## Taking the music with you

Click or tap the **speaker name** to move the music, keeping its position
and play or pause state. When the destination is empty, the music moves
straight there. Volume, ReplayGain mode and device settings belong to
each speaker.

If both speakers have music, Melody shows what is on the other speaker.
Paused and stopped queues and pending requests count too.

- **Control** lets you operate the other speaker. Both queues stay put.
- **Move here** swaps the queues. The other queue waits paused on the
  speaker you came from. Resume it there whenever you like.
- **Cancel** leaves things as they were.

If your current queue is empty, choosing a busy speaker just gives you
control of it. If the queues change while you are deciding, Melody can
ask you to choose again.

Controls follow the music when someone moves it. So does an Android sleep
timer, even if you have switched control to another speaker since setting
it. A [Together](together.md) room stays with the queue that joined or
hosted it. The engine can be in one room at a time.

## From the command line

```sh
melody-cli outputs
melody-cli --control Office status
melody-cli --control Office pause
melody-cli --control Office output Kitchen
```

The last command moves the Office queue to Kitchen. It refuses to displace
another queue that has music. Use the desktop or Android app to review
that exchange. For names with spaces, use quotes. Output IDs are listed
by `melody-cli --json outputs`.

## What the engine keeps

New clients start on the original queue, as does the Home Assistant media
player. Choosing **Control** on an unused speaker gives it an empty queue.
This starts no music. One engine keeps up to 16 independent queues,
including empty ones. They share the catalogue, saved lists, history and
scrobbling accounts. Each keeps its own position, playback modes and
[Up Next](up-next.md). Each eligible listen counts once, however many
clients are connected.

Closing a controller leaves playback running. Music assigned to an offline
speaker waits for it. After an engine restart, saved music returns paused.
Independent speakers have their own clocks. Playing the same track on
several of them does not synchronise them.
