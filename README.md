# Decks

[![Build](https://github.com/thecrateapp/crate-decks/actions/workflows/develop.yml/badge.svg?branch=main)](https://github.com/thecrateapp/crate-decks/actions/workflows/develop.yml?query=branch%3Amain)
[![License: GPL-2.0-or-later](https://img.shields.io/badge/license-GPL--2.0--or--later-blue)](LICENSE)
[![Version: 1.0.0-beta](https://img.shields.io/badge/version-1.0.0--beta-orange)](#versions)
[![Platforms: Linux, macOS, Windows](https://img.shields.io/badge/platforms-Linux%20%7C%20macOS%20%7C%20Windows-informational)](#platforms)
[![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C)](CMakeLists.txt)
[![Qt 6](https://img.shields.io/badge/Qt-6-41CD52)](#build-requirements)

![Decks icon](res/images/icons/128x128/apps/app.cratemusic.decks.png)

**DJ software that uses your Crate server as its library and its brain.**

Decks is a desktop DJ application for [Crate](https://cratemusic.app), the self-hosted music platform.
It turns a Crate library into a DJ library: you browse and search it next to the music on your computer, load any Crate track into a deck with Crate's analysis, get compatible tracks from Crate's recommendations, and let Smart Mix plan the transitions that Decks plays.

Decks is a fork of [Mixxx](https://mixxx.org), under the same GPL license.
It was called Crate Decks until 2026-11-15; the technical names keep that name: the executable `crate-decks`, the app id `app.cratemusic.decks`, the settings folder `~/.cratedecks` and the package `crate-decks`.

> **Status: beta.** The first release, **1.0.0-beta**, is being prepared.
> Until it is published on the [releases page](https://github.com/thecrateapp/crate-decks/releases), you can build Decks from source or take the packages from a CI run (see [Download](#download)).

## Download

Once published, every release on the [releases page](https://github.com/thecrateapp/crate-decks/releases) carries:

| System | Package |
| --- | --- |
| Linux, any distribution (x86_64) | `crate-decks-<version>-x86_64.AppImage` |
| Ubuntu 24.04 and Debian-based (amd64) | `crate-decks-<version>-x86_64.deb`, which installs next to a Mixxx package without touching it |
| macOS 11 or later | `crate-decks-<version>-arm64.dmg` (Apple silicon) and `crate-decks-<version>-x86_64.dmg` (Intel) |
| Windows 10 or later (x64) | `crate-decks-<version>-amd64.msi` |

Checksums come in `SHA256SUMS-linux.txt`, `SHA256SUMS-macos.txt` and `SHA256SUMS-windows.txt`.
The packages are not signed with a paid certificate yet: macOS asks to confirm the first start in *Privacy & Security* (the DMGs are ad-hoc signed), and Windows SmartScreen asks for *More info → Run anyway*.
The release notes explain both.

Before the first release, every run of the release workflows ([Linux](https://github.com/thecrateapp/crate-decks/actions/workflows/crate-decks-release-linux.yml), [macOS](https://github.com/thecrateapp/crate-decks/actions/workflows/crate-decks-release-macos.yml), [Windows](https://github.com/thecrateapp/crate-decks/actions/workflows/crate-decks-release-windows.yml)) keeps its packages as artifacts for 14 days, named after the development version (`1.0.0-beta-dev+g<commit>`).

Decks tells you when a newer release is out (at most once a day; *Preferences → Crate → Check for updates* turns it off). It never downloads or installs anything by itself.

## Versions

| Component | Version |
| --- | --- |
| Decks | `1.0.0-beta`, the first release. Builds report `1.0.0-beta-dev+g<commit>` until the `decks-v1.0.0-beta` tag, and `1.0.0-beta-<n>-g<commit>` for commits after it |
| Crate server | 3.2.0 or later to connect; 3.4.0 for the library, Smart Mix and the analysis; 3.5.0 for everything (below) |
| Decks server contract | `contract_version` 1 |

### What each feature needs from the server

Decks reads `GET /api/capabilities` and only turns on what the server announces in its `decks` section.
A server without a feature keeps working: Decks hides or skips what depends on it.

| Server feature | What Decks uses it for | Crate release |
| --- | --- | --- |
| Native `decks` client sign-in, `decks` capabilities (S1, S2) | Sign-in, session, accepting a server; playable tracks in the DJ search | 3.2.0 |
| Stems and local refinement | Stem files shared with the server | 3.3.0 |
| `library_cursor`, batch profiles, the `decks` planner context (S3, S4, S5) | The Crate library in the sidebar, Crate's analysis in the decks, Smart Mix plans | 3.4.0 |
| Now playing and play events, cues and corrections (S6, S7) | Writing back what you play, synced cues, grid, BPM and key corrections | 3.5.0 |

The server side of the contract is documented in the Crate repository, in [`docs/technical/crate-decks.md`](https://github.com/thecrateapp/crate/blob/main/docs/technical/crate-decks.md).

### Platforms

CI builds and tests Decks on Linux (Ubuntu 24.04, and the AppImage on Ubuntu 22.04), and builds, installs and starts the macOS and Windows packages on GitHub's runners, next to an installed Mixxx whose settings must stay untouched.
Only Linux is used day to day; macOS and Windows are verified by CI alone so far.
Stem separation runs on ONNX Runtime, included in the packages; on macOS it needs macOS 14 (Apple silicon) or 13.4 (Intel).

## Features

### Crate server connection and session

- **Add a server** from the first start or from *Preferences → Crate*: enter its address, Decks checks the server's capabilities, then you sign in.
- **Sign in** with email and password, or in the browser with OAuth (PKCE and a loopback callback on `127.0.0.1`).
- **Secrets stay in the system keychain** (QtKeychain): only the refresh token is kept, never in the settings file, logs or URLs.
- **Safe addresses:** HTTPS by default; plain HTTP is accepted for this computer, asks for confirmation on the local network and is refused on the internet.
- **Several servers** can be added, each once, with their state on the Crate preferences page.
- **A robust client:** retries with backoff only on 429, 502, 503 and 504, honours `Retry-After`, refreshes the session once on a 401 and replays the waiting requests, and limits concurrent requests per server.

### The Crate library and DJ search

- **A "Crate · ⟨server⟩" section** in the library sidebar with Library, Playlists, Crates, Genres, Moods, Recent and Likes, synced into local tables (`crateserver_*`) page by page with ETags and kept current by the server's events.
- **Track tables** with Camelot key, energy, profile quality and cache state, sorted and filtered off the main thread.
- **DJ search** over the whole Crate library, with the server's DJ grammar (`bpm:120-128 key:8A energy:0.6-0.8 artist:…`).
- **Edit Crate playlists** from Decks: add, remove and reorder, written back to the server.

### Loading Crate tracks into the decks

- **Load any Crate track** by double click, *Load to Deck*, drag and drop, the keyboard or a controller: Decks downloads it into a local audio cache and loads it as soon as the file is there, without blocking the interface.
- **Crate's analysis in the deck:** Crate's intro and outro cues from its mix profile; optionally Crate's key and a gain from its loudness (*Preferences → Crate → Crate analysis*). Beat grids still come from Decks' own analysis: using Crate's grid waits for a server change.
- **The audio cache:** a size limit with least-recently-used eviction that never takes what is loaded or queued, offline sets ("Download for offline use"), prefetch of the next Auto DJ tracks and of the top compatible tracks, at most two streams per server, and a deck load that pauses background downloads.
- **Progressive playback** (off by default, *Preferences → Crate*): FLAC, AAC, ALAC and Opus tracks can play while they download, once the first seconds are there, with a lane under the overview showing what has arrived and a *BUFFERING* mark when the play head gets ahead of the download.

### Recommendations

- **Compatibles:** the tracks that mix well with the one playing, around a Camelot wheel.
- **Radio** as an Auto DJ source, and **Music Paths** from one track to another.

### Smart Mix in the decks

- **"Crate Smart Mix" Auto DJ mode:** Crate's planner plans each transition (entry point, gain curves, beatmatch, bass handoff, key-aware choices) and Decks' engine plays it, with Smart Mix plan v3 and its limits checked locally.
- **The assistant:** the same plans as guidance while you mix by hand.
- **Measured, not guessed:** transitions rendered on the real engine are compared with Crate's Android player on beat phase, voice overlap and loudness (gates G4 and G4b in [`docs/plans/`](docs/plans/)).

### Writing back to Crate

- **History and now playing:** what you play reaches Crate's history, marked as played from Decks.
- **Likes and ratings** go to the server, through an outbox that survives being offline.
- **Cues and corrections:** hot cues, loops and grid, BPM and key corrections sync with the server, and Smart Mix plans take your corrections into account.

### Stems

- **Separation on your machine** with `htdemucs` (ONNX Runtime, included in the packages), waiting until no deck plays unless you allow it at the lowest priority; the model is downloaded and verified on first use. It runs on the CPU, and on the GPU with CoreML (macOS), DirectML (Windows, downloaded after a question) or CUDA (Linux, with the system's CUDA 13 and cuDNN 9; ONNX Runtime's CUDA library, about 230 MB, downloads by itself).
- **Stem files shared with the server**, so a track separated once is not separated again.
- **Stems in the decks:** a deck with separated stems plays them, bit for bit the original when none is touched, with a volume, mute and level per stem.
- **Smart Mix refinement:** Decks refines Crate's plans with what it measures in both tracks' stems (vocal and bass overlap), within the server's limits. Stem actions during transitions are implemented but off by default.

### The CrateDecks skin and instrument widgets

- **One design language with Crate's admin:** colours, sizes, radii and fonts come from `res/crate-design/tokens.json`, and `tools/crate-design/generate.py` turns them into the skin's QSS, variables and QML theme.
- **The CrateDecks skin** is the default and the only one offered, built from the approved mockups at 1920 × 1080 and 1366 × 768, with Solar icons and the admin's fonts (Roboto, Bricolage Grotesque, JetBrains Mono).
- **Instrument widgets:** the Camelot wheel, the Smart Mix plan view and level rings, in the decks and the Crate views.

### Desktop details

- **Hybrid laptops:** a preference to draw on the discrete GPU, a system check and an optional helper for the power limit on Linux.
- **Writing to the library during a scan** no longer fails with "database is locked".
- **Its own brand:** the interface names Decks everywhere, and the folders and files it creates are its own (`crate-decks.cfg`, `crate-decks.sqlite`, `crate-decks.log`), so it never touches a Mixxx installation. `tools/crate-brand/inventory.py --check` keeps it that way.

## Roadmap

Planned, **not done**:

- **Stem actions in Smart Mix transitions** on by default, once muting a stem no longer deepens the loudness dip.
- **Signed packages** for macOS and Windows, and a Flatpak with the same app id.
- **A QML interface**, after the first release and only if it earns its place.

The full plans are in [`docs/plans/`](docs/plans/), in Spanish and English.

## Building

### Build requirements

- CMake 3.22 or later and Ninja.
- A C++20 compiler; CI uses GCC on Ubuntu 24.04.
- Qt 6 (6.2 or later); CI builds with Ubuntu 24.04's Qt 6.4.
- Optional: an [ONNX Runtime](https://onnxruntime.ai) release package for stem separation, passed with `-DONNXRUNTIME_ROOT=<path>` (the release packages include it).

The setup scripts install every dependency (they use `sudo`):

```shell
tools/archlinux_buildenv.sh setup   # Arch and CachyOS
tools/debian_buildenv.sh setup      # Debian and Ubuntu
```

### Build, test and run

```shell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DBUILD_TESTING=ON \
  -DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache
cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure
build/crate-decks --settingsPath "$(mktemp -d)"
```

`--settingsPath` with a throwaway folder keeps a test run away from your real settings.
`make run` does that for you.

`make install-desktop` installs, for your user, a desktop entry that starts this build with the throwaway settings folder `build/desktop-profile` (`DESKTOP_PROFILE` changes it), and the icons, so that launchers and docks show and group it as Decks (`app.cratemusic.decks`).
`make uninstall-desktop` removes them.
Without it, Decks keeps its settings and local library in `~/.cratedecks/` on Linux.

## Connecting to a Crate server

1. Start Decks. With no server yet, the first start offers to connect one; later, use *Preferences → Crate → Add server*.
2. Enter the server's address, for example `https://crate.example.com`.
3. Decks checks the server's capabilities. It refuses a server that does not accept Decks or needs a newer version.
4. Sign in with your Crate account, by password or in the browser.

The library in the sidebar, Crate's analysis and Smart Mix need Crate 3.4.0 or later; synced cues and corrections need 3.5.0 (see [Versions](#versions)).

## Contributing

- Report bugs and ideas in [Crate's issues](https://github.com/thecrateapp/crate/issues): Decks has no issue tracker of its own.
- Code style, the build in depth and the pre-commit hooks: [CONTRIBUTING.md](CONTRIBUTING.md). Commits follow conventional commits, such as `feat(decks): …`.
- Crate's own code lives in `src/crate/`, `src/library/crateserver/` and `src/test/crate/`. Every change to an inherited file is listed in [CRATE_PATCHES.md](CRATE_PATCHES.md).
- Project notes and rules: [CRATE.md](CRATE.md) and [AGENTS.md](AGENTS.md).

## License and credits

Decks is free software: you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, either version 2 of the License or (at your option) any later version.
See [LICENSE](LICENSE), which keeps the original notice: Copyright (C) 2001-2026 Mixxx Development Team.

- **Mixxx:** Decks builds on the work of the Mixxx contributors.
- **Fonts:** Roboto, Bricolage Grotesque and JetBrains Mono, under the SIL Open Font License 1.1 (`res/fonts/`).
- **Icons:** Solar Icons Set by 480 Design, under CC BY 4.0, recoloured for the skin (`tools/crate-design/svg/solar/`).
