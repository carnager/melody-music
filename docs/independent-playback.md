<!-- SPDX-License-Identifier: GPL-3.0-only -->
# Independent playback

## On Android

Music is playing in the living room. Open **Speakers** and tap **This
phone**. Play an album. The living room keeps playing, with its own controls
above the mini-player. Tap its square **Stop** button to stop just that room.

When you first open the library, Melody looks at what's playing.

- If this phone is playing, its queue stays in the mini-player.
- If only one other speaker is playing, the phone controls it.
- If several other speakers are playing, **Speakers** opens so you can choose.
- If nothing is playing, Melody chooses this phone when it's available as
  a speaker. Nothing starts until you press Play.

The album's Play button names the destination. Tap the speaker name on the
mini-player or the speaker icon beside search to change it. Tapping a name
in **Speakers** switches control and leaves the music where it is.

You can pause, resume or stop any playing room directly in **Speakers**.
Up to two other playing or paused rooms also appear above the mini-player.
If space is tight, tap the summary there to see them all. Stopping a room
removes its shortcut and keeps its queue.

## On desktop

Choose **Control** beside a speaker in the output menu. Melody switches to
the tab with that speaker's playing or paused track and selects the track.
With no current track, your tab stays put.

If you start an album on your phone and its tracks aren't in an open list,
Melody shows a temporary tab such as **Playing on Caprica**. Another album
on the same queue replaces the tracks in that tab. Move the music to your
phone and the title changes to **Playing on Pixel 10 Pro**.

Start a regular playlist on that speaker and the temporary tab closes.
Other speakers keep their own tabs. To keep a temporary tab as a regular
playlist, rename, save or pin it. Melody keeps regular playlists under the
names you chose, even when two speakers play the same list.

You can then browse other tabs freely. The check mark in the output menu
shows which speaker the controls, queue and Up Next belong to. Anyone else
controlling the same music sees the changes.

## When a speaker disconnects

The desktop and Android speaker lists show online speakers. If the one
you're controlling disconnects, it stays checked and marked **offline**.
You can move its queue to another speaker or wait for it to reconnect.
Other offline speakers reappear when they reconnect, with their queues
intact. You can still rename or hide them in desktop Settings while offline.

## Taking the music with you

On Android, open **Speakers**, choose **Move music from …** above the
speaker list and tap the destination. The button appears when the queue
has music and another speaker is online. On desktop, click the destination's
name in the output menu.

An empty speaker takes over immediately, keeping the track position and
play or pause state. Volume, ReplayGain and device settings stay with each
speaker.

If both speakers have music, Melody shows what is on the other speaker.
Paused and stopped queues and pending requests count too.

- On desktop, **Control** lets you operate the other speaker. Both queues stay put.
- **Move here** swaps the queues. The other queue waits paused on the
  speaker you came from. Resume it there whenever you like.
- **Cancel** leaves things as they were.

On desktop, if your current queue is empty, choosing a busy speaker just gives you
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

Desktop clients and the Home Assistant media player start on the original
queue. Taking control of an unused speaker gives it an empty queue.
This starts no music. One engine keeps up to 16 independent queues,
including empty ones. They share the catalogue, saved lists, history and
scrobbling accounts. Each keeps its own position, playback modes and
[Up Next](up-next.md). Each eligible listen counts once, however many
clients are connected.

Closing a controller leaves playback running. Music assigned to an offline
speaker waits for it. After an engine restart, saved music returns paused.
Independent speakers have their own clocks. Playing the same track on
several of them does not synchronise them.
