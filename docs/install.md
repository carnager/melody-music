# Installation

These instructions follow the current development branch. Update the engine
and clients together. A client that needs a newer [protocol level](protocol-levels.md)
will ask you to update the engine. GitHub release downloads can lag behind
the features described here.

## Arch Linux

### Signed packages for x86_64

Follow the [Mooned repository instructions](https://repo.mooned.de/) to
trust the signing key and add `[mooned]` to `/etc/pacman.conf`. Then pick the
command for this machine.

| What you want | Install |
| --- | --- |
| Desktop player with its local engine and `melody-pick` | `sudo pacman -Syu melody-git` |
| [Melody Tagger](standalone-tagger.md) with its local engine | `sudo pacman -Syu melody-tagger-git` |
| Both desktop applications | `sudo pacman -Syu melody-git melody-tagger-git` |
| [Library server](setup.md#the-library-on-a-server) with the CLI for setup | `sudo pacman -Syu melodyd-git melody-cli-git` |
| [Speakers](setup.md#speakers-and-the-phone) on a machine without an engine | `sudo pacman -Syu melody-agent-git` |
| Command-line control and scripts | `sudo pacman -Syu melody-cli-git` |
| File change notifications from a [NAS](melody.md#a-nas-that-cant-run-the-engine) | `sudo pacman -Syu melody-watch-git` |
| Server for [listening together](together.md) with friends | `sudo pacman -Syu melody-together-git` |

Start **Melody** to [set up your library](setup.md). For tagging alone,
right-click a folder and choose **Open With → Melody Tagger**. Both apps
depend on `melodyd-git` and share the same local engine.

### Building Arch packages

The AUR has `melody-git`, `melodyd-git`, `melody-agent-git`, `melody-cli-git`
and `melody-watch-git`. For example, `yay -S melody-git` builds the desktop
app and its dependencies. Use `yay -Syu --devel` to rebuild packages installed
from the AUR. The signed packages above update with `pacman -Syu`.

The [Arch recipes](../packaging/arch/README.md) also include the standalone
tagger and the listening-room server. The `melodyd-git` recipe builds both
the engine and the agent. To build and install both, start in the
repository root.

```sh
cd packaging/arch/melodyd-git
makepkg -si
```

The recipes fetch the latest source from GitHub. Installing `sccache` can
speed up repeat builds. To serve your own binaries on several machines,
see [Melody's own repository](../packaging/arch/README.md#melodys-own-repository).

## Debian 13

Each [release](https://github.com/carnager/melody-music/releases/latest) has
`melodyd`, `melody-agent` and `melody-cli` built for Debian 13, for amd64 and
arm64. They need these libraries:

```sh
sudo apt install libavcodec61 libavformat61 libavutil59 libswresample5 \
    libswscale8 libopenmpt0t64 libtag2 libpipewire-0.3-0t64 \
    libpipewire-0.3-modules libsqlite3-0 libcurl4t64 libssl3t64 libutf8proc3 \
    libebur128-1 libupnp17t64
```

Unpack the archive, copy the binaries to `/usr/bin`, and the `.service` files
to `~/.config/systemd/user/` if you want systemd to run them.

For the desktop app or standalone tagger, [build from source](#from-source).

## Docker

The [Compose file](../packaging/docker/docker-compose.yml) builds the engine
from your checkout. To run the published image on amd64 or arm64, replace
the `build:` section and `image:` line with
`image: ghcr.io/carnager/melodyd:latest`.

Set the host music path and the user ID and group ID in the Compose file.
The music mount is read-only by default. Remove `:ro` if you want to edit
tags. From the repository root, create a state directory writable by that
user and start the engine.

```sh
mkdir -p packaging/docker/state
docker compose -f packaging/docker/docker-compose.yml up -d
```

Settings live in `packaging/docker/state/melodyd.conf`. The engine stays
off the network until you give it a password. Use the same password on all
your engines, give this one a name and restart it.

```sh
docker exec melodyd melody-cli config password 'a long sentence'
docker exec melodyd melody-cli config name nas
docker compose -f packaging/docker/docker-compose.yml restart melodyd
```

In Melody, select the server and add `/music` as its
[library folder](setup.md#the-library-on-a-server).

## Android

Melody runs on Android 8.0 or later. Download the APK from
[GitHub Releases](https://github.com/carnager/melody-music/releases/latest)
and open it on the phone. Android may ask you to allow installs from your
browser or file manager. An APK signed with a different key, such as a
debug build, cannot update an existing installation in place.

Open Melody and select your engine on the local network. If the latest
release predates a feature you need, such as
[independent playback](independent-playback.md), use the same revision as
your engine to [build the Android app](#android-from-source).

## macOS

The macOS build runs the Melody desktop client and its engine with native
CoreAudio outputs and optional UPnP speakers. Install the build tools and
libraries with Homebrew:

```sh
brew install cmake ninja pkgconf qt ffmpeg libopenmpt taglib libebur128 \
    sqlite curl openssl@3 utf8proc libupnp nlohmann-json
```

Then configure and build the macOS preset:

```sh
export CMAKE_PREFIX_PATH="$(brew --prefix qt)"
export PKG_CONFIG_PATH="$(brew --prefix)/lib/pkgconfig:$(brew --prefix)/share/pkgconfig:$(brew --prefix openssl@3)/lib/pkgconfig:$(brew --prefix curl)/lib/pkgconfig"
cmake --preset macos -DPKG_CONFIG_EXECUTABLE="$(brew --prefix)/bin/pkg-config"
cmake --build --preset macos
./build/macos/src/bench/melody
```

The output menu beside the volume control lists the system default and the
Mac's CoreAudio devices. Open **Settings → Engines** to enable **Discover UPnP
speakers**; renderers fetch the music from the engine's stream port (`http` in
melodyd.conf). The Mac and renderer must be on the same
LAN, and macOS may ask for permission to find devices on the local network.
UPnP streams play at unity gain; the output reports ReplayGain as unavailable.

For a headless Mac that lends its speakers with `melodyd --agent`, use the
`macos-server` preset. The generic `server` preset excludes local audio:

```sh
cmake --preset macos-server -DPKG_CONFIG_EXECUTABLE="$(brew --prefix)/bin/pkg-config"
cmake --build --preset macos-server --target trackknife_engine_daemon
```

## From source

You need a C++23 compiler, CMake ≥ 3.28, Ninja, pkg-config, and:

- Qt ≥ 6.4 (Widgets, Svg, Concurrent, DBus, Network, Test)
- FFmpeg ≥ 6 with swscale, TagLib ≥ 2.0, libopenmpt ≥ 0.7
- PipeWire ≥ 0.3.50, libebur128 ≥ 1.2, SQLite ≥ 3.37, libutf8proc ≥ 2.9
- libcurl ≥ 7.68, OpenSSL (libcrypto) ≥ 1.1, nlohmann-json ≥ 3.11
- libupnp ≥ 1.14 when UPnP renderer support is enabled
- optional: Chromaprint's `fpcalc`, for AcoustID

```sh
cmake --preset release
cmake --build --preset release
./build/release/src/bench/melody
```

The same build includes [Melody Tagger](standalone-tagger.md). Run
`./build/release/src/bench/melody-tagger` to open it on its own.

The `server` preset builds a headless engine without Qt or local audio.
It requires libupnp and plays through agents and UPnP renderers.

```sh
cmake --preset server
cmake --build --preset server --target trackknife_engine_daemon melody_cli
```

### Build switches

| Switch | Default | Effect |
| --- | --- | --- |
| `MELODY_BUILD_UI` | On | Builds the Qt desktop app, tagger and album picker. |
| `MELODY_CLI_ONLY` | Off | Builds `melody-cli` and the optional watcher without the media libraries. |
| `MELODY_ENABLE_UPNP` | `AUTO` | Enables discovery and playback when libupnp is installed. `ON` requires libupnp. `OFF` disables UPnP. |
| `MELODY_ENABLE_LOCAL_AUDIO` | On on Linux and macOS | Builds PipeWire on Linux or CoreAudio on macOS. |
| `MELODY_BUILD_WATCH` | On for Linux | Builds the inotify-based `melody-watch` utility. |
| `MELODY_COMPILER_CACHE` | `AUTO` | Detects `sccache` or `ccache` to speed up rebuilds. `OFF` skips detection. An explicit `CMAKE_CXX_COMPILER_LAUNCHER` takes precedence. |

Enable [UPnP discovery](melody.md#upnp-speakers) in the desktop settings,
with `upnp = yes` in `melodyd.conf` or with `--upnp`. The speaker needs to
reach the engine's HTTP stream port.

### Android from source

Use JDK 17, Android SDK Platform 36, Build Tools 37.0.0 and the Android
platform tools. With USB debugging enabled on the phone, run

```sh
cd android && ./gradlew assembleDebug
adb install -r app/build/outputs/apk/debug/app-debug.apk
```

Continue with [Setup](setup.md).
