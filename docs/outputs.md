# Choosing a speaker

Each engine has one queue and plays on one output at a time. Open Melody
on your phone while an album plays on the stereo and you can pause it
immediately. To listen on headphones instead, choose the phone as the
output. The stereo stops and the phone takes up the same track at the
same position. Paused music stays paused.

## On desktop

Open the speaker menu beside the volume control and choose an output.
The check mark shows where the music plays. If a computer offers several
audio devices, you can also choose which one to use.

## On Android

Tap the speaker icon or name at the top of the screen. Choose the phone to listen
there, or choose another speaker to send the music back. The playback
controls work the same way wherever the sound comes out.

## On the command line

```sh
melody-cli outputs
melody-cli output "Pixel 10 Pro"
melody-cli status
```

## Where the music lives

The engine keeps the [playlists](playback-library-conversion.md#lists),
position and Up Next. Everyone connected to it can edit playlists.
Browsing a different tab leaves the music alone. Starting another
playlist changes what everyone hears. Switching speakers preserves it.

A second engine, such as the one that handles files on your computer,
has its own playlists and player. Choosing an output never copies a
playlist between engines.

The picker shows available speakers. If the selected speaker goes
offline, it stays listed and playback waits there. Choose another
speaker to continue. See [Adding speakers](setup.md#adding-speakers)
for computers, phones and UPnP receivers.

## Upgrading from independent playback

The engine keeps its original main queue, position and speaker. It
keeps existing playlists and turns other queues into working playlists
when they aren't already represented. Look in **Playlists** on desktop
or **Playlists → Shared** on Android. Pending requests from other queues appear in
separate **Up Next** playlists. Only the main queue keeps a resume point.
