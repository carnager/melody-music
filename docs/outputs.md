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

## When a speaker goes offline

A lost connection leaves playback paused on the selected speaker. It
stays in the picker marked **offline**. A phone may still play from
its buffer while disconnected.

If the speaker is still offline when you press **Play** on desktop or
Android, Melody resumes on the device you’re using. Starting a track
or playlist works the same way. Melody tells you where it switched.
When the old speaker reconnects, playback stays on the new one.

If your device isn’t available as a speaker for that engine, Melody
opens the speaker picker. Choose a speaker and try again. See
[Adding speakers](setup.md#adding-speakers) to offer your computer
or phone as an output. As long as the selected speaker is online,
Play controls it from any device.

## Upgrading from independent playback

The engine keeps its original main queue, position and speaker. It
keeps existing playlists and turns other queues into working playlists
when they aren't already represented. Look in **Playlists** on desktop
or **Playlists → Shared** on Android. Pending requests from other queues appear in
separate **Up Next** playlists. Only the main queue keeps a resume point.
