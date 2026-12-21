# Setup

For tagging alone, [install Melody Tagger](install.md) and open an album
folder in it. You can [edit the files](standalone-tagger.md) without
setting up a library.

For playback, start with the computer that holds your music.

## On one computer

1. Install Melody and `melodyd` ([Installation](install.md)) and start
   Melody. The engine is a user service and starts on the first
   connection. On its first start Melody asks where the library is:
   choose **This computer** -- or **Later**.
2. In the library panel, click **Folders…** and add your music folder.
3. Click **Refresh**.

Close the window and the music keeps playing; open it again and it is where
you left it.

## The library on a server

**On the server**, [install `melodyd` and `melody-cli`](install.md).
Use the same password for all your engines.

```sh
melody-cli config password 'the one all your engines share'
systemctl --user enable --now melodyd
loginctl enable-linger $USER    # keep it running when you're logged out
```

`melody-cli config --edit` opens the whole `~/.config/melody/melodyd.conf`,
every setting explained in it. Without a password the engine stays on its
machine. Or use the [Docker image](install.md#docker).

**In Melody**, on its first start:

1. Enter the same password.
2. Choose the server from the engines found on the network. When none
   answers, Melody says so -- something between the machines may block
   multicast DNS (UDP port 5353) -- and the server is added by its address.
3. Add its music folder as the server sees it -- the folder browser shows
   the server's disk -- then click **Refresh** in the library panel.

Later, the same is under **Settings → Engines**. Engines on the network that
take the password are added by themselves as they are found; one forgotten
there stays forgotten, and one the network does not find -- through a VPN --
is added by its address.

The server plays the library's tabs through the speaker you choose. It can
edit tags and scan ReplayGain without a network mount. To send files from
this computer to the server, open the tag editor in Melody, choose **Move**
and pick a destination in the server's library. **Undo** brings them back
while the editor is open.

The sidebar's **This computer** shows this computer's own folders. Tabs of
those files are marked with a computer and play here, on this computer's
engine.

If the music is on a NAS and the engine runs elsewhere, run `melody-watch` on
the NAS so the engine hears about changes instead of scanning over the
network ([how](melody.md#a-nas-that-cant-run-the-engine)).

## Speakers and the phone

On desktop, open the speaker menu beside the volume control. Choose a speaker's name
to move your music there. To play something else in another room, choose
**Control** beside that room and start an album. The check mark shows
which queue you're controlling.

On Android, open **Speakers** and tap **This phone** to play an album on
headphones while the living room keeps playing. Tap **Move music from …**
to take your current music with you. [Independent playback](independent-playback.md)
explains the shortcuts and what happens when the destination is busy.

### Adding speakers

- **Another computer with an engine** plays for the others by default, when
  it has the same password. In Melody that is **Settings → Engines → Let
  other engines play on this computer's speakers**.
- **A headless machine** (a Pi by the stereo): `melody-agent --password-file
  FILE`.
- **A UPnP receiver**: `upnp = yes` in the server's `melodyd.conf`
  ([more](melody.md#upnp-speakers)).
- [Install the Android app](install.md#android) on **the phone**. It
  finds engines on your network, or takes a host and port under **Or by
  address**, and offers itself as a speaker. On mobile data it streams Opus
  instead of the original files; the download button on an album keeps it
  on the phone.

**Away from home**, use a VPN (WireGuard, Tailscale, …) and connect to the
engine's VPN address. Don't forward its ports to the internet: the password
travels unencrypted. For TLS, put a proxy in front of it
([how](melody.md#headless-melodyd)).
