# Decks: the live mix display

Status: design approved by Diego in conversation on 2026-12-03, with the phrase rule on option A. Waiting for
Diego's review of this document. Implementation plan to follow.

## Goal

The hero mockup of `decks.cratemusic.app` shows a DJ what Smart Mix is doing while it mixes. Decks 1.0.0-beta does
not show most of it. Decks gets those elements, working, before the site goes live, and ships them in a second beta.
The site keeps its own graph of the real curves.

Two of them were approved at GU1 as proposals ("Regla de frase bajo el overview", "Línea de Smart Mix en el deck",
`2026-11-02-crate-decks-design.md` §14), laid out in the skin to be connected in F5 and F6, and never connected:
their controls stay 0.

## What is already there

- Beat grid on the scrolling waveforms: one line per beat, all alike.
- Intro and outro marks and ranges on both waveforms.
- The Smart Mix view in the library pane, with the transition window, the bass swap, the tempo and both decks'
  levels as the director plays them (`TransitionPlanViewModel::levels()`, from `curves::transitionGain()`).
- The mixer controls the director moves (pregain, low EQ, crossfader, rate): the knobs, fader and meters follow.

## Elements

| # | Element | Where | Shows |
| --- | --- | --- | --- |
| 1 | Smart Mix line | Each deck, under the transport | The next transition, its kind, a lane and a countdown |
| 2 | Mix marks | Scrolling waveforms | Outgoing: mix start, bass swap, exit. Incoming: entry, bass swap |
| 3 | Mix span lane | Under each overview | A dotted stroke ("1 5") over the part of the track the transition takes |
| 4 | Bar lines | Beat grid of the scrolling waveforms | Every fourth beat from the downbeat stronger |
| 5 | Phrase rule | Under the overview | Bar and beat, and the position in a block of 16 bars |
| 6 | "Cached" | Deck head | The loaded track is complete in the audio cache |
| 7 | Low EQ and crossfader lanes | Smart Mix view | Both decks' bass cut and the crossfader's blend over the transition |

## Behaviour

### The mix in progress

One model without widgets, `crate::LiveMix` (`src/crate/smartmix/`), answers "which transition is coming or playing
between which decks". Elements 1 to 3 only read it.

- With Auto DJ in Crate Smart Mix mode it follows `AutoDJSmartMixAdapter`: the director's plan once it has one, and
  before that the cached plan of the next edge (a new read-only accessor on the adapter).
- With Auto DJ off it follows `SmartMixAssist`: its plan from Ready on. With Auto DJ on in another mode it is
  empty.
- It publishes: both groups, the plan, the phase (planned, prepared, running), the moments in each track's own time
  (mix start, bass swap, exit; entry and bass swap on the incoming track), the time to the start and the progress.
- Without a transition, or when the tracks of the decks change, it is empty and everything that reads it clears.
- It runs on the main thread. Moments change with the plan; countdown and progress tick at 10 Hz.

### 1. Smart Mix line

| Deck | Waiting | Running |
| --- | --- | --- |
| Outgoing | `Smart Mix · next → B · beatmatch · bass swap`, countdown to the start | The same text, time left |
| Incoming | `Smart Mix · incoming from A · enters at intro cue` (or at `m:ss`), the outgoing bar of the entry | `mixing` |

The kinds read "beatmatch", "crossfade" and "gapless"; "bass swap" only with a bass handoff. The lane fills towards
the start, then with the progress. Without a transition the line is empty and keeps its height, so the deck does not
move.

### 2. Mix marks

Four controls per deck, in engine samples and -1 without a value: `[ChannelN],crate_mix_start_position`,
`crate_mix_entry_position`, `crate_bass_swap_position`, `crate_mix_end_position`. The skin declares ordinary
`<Mark>`s on them in the deck colour, so no Mixxx file changes.

### 3. Mix span lane

A widget of Crate's that takes a slot of the skin under the overview, as `DownloadedRanges` does. Outgoing: from the
mix start to the exit. Incoming: from the entry for the plan's duration at the incoming tempo.

### 4. Bar lines

- `[ChannelN],crate_downbeat_position` (engine samples, -1 without): set on track load from the track's Crate profile
  (`downbeatAnchorMs`), only with a time signature of 4 or none, and only when a beat of the track's grid lies within
  10 ms of the anchor. A grid the DJ moved away from the anchor gets no bars.
- The beat renderers (`waveformrenderbeat.cpp`, software and `allshader`) draw the beats whose distance from that
  beat is a multiple of 4 at twice the beat grid's opacity, capped at 100 %, and the other beats at half the bar's
  (at the default 90 % opacity a bar would otherwise look like any beat). This is a patch to Mixxx files, under
  `__CRATE__`, recorded in `CRATE_PATCHES.md`; the decision of which beat is a bar lives in a function of Crate's.
- Local tracks and tracks without a downbeat look as they do today.

### 5. Phrase rule

- Option A, chosen: blocks of 16 bars counted from the track's first downbeat, from the grid and
  `crate_downbeat_position`. `Bar · 49.3`, a ruler of 64 beats with beat, bar and phrase ticks, `Phrase 4 · bar 1
  of 16`.
- Empty, keeping its height, without a downbeat.
- Known limit: on a track with an irregular intro, bar 1 of a block need not be the start of a musical phrase.
- Not now: Crate's analyzed phrases. The server does not send them in the profile, and their boundaries agree only
  moderately with a reference model (F1 0.49 at ±3 s, Smart Mix 3 design).

### 6. "Cached"

Per deck, replacing the global placeholder `[CrateDecks],show_track_state`: shown when the loaded track's file is a
complete file of the audio cache. Nothing for local files; a download already shows "Buffering" and its lane.

### 7. Low EQ and crossfader lanes

`TransitionPlanViewModel` gains the two curves, from the director's own functions: `curves::bassCutDb()` (flat with
no bass handoff, and left out when the bass stems swap instead) and `curves::crossfade()`. The crossfader lane is the
planned blend: the physical position also depends on the DJ's crossfader curve. The low EQ lane takes the bass
swap's stroke pattern, the same aspect; the crossfader gets its own pattern in the tokens. In a pane too short for all the lanes, these two go first, then the view falls back as it
does today.

## Layout

- Elements 1 and 5 show in the two-deck layout at full height. At 1366 × 768 (short layout) and in the compact
  decks of the four-deck layout they stay hidden, as approved at GU1.
- Elements 2, 3, 4 and 6 show in every layout that shows their host.
- Colours, sizes, dash patterns and fonts come from `res/crate-design/tokens.json`. Strings are translatable.

## Testing

- `LiveMix`, the line's and the rule's models and the plan view model: unit tests with the existing Smart Mix test
  environment (no real server, no sleeping).
- The bar decision: unit tests of Crate's function. Painting the lines in the GL renderer is a `TEST_GAP`.
- Skin: load tests for the new slots and marks, and the visibility at 1920 × 1080 and 1366 × 768.
- Evidence before merge: screenshots of the real app during a transition between two analyzed tracks, compared with
  the mockup. If the headless run cannot paint the waveforms, the PR says so and Diego checks elements 2 and 4 on
  their desktop.

## Out of scope

- Changes to the server, to the audio engine or to how transitions are played.
- The site (it follows in its own plan, on the second beta).
- Tagging and publishing the second beta: on Diego's word.
