# Decks 1.0.0-beta.2

The second beta of Decks, the desktop DJ software that uses your [Crate](https://cratemusic.app) server as its library and its brain.
It shows on the decks what Smart Mix is doing while it mixes, and it wears its own icon.

## New since 1.0.0-beta

- **A mark of its own:** Crate's hexagon cut by the shape of the bass handoff. It replaces the Crate logo as the application icon on Linux, macOS and Windows and in the installers, and inside the app in the toolbar, the start screen, the dialogs and *About*. The *Crate* page of Preferences keeps Crate's logo: it is your server.
- **A Smart Mix line on each deck** says what comes next, which kind of transition it is, and counts down to it.
- **Mix marks on the scrolling waveforms:** where the mix starts, where the next track enters, where the basses swap and where it ends.
- **The transition's span** as a dotted line under each overview.
- **Bar lines** stand out in the beat grid, counted from the track's first downbeat.
- **A phrase rule** under the overview shows the bar, the beat and the position in blocks of 16 bars.
- **"Cached"** on the deck head when the track's audio is on this computer.
- **Low EQ and crossfader lanes** in the Smart Mix view, next to tempo, gain and beatmatch; in a short window they show with the library maximised.

It is still a beta: stem actions during Smart Mix transitions are off by default, the packages are not signed with a paid certificate, and macOS and Windows have only been tested in CI so far.
Please report problems in [Crate's issues](https://github.com/thecrateapp/crate/issues).

## Downloads

| System | File | Notes |
| --- | --- | --- |
| Linux, any distribution (x86_64) | `crate-decks-1.0.0-beta.2-x86_64.AppImage` | Make it executable and run it |
| Ubuntu 24.04 and Debian-based (amd64) | `crate-decks-1.0.0-beta.2-x86_64.deb` | `sudo apt install ./crate-decks-1.0.0-beta.2-x86_64.deb` |
| macOS 11 or later, Apple silicon | `crate-decks-1.0.0-beta.2-arm64.dmg` | Drag Decks to Applications; ad-hoc signed: see below |
| macOS 11 or later, Intel | `crate-decks-1.0.0-beta.2-x86_64.dmg` | Drag Decks to Applications; ad-hoc signed: see below |
| Windows 10 or later (x64) | `crate-decks-1.0.0-beta.2-amd64.msi` | Run it; unsigned: see below |

The checksums are in `SHA256SUMS-linux.txt`, `SHA256SUMS-macos.txt` and `SHA256SUMS-windows.txt`.

### First start on macOS

Decks is signed ad hoc, not with an Apple Developer ID, and Apple has not notarised it.
The first time you open it, macOS stops it ("Apple could not verify “Decks” is free of malware").
Close the message with **Done**, open **System Settings → Privacy & Security**, click **Open Anyway** next to Decks and confirm; then open Decks again and click **Open**.
If macOS says instead that Decks "is damaged", run `xattr -dr com.apple.quarantine /Applications/Decks.app` in Terminal and open it again.
When Decks first connects to a Crate server on your network, allow it to find devices on local networks.
Its settings, library and log are in `~/Library/Containers/app.cratemusic.decks/`.

### First start on Windows

The installer is not signed, so Windows warns when you open it ("Windows protected your PC").
Click **More info**, then **Run anyway**. If your browser marks the file as downloaded from the Internet, you can also clear that in **Properties → Unblock**.
Decks keeps its settings, library and log in `%LOCALAPPDATA%\Crate\Crate Decks`, apart from any Mixxx installation.

## Next to Mixxx

Decks is a fork of Mixxx and installs next to it without sharing anything:
its own program (`crate-decks`), data (`/usr/share/crate-decks`), settings folder (`~/.cratedecks`), library database and desktop entry.
The `.deb` installs alongside Ubuntu's and Debian's `mixxx` package.
On macOS, `Decks.app` has its own bundle id (`app.cratemusic.decks`) and keeps its settings in its own container: it never reads or moves Mixxx's.

## Stems

Separation runs on your computer with ONNX Runtime, included in every package; the model (`htdemucs`) downloads the first time, after asking.
It runs on the CPU everywhere, and faster on a GPU: on macOS through CoreML; on Windows through DirectML, which Decks offers to download (about 9 MB) with the model; on Linux with NVIDIA, if your system already has CUDA 13 and cuDNN 9, after downloading ONNX Runtime's CUDA library (about 230 MB) by itself.
On macOS, local separation needs macOS 14 on Apple silicon, 13.4 on Intel; Decks still runs on older versions without it.

## Requirements

- A Crate server: 3.4.0 or later for the library in the sidebar, Smart Mix and the analysis; 3.5.0 or later for cues and corrections synced with Crate. 3.2.0 is enough to sign in and search.
- Linux: a desktop with OpenGL; the AppImage needs PipeWire's library (`libpipewire-0.3`), which every current desktop has.

## Updates

Once a day, at start, Decks asks GitHub whether a newer release is out and, if so, shows a notice with a link to its page.
It never downloads or installs anything by itself.
Turn it off in *Preferences → Crate → This computer → Check for updates*.

## License and credits

Decks is free software under the GPL, version 2 or later; its source code is at <https://github.com/thecrateapp/crate-decks>, tag `decks-v1.0.0-beta.2`.
It is based on Mixxx, made by the Mixxx Development Team, whose credits are in *About*.
It ships the Roboto, Bricolage Grotesque and JetBrains Mono fonts (SIL Open Font License 1.1) and the Solar Icons Set by 480 Design (CC BY 4.0).
