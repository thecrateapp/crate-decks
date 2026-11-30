<!--
Release notes of decks-v0.1.0: the body of the GitHub release
(.github/workflows/crate-decks-release-*.yml use it as --notes-file /
body_path). The workflows only create a draft; Diego fills the TODO(G6)
parts, removes this comment and publishes the release at gate G6.
-->

# Decks 0.1.0

Decks is desktop DJ software that uses your [Crate](https://cratemusic.app) server as its library and its brain.
This is its first release.

TODO(G6): two or three sentences on what this release does and does not do yet (the roadmap in README.md).

## Downloads

| System | File | Notes |
| --- | --- | --- |
| Linux, any distribution (x86_64) | `crate-decks-0.1.0-x86_64.AppImage` | Make it executable and run it |
| Ubuntu 24.04 and Debian-based (amd64) | `crate-decks-0.1.0-x86_64.deb` | `sudo apt install ./crate-decks-0.1.0-x86_64.deb` |
| macOS 11 or later, Apple silicon | `crate-decks-0.1.0-arm64.dmg` | Drag Decks to Applications; ad-hoc signed: see below |
| macOS 11 or later, Intel | `crate-decks-0.1.0-x86_64.dmg` | Drag Decks to Applications; ad-hoc signed: see below |
| Windows | TODO(G6): the MSI of F9.PR3 | Unsigned: see below |

The checksums are in `SHA256SUMS-linux.txt` and `SHA256SUMS-macos.txt` (TODO(G6): and the Windows ones).

### First start on macOS

Decks is signed ad hoc, not with an Apple Developer ID, and Apple has not notarised it.
The first time you open it, macOS stops it ("Apple could not verify “Decks” is free of malware").
Close the message with **Done**, open **System Settings → Privacy & Security**, click **Open Anyway** next to Decks and confirm; then open Decks again and click **Open**.
If macOS says instead that Decks "is damaged", run `xattr -dr com.apple.quarantine /Applications/Decks.app` in Terminal and open it again.
When Decks first connects to a Crate server on your network, allow it to find devices on local networks.
Its settings, library and log are in `~/Library/Containers/app.cratemusic.decks/`.

### First start on Windows

TODO(G6): the SmartScreen steps documented by F9.PR3.

## Next to Mixxx

Decks is a fork of Mixxx and installs next to it without sharing anything:
its own program (`crate-decks`), data (`/usr/share/crate-decks`), settings folder (`~/.cratedecks`), library database and desktop entry.
The `.deb` installs alongside Ubuntu's and Debian's `mixxx` package.
On macOS, `Decks.app` has its own bundle id (`app.cratemusic.decks`) and keeps its settings in its own container: it never reads or moves Mixxx's.

## Requirements

- A Crate server, 3.2.0 or later, to connect. TODO(G6): the release that brings the library to the sidebar (`library_cursor`).
- Linux: a desktop with OpenGL; the AppImage needs PipeWire's library (`libpipewire-0.3`), which every current desktop has.

## Updates

Once a day, at start, Decks asks GitHub whether a newer release is out and, if so, shows a notice with a link to its page.
It never downloads or installs anything by itself.
Turn it off in *Preferences → Crate → This computer → Check for updates*.

## License and credits

Decks is free software under the GPL, version 2 or later; its source code is at <https://github.com/thecrateapp/crate-decks>, tag `decks-v0.1.0`.
It is based on Mixxx, made by the Mixxx Development Team, whose credits are in *About*.
It ships the Roboto, Bricolage Grotesque and JetBrains Mono fonts (SIL Open Font License 1.1) and the Solar Icons Set by 480 Design (CC BY 4.0).
