# Installing Decks on macOS

Text for the macOS part of the release notes (`docs/releases/decks-vX.Y.Z.md`).

Download the DMG for your Mac: `arm64` for Apple silicon (M1 and later),
`x86_64` for Intel. Open it and drag **Decks** to **Applications**. Decks needs
macOS 11 or later.

## The first start: Gatekeeper

Decks is signed ad hoc, not with an Apple Developer ID, and it is not notarised
by Apple. The first time you open it, macOS stops it with a message such as
"Apple could not verify “Decks” is free of malware". To open it anyway:

1. Open Decks once from Applications and close the message with **Done**.
2. Open **System Settings → Privacy & Security**. Near the bottom it says that
   Decks was blocked. Click **Open Anyway** and confirm with your password or
   Touch ID.
3. Open Decks again and click **Open**.

macOS remembers the choice. A new version of Decks asks again.

If macOS says instead that “Decks” is damaged and can't be opened, the
download still carries its quarantine flag. Remove it in Terminal, then open
Decks again:

```shell
xattr -dr com.apple.quarantine /Applications/Decks.app
```

## Permissions

- **Local network:** the first time Decks connects to a Crate server on your
  network, macOS asks whether Decks may find devices on local networks. Allow
  it, or Decks cannot reach the server. You can change it later in **System
  Settings → Privacy & Security → Local Network**.
- **Microphone:** macOS asks the first time you use an audio input
  (microphone, auxiliary input or vinyl control).

## Where Decks keeps its data

Settings, library and log are in
`~/Library/Containers/app.cratemusic.decks/Data/Library/Application Support/Crate/Crate Decks/`.
Decks never reads or moves the settings of a Mixxx installed on the same Mac.
