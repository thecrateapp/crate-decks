# Smart Mix Stems · Gate STEM-G2 report

> **Input for Diego's gate STEM-G2** (stems playback and local refinement). As decided on
> 2026-11-10, the gate rests on automatic metrics on rendered transitions; nobody listened. The
> agent stops here: the gate is not decided, and nothing in the product changed. §5 gives one
> recommendation per decision, with its evidence.

- **Date:** 2026-12-03. The measurement started on 2026-12-01.
- **Plans:**
  - [Measurement plan](2026-11-30-stem-g2-measurement-plan.md).
  - [Smart Mix Stems implementation plan](2026-11-08-smart-mix-stems-implementation-plan.md): ST6, ST7 and Gate STEM-G2.
  - [G4 and G4b report](2026-11-19-decks-g4-g4b-report.md): the harness and SM5's metrics.
- **Decks code:** `origin/main` `6dde2f6c6c` (#61–#65: ONNX Runtime, GPU downloads, ST6.PR1,
  ST7 and ST6.PR2). On top, branch `test/decks-stem-g2` changes only:
  - the gated harness (`src/test/crate/decksg4render_test.cpp`);
  - the STEM-G2 tools (`tools/crate-stems/stem_g2/`);
  - this report.
- **Server:** the dev stack, read only (sign-in, plans, profiles, capabilities).
  - On 2026-12-01 it ran from `crate-main/crate` at `5e7a9d6ec`, with the Decks flags.
  - On 2026-12-02 another session re-created its API from `~/Code/Ninja/crate` (main
    `671eadd2f` plus local changes) and migrated the database from 166 to 177.
  - The agent left that session's services alone.
  - The survey was taken again against the API of 2026-12-03: its 254 v3 plans are identical,
    field for field, to those of 2026-12-01. The capabilities still announce `beatmatch`,
    `bass_handoff`, `long_beatmatch`, `stems` and `local_refinement`.
- **Outputs** (not committed): `~/Code/Ninja/crate-agents/handoffs/2026-12-01/stem-g2/`.
  - `survey.json`, `dry-run.json`, `pairs-g2.json`;
  - `renders/<pair>/<variant>/`: mix, each deck alone, traces and reports;
  - `renders/deviation.csv`, where re-rendered runs appear twice and the last row counts;
  - `metrics/metrics.json`, `dropouts.json`, `glitches.json` and `tables.md`;
  - `stems/`: decodes, stems, the tracks' copies with their sidecars, and the separation log.

**Decided (Diego, 2026-12-03):**

- **Approved:**
  - (1) stems playback on by default for tracks with a valid sidecar;
  - (4) length changes kept;
  - (5) keylock with stems.
- **Fix now, then measure again:**
  - finding 1: the director must refuse a refined plan whose start has passed, or Auto DJ must
    place the handover again for it;
  - finding 2: `AutoDJSmartMixAdapter::leadSecondsFor()` must account for the deck's rate, and
    the refinement must have a usable window;
  - finding 3: the false "First sound has been moved!" on sidecar loads.
- **Stem actions:** fix the gain compensation before turning them on (stage the outgoing deck's
  gain for the muted vocal stem, or limit muting to the full-level window; the agent's call, with
  evidence), then measure again.
- Decision (2), local refinement on by default, and decision (3), stem actions on by default, come
  back with the second round: §7.

## 1. Summary

| Decision | Recommendation | Main evidence (clean runs) |
| --- | --- | --- |
| Stems playback on by default | **Yes** | The deck on its sidecar plays the file bit for bit on 26 of 31 pairs, and within −130 dBFS on the other 5. Every loudness, bass and stem metric is the same on 28 of 28 pairs. |
| Local refinement on by default | **Yes, after fixing finding 1** | Voice on voice: 6 better, 0 worse (all runs, p 0.03). Vocal stems overlap: 7 better, 0 worse. Net on SM5's four: 6 / 15 / 3. But the refinement starts 28–35 s late when it picks an earlier option (3 of 6 refined pairs). |
| Stem actions on by default | **No, not yet** | Muting the outgoing vocals takes the vocal stems overlap to about 0, but deepens the loudness dip (7 worse, 1 better against v3, p 0.07). YAMNet hears no gain over the refinement alone. Only `muteOutgoingVocals` was ever chosen. |
| Length changes kept | **Keep; the evidence is thin** | Chosen on 1–2 of 254 edges. On the only rendered one (b09), voice on voice fell from 4.3 s to 0.6–1.0 s and the dip from 6.4 to 4.5 LU. |
| Keylock with stems | **Yes** | Keylock pass, clean runs: net 3 / 18 / 2. Beat clash 5 better, 1 worse. Transients are not smeared (spectral flux ratio 3.03 against 2.96). The mix beat interval CV is worse on 5 of 23 (p 0.06). |

**Findings in the product** (not fixed here):

1. **A refinement to an earlier option starts late.** Auto DJ places its handover for the
   server's plan.
   - When LocalRefiner picks a candidate that mixes earlier (30 of the 91 dry-run refinements,
     by up to 95 s), the director still takes it while Armed, although its cue has passed.
   - The director then starts late and jumps the incoming deck forward: by 30.4, 34.7 and 28.9 s
     on r01, r02 and r04, in every local variant.
   - This is G4's finding 1, caused this time by the refinement.
2. **The Armed window is about 2 s, and with the deck off its tempo it is often gone.**
   - The D15 rule accepts a refinement only while the director is Armed. Auto DJ hands over
     `kLeadMarginSeconds` (2 s) before the director prepares, so the director is Armed for
     about 2 s (median 2.03 s).
   - When the handover comes later, the refinement is refused: 4 of 16 refinements at rate 1.
   - With the outgoing deck 3 % fast (the keylock pass), the median Armed time is 0 ms, even in
     `v3-kl`, and 10 of 17 refinements were refused. `AutoDJSmartMixAdapter::leadSecondsFor()`
     does not account for the deck's rate.
3. **Loading a sidecar logs "First sound has been moved! The beatgrid and other annotations
   are no longer valid"**, on every load. `CachingReaderWorker::verifyFirstSound()` checks the
   8-channel sidecar against the stereo track's first sound. Nothing else changes; the warning
   is false.

## 2. Method

### 2.1 Stems

The plan asked for Decks' own separation. Decks' `build/` has no ONNX Runtime
(`CRATE_INFERENCE` off), and enabling it means rebuilding all of `mixxx-lib` (a public define).
So each track was separated in three steps that keep Decks' model, runtime and file format:

1. `CrateDecksStemG2Prep.DecodesTheTracks` decodes the track as `StemSeparator::decode()` does:
   `SoundSourceProxy`, stereo, and `crate::Resampler` to 44.1 kHz for the 5 tracks at 48 and
   96 kHz.
2. `tools/crate-stems/stem_g2/separate.py` runs Decks' model, `htdemucs-onnx-1` (the manifest's
   SHA-256), with ONNX Runtime 1.31.1 and its CUDA provider on the RTX 4060 Laptop GPU.
   - CUDA 13 and cuDNN 9 come from the nvidia-* wheels of `tools/crate-stems/requirements.txt`.
   - The DSP around the graph is `stems_dsp.separate()`, the reference that
     `stemseparator_test.cpp` checks the C++ separator against (SDR of at least 60 dB per stem).
   - 138 tracks, 584 minutes of audio, in about 47 minutes: 12.5 times real time; a 5-minute
     track in about 24 s.
3. `CrateDecksStemG2Prep.WritesTheSidecars` writes each sidecar with `StemSidecarWriter`, beside
   a copy of the track. All 138 are valid for their copy (`StemSidecar::isValidFor()`), with no
   residual sample clipped.

### 2.2 Pairs

From the dev stack's 254 surveyed edges (138 tracks), `select_pairs.py` picked 32 pairs:

| Group | Pairs | Rule |
| --- | --- | --- |
| G4 (g01–g10) | 10 | G4's pairs, the same edges |
| Beatmatch family (b01–b10) | 10 | Edges the server beatmatches, with voice on at least one side. Only 1 qualifying edge was left in "G3 · Electronic" and 1 in "G3 · Auto DJ (industrial EBM)"; the other 8 come from the other G3 playlists. The survey has 22 beatmatch edges, 14 of them voiced; the 32 pairs hold 14 beatmatch edges. |
| Refined (r01–r06) | 6 | The edges the dry run's refiner (with stem actions) changes most |
| Control (c01–c06) | 6 | Edges it keeps, with the most vocal stems overlap first |

### 2.3 Variants and runs

The G4 harness runs the real engine, `AutoDJProcessor`, `AutoDJSmartMixAdapter` and
`SmartMixDirector`, as in the G4 report §2.1, with these changes:

- Each deck has the stem channels `PlayerManager` gives a main deck.
- Variants with stems play the tracks' copies, so `stem_count` is 4 and the decks play their
  sidecars through ST6.PR1's hook. The others play the files, which have no sidecar.
- Local variants get a `StemEvidenceStore` with the sidecar's levels, and the app's
  `deckPlaysStems` (`stem_count` of 4).
- The evidence is fetched before playback starts. The app asks for it with the next plans,
  minutes ahead; the harness engine runs faster than real time.

| Variant | Stems playback | Local refinement | Note |
| --- | --- | --- | --- |
| `v3` | off | off | Baseline |
| `v3-stems` | on | off | Transparency |
| `v3-local` | off | on, no stem actions (the decks play no stems) | |
| `v3-local-stems` | on | on, with stem actions | As shipped |
| `v3-kl` | off | off | Keylock pass baseline: both decks keylocked, outgoing deck at +3 % |
| `v3-local-stems-kl` | on | on | Keylock pass |

There are 192 runs, each in two passes (the mix, and each deck alone).

**Reader dropouts.** The harness runs the engine about 20 times faster than real time, and the
machine was busy (load average about 13 from other sessions). In 28 runs, mostly with stems (an
8-channel FLAC costs more to decode), the caching reader fell behind, and a deck played silence
for up to 7.5 s. These are not stems' fault: g03 had a dropout in `v3`.

- `dropouts.json` finds silence (windows under −90 dBFS) inside the playing range.
- `glitches.json` finds sudden gaps in the mix (100 ms more than 15 dB under both sides).
- Every flagged run was rendered again at 4 or 8 ms of real time per buffer
  (`CRATE_DECKS_G4_PACING_US`). All 192 now pass. The gaps that remain in g01, g02 and r04 sit
  at the same times in all six variants: they are the music's own breaks.

**Clean runs.** "Clean" comparisons leave out runs where the director started more than 100 ms
late: 28 runs (§A).

- Late starts in `v3` and `v3-stems` (b04, c03, g09, r06) come from the harness: Auto DJ's
  handover varies from run to run.
- In the refined pairs, the late start is the refinement's effect (finding 1). Those pairs
  appear in "all runs".

### 2.4 Metrics

- **SM5's metrics**, through `decks_g4/metrics.py` `measure_decks()`, unchanged: beat clash and
  phase (Beat This!), voice on voice (YAMNet), bass on bass, and EBU R128 step, bump, dip and
  slope.
- **Vocal and bass stems overlap.** Time with both decks at full level (SM5's mask) and their
  vocals, or their basses, audible and present. "Audible" uses the stem gains the engine played,
  from the trace; "present" uses the tracks' own stem evidence where the decks were. Bass also
  takes the EQ cut.
- **Transparency.** The outgoing deck alone on its sidecar (`v3-stems`) against the same deck on
  the file (`v3`), before the director prepares. The two renders are aligned by cross-correlation
  and then subtracted.
- **Transient sharpness.** The 95th percentile of each deck's positive spectral flux over its
  median, during the transition.
- **Comparisons.** Better and worse as in G4: beyond SM5's noise floors, net on SM5's four
  (beat clash, voice on voice, step, dip), with a two-sided sign test. With 24–28 pairs, it
  flags moderate effects. Stems overlap uses a floor of 480 ms, like voice on voice.

## 3. Results

### 3.1 What the refiner changes: the dry run over 254 edges

`CrateDecksG4Render.RefinerDryRun` ran in Auto DJ's context, with each track's own stems.

| Refinement | Refined | Changes | Starts earlier than the server's plan | Median score gain |
| --- | ---: | --- | ---: | ---: |
| Without stem actions | 91 of 254 (36 %) | another option 89, 8 bars 2 | 30, by up to 95 s | 0.046 |
| With stem actions | 106 of 254 (42 %) | another option 85, mute outgoing vocals 36, 8 bars 1 | 28 | 0.055 |

The refiner never chose `drumsOnlyEntry` or `bassOnStems`. 82 of the 91 refined edges are
adaptive: most of the menu's options differ by phrase, not by mode.

### 3.2 What the director played

| Variant | Refined by the refiner | Played as `decks_local` | Refused (director already Preparing) | Late start > 100 ms |
| --- | ---: | ---: | ---: | ---: |
| `v3-local` | 16 | 12 | 4 | 7 (4 caused by the refinement) |
| `v3-local-stems` | 17 | 15 | 2 | 6 (4 caused by the refinement) |
| `v3-local-stems-kl` | 17 | 7 | 10 | 8 (3 caused by the refinement) |

The only stem action played was `muteOutgoingVocals`: 7 runs, and 4 in the keylock pass.

### 3.3 Against the baselines, clean runs

| Comparison | Pairs | Net on SM5's four: better / same / worse (p) | Voice on voice | Vocal stems overlap | Bass stems overlap | Loudness dip |
| --- | ---: | --- | --- | --- | --- | --- |
| Stems playback (`v3-stems` vs `v3`) | 28 | 0 / 26 / 2 (0.50) | 0 / 26 / 2 | 0 / 28 / 0 | 0 / 28 / 0 | 0 / 28 / 0 |
| Refinement (`v3-local` vs `v3`) | 24 | 6 / 15 / 3 (0.51) | 6 / 18 / 0 | 7 / 17 / 0 | 0 / 23 / 1 | 4 / 16 / 4 |
| As shipped (`v3-local-stems` vs `v3`) | 24 | 2 / 16 / 6 (0.29) | 5 / 18 / 1 | 8 / 16 / 0 | 2 / 22 / 0 | 1 / 16 / 7 (p 0.07) |
| Stem actions (`v3-local-stems` vs `v3-local`) | 25 | 4 / 15 / 6 (0.75) | 0 / 23 / 2 | 1 / 24 / 0 | 3 / 22 / 0 | 1 / 19 / 5 |
| Keylock pass (`v3-local-stems-kl` vs `v3-kl`) | 23 | 3 / 18 / 2 (1.00) | 1 / 21 / 1 | 3 / 20 / 0 | 1 / 22 / 0 | 0 / 21 / 2 |

All runs, with late starts (§A): refinement 9 / 19 / 4; voice on voice 6 better, 0 worse
(p 0.03); vocal stems overlap 9 better, 0 worse.

Means, clean runs, `v3-local-stems` against `v3`:

| Metric | `v3-local-stems` | `v3` |
| --- | ---: | ---: |
| Voice on voice (ms) | 259 | 1,044 |
| Vocal stems overlap (ms) | 2 | 1,902 |
| Bass stems overlap (ms) | 465 | 743 |
| Loudness dip (LU) | 7.61 | 6.86 |
| Steepest change (LU/s) | 2.43 (0 better, 5 worse, p 0.06) | 2.10 |

### 3.4 Transparency of stems playback

On the 31 comparable pairs (377 s of audio before the transitions):

- 26 are identical to the bit;
- 5 differ by at most −130 dBFS peak and −142 dBFS RMS: float rounding of the sum of four stems;
- g09 is not comparable: one of its runs started 44 s late.

In the mix, every loudness, bass and stem metric of `v3-stems` is the same as `v3` on 28 of 28
clean pairs. Two pairs measure more voice on voice: g01 (0 against 770 ms) and b09 (4.3 against
5.8 s). Both are beatmatched, and their incoming deck is stretched with keylock, which RubberBand
renders on four stems instead of one stereo signal. YAMNet's 480 ms floor is crossed by one or
two windows.

## 4. Findings in detail

1. **Earlier refinements start late (product, LocalRefiner and AutoDJSmartMixAdapter).**
   - r01, r02 and r04 were refined to options 48, 45 and 45 s earlier than the server's plan.
   - Auto DJ had handed over about 10 s before the server's start, so the director, still
     Armed, took a plan whose cue had passed. It started 28.9–34.7 s late and jumped the
     incoming deck forward by as much: the listener misses that much of the incoming track.
   - In the dry run, 30 of 91 refinements start earlier than the server's plan.
   - Proposal:
     - LocalRefiner gets the outgoing deck's position, and leaves out options whose start is
       within the director's preparation lead of it;
     - or the adapter places Auto DJ's handover for the earliest start of the menu.
   - Either is a small change with a unit test, then a re-render of the refined group only.
2. **The Armed window is about 2 s, and gone off tempo (product, AutoDJSmartMixAdapter).**
   - The refinement can only land in that window (D15).
   - With the evidence ready (prefetched), it is taken when the handover is on time. It is
     refused when the handover lands inside the 8 s preparation lead: 4 of 16 runs at rate 1,
     and 10 of 17 with the outgoing deck at +3 %.
   - The median Armed time is 2.03 s at rate 1 and 0 ms in the keylock pass, in `v3-kl` too.
     The handover lead does not convert track time into real time at the deck's rate.
   - Proposal:
     - refine when the plan is cached (when `requestAhead()` brings the next plans), not at
       the handover;
     - convert the lead by the outgoing deck's rate.
3. **False "First sound has been moved" warning on every sidecar load (product, ST6.PR1).**
   `verifyFirstSound()` reads the stem source's 8 channels against a stereo first sound. It is
   harmless, but it is noise in every log. Proposal: skip the check for a sidecar source, or
   check the stem sum.
4. **The harness needs real time for the reader (harness).** At 1 ms of real time per 23 ms
   buffer on a busy machine, the caching reader falls behind. Stem decks fall behind more
   often (8-channel FLAC). `CRATE_DECKS_G4_PACING_US` sets it, and the outputs carry
   `dropouts.json`. TEST_GAP: the CPU cost of 8-channel sidecar decoding on a slow machine at
   real time.

## 5. The decisions for Diego

**1. Stems playback on by default for tracks with a valid sidecar.**

- **Recommendation: yes.**
- The sidecar plays the file exactly (§3.4). Every metric except YAMNet's voice on voice is the
  same on all 28 clean pairs; YAMNet differs on 2 stretched beatmatches.
- Finding 3 is cosmetic.

**2. Local refinement on by default.**

- **Recommendation: yes, once finding 1 is fixed and the refined group is rendered again;
  until then, off.**
- What it fixes, it fixes:
  - voice on voice: 6 better, 0 worse (p 0.03 over all runs);
  - vocal stems overlap: 7 better, 0 worse (clean);
  - net on SM5's four: 6 / 15 / 3 clean, 9 / 19 / 4 overall;
  - the control edges stay identical.
- But 3 of the 6 most-changed edges start about 30 s late because of finding 1, which a set
  would hear.
- Finding 2 makes it miss a quarter of its refinements at rate 1. This costs nothing; it only
  limits the gain.

**3. Stem actions on by default.**

- **Recommendation: no, not yet.**
- The only action ever chosen is muting the outgoing vocals. It takes the vocal stems overlap to
  about 0 (2 ms against 104 ms with the refinement alone). YAMNet hears no improvement (0 better,
  2 worse).
- It deepens the loudness dip:
  - 1 better, 5 worse against the refinement alone;
  - 1 better, 7 worse against `v3`, p 0.07; the mean goes from 6.86 to 7.61 LU;
  - the steepest change is worse on 5 of 24 (p 0.06).
- The muted vocals take level out of the overlap, and nothing restores it.
- Proposal: before turning them on, stage the outgoing deck's gain for the muted stem (or
  limit muting to the full-level window), and render the refined group again.
- `drumsOnlyEntry` and `bassOnStems` were never chosen, on 254 edges: there is no evidence
  either way.

**4. Length changes (SM3-D1 length steps) kept.**

- **Recommendation: keep them.** They are rare and harmless, and the one rendered case is
  better.
- The refiner chose a length step on 2 edges of 254 (1 with stem actions).
- On the only rendered one, b09 (16 to 8 bars), with the refinement taken:
  - voice on voice fell from 4,320 to 580 ms (`v3-local`) and 960 ms (`v3-local-stems`);
  - the dip went from 6.4 to 4.5 LU.
- One pair cannot validate the approximation (the other components stay those of the original
  length).

**5. Keylock with stems.**

- **Recommendation: yes.**
- Stretched stem decks against stretched file decks, clean, net 3 / 18 / 2:
  - beat clash: 5 better, 1 worse;
  - phase error: 5 better, 2 worse;
  - loudness: the same, except the dip, 2 worse.
- Transients are not smeared: spectral flux p95/median 3.03 against 2.96 outgoing, 3.46 against
  3.44 incoming.
- The mix's beat interval CV is worse on 5 of 23 (p 0.06), from 0.07 to 0.09 on average. It is
  worth one listen on a stretched beatmatch, but it does not block.
- In this pass, finding 2 left the refinement out of 10 of 17 runs: what was measured is mostly
  stems playback under keylock.

## 6. Reproduce

```bash
G2=~/Code/Ninja/crate-agents/handoffs/2026-12-01/stem-g2   # with live.env (0600), tracks.json
# Survey (monorepo decks_g4 tools, exported from origin/main into $G2/tools)
python3 -I $G2/tools/tools/smart-mix-eval/decks_g4/survey.py \
  --music-root ~/Code/Ninja/crate-main/crate/test-music --output $G2/survey.json
# Stems: decode, separate on the GPU, write the sidecars
CRATE_DECKS_G4_TRACKS=$G2/tracks.json CRATE_DECKS_G4_STEMS_DIR=$G2/stems \
  build/mixxx-test --gtest_filter='CrateDecksStemG2Prep.DecodesTheTracks'
<tools/crate-stems venv>/bin/python tools/crate-stems/stem_g2/separate.py \
  --stems-dir $G2/stems --model htdemucs-onnx-1.onnx
CRATE_DECKS_G4_TRACKS=$G2/tracks.json CRATE_DECKS_G4_STEMS_DIR=$G2/stems \
  build/mixxx-test --gtest_filter='CrateDecksStemG2Prep.WritesTheSidecars'
# Dry run, pairs, renders (CRATE_DECKS_LIVE_* of live.env)
CRATE_DECKS_G4_PAIRS=$G2/survey.json CRATE_DECKS_G4_DRY_RUN=1 CRATE_DECKS_G4_STEMS_DIR=$G2/stems \
  CRATE_DECKS_G4_OUT=$G2 build/mixxx-test --gtest_filter='CrateDecksG4Render.RefinerDryRun'
python3 tools/crate-stems/stem_g2/select_pairs.py --survey $G2/survey.json \
  --g4-pairs ~/Code/Ninja/crate-agents/decks-g4/pairs.json --dry-run $G2/dry-run.json \
  --output $G2/pairs-g2.json
CRATE_DECKS_G4_PAIRS=$G2/pairs-g2.json CRATE_DECKS_G4_OUT=$G2/renders \
  CRATE_DECKS_G4_STEMS_DIR=$G2/stems \
  CRATE_DECKS_G4_VARIANTS=v3,v3-stems,v3-local,v3-local-stems,v3-kl,v3-local-stems-kl \
  build/mixxx-test --gtest_filter='CrateDecksG4Render.RendersAutoDJTransitions'
# Runs with a dropout again, slower: CRATE_DECKS_G4_ONLY=<pair> CRATE_DECKS_G4_VARIANTS=<...>
#   CRATE_DECKS_G4_PACING_US=4000 (or 8000)
# Metrics (analysis worker image, the monorepo's tools and app at /repo) and tables
docker run --rm --user $(id -u):$(id -g) -e HOME=/tmp -v $G2/tools:/repo:ro -v $G2:/g2 \
  -v $PWD/tools/crate-stems/stem_g2:/stem_g2:ro --entrypoint python crate-analysis-worker:latest \
  /stem_g2/metrics.py --pairs /g2/pairs-g2.json --runs /g2/renders --output /g2/metrics --jobs 6
python3 tools/crate-stems/stem_g2/tables.py --g2 $G2 > $G2/tables.md
```

## 7. Second round (2026-12-03): the fixes, measured again

Branch `fix/decks-stem-g2-findings`, on this branch's harness. Diego's decisions of 2026-12-03 asked
for findings 1–3 and the stem actions' gain to be fixed, then measured again.

**The fixes:**

- **Finding 1, a refinement to an earlier option started late:**
  - Auto DJ places its handover for the refined plan when it mixes earlier;
  - the refiner leaves out options the director can no longer start on time
    (`LocalRefiner::Input::earliestStartMs`);
  - `SmartMixDirector::refine()` refuses a plan that starts less than 1 s (real time) ahead
    (`kMinRefinementLeadMs`).
- **Finding 2, the handover lead ignored the deck's rate.** `leadSecondsFor()` subtracted the
  plan's start, in track seconds, from Auto DJ's fade, in the deck's real seconds (track seconds
  over its rate). It now converts the plan's start by the outgoing deck's rate, so a deck off its
  tempo keeps the director's margin. When the evidence of a track arrives, a handover not made
  yet is placed again.
- **Finding 3, the false "First sound has been moved!".** The check reads the mix of a stem
  source's four stems (`cachingreaderworker.cpp`, +21; listed in `CRATE_PATCHES.md`).
- **Stem actions, the gain.** The agent's call: limit muting to the full-level window. The
  outgoing vocals now fade just before both decks reach full level (`curves::fullLevelStart()`),
  where they would collide and where the refiner measures the collision. Staging the outgoing
  gain up instead would break the plan's peak limit, because Smart Mix only lowers a deck.

**Method:** the same 32 pairs and stems.

- `v3` and `v3-stems` are round 1's runs; nothing in their code path changed.
- `v3-local`, `v3-local-stems`, `v3-kl` and `v3-local-stems-kl` were rendered again with the
  fixes, at 4 ms of real time per buffer. 23 runs with a reader dropout or gap were rendered again
  at 8–20 ms. All 192 runs pass both checks, and one empty run was rendered again.
- Round 1's renders and metrics are in `renders-round1/` and `metrics-round1/`.

### 7.1 Before and after, finding by finding

| Finding | Measure | Round 1 | Round 2 |
| --- | --- | --- | --- |
| 1. Earlier refinement starts late | Refined runs that started late, all local variants | 11 (r01, r02 and r04 by 27–35 s; b01 by 1.4 s) | **0** |
| 2. Armed window | Median Armed time, keylock pass (`v3-kl` / `v3-local-stems-kl`) | 0 / 0 ms | **1,974 / 1,981 ms** |
| 2. Armed window | Runs with no Armed time, keylock pass | 21 / 24 of 32 | **8 / 9** |
| 2. Armed window | Refinements chosen but not played, keylock pass | 10 of 17 | **5 of 17** |
| 2. Armed window | Refinements played, keylock pass | 7 | **12** |
| 3. False first-sound warning | Warnings in the render logs | 312 | **0** |
| Stem actions | Dip, `v3-local-stems` vs `v3-local` (clean): better / same / worse | 1 / 19 / 5 | 1 / 20 / 5 |
| Stem actions | Dip, `v3-local-stems` vs `v3` (clean) | 1 / 16 / 7 (p 0.07) | 3 / 18 / 6 (p 0.51) |
| Stem actions | Steepest change, `v3-local-stems` vs `v3` (clean) | 0 / 19 / 5 (p 0.06) | 0 / 20 / 6 (p 0.03) |

At rate 1, the median Armed time stays about 2.0 s, as designed. The refinements still not played
(3, 5 and 5 runs per local variant) all fall in runs whose director never was Armed: Auto DJ
handed over inside the director's preparation lead. In two of those pairs (g09, r06) the same
happens in `v3`, which no fix touches.

- Cause: the harness starts the outgoing deck only 25 s before the earliest start, and in those
  pairs Auto DJ places its handover after that point has passed.
- TEST_GAP: whether the re-placement after late evidence leaves the same gap in a set, where the
  evidence is asked for minutes ahead.

### 7.2 Against the baselines, clean runs, round 2

| Comparison | Pairs | Net on SM5's four: better / same / worse (p) | Voice on voice | Vocal stems overlap | Bass stems overlap | Loudness dip |
| --- | ---: | --- | --- | --- | --- | --- |
| Stems playback (`v3-stems` vs `v3`; round 1) | 28 | 0 / 26 / 2 (0.50) | 0 / 26 / 2 | 0 / 28 / 0 | 0 / 28 / 0 | 0 / 28 / 0 |
| Refinement (`v3-local` vs `v3`) | 26 | 6 / 16 / 4 (0.75) | 7 / 17 / 2 | 9 / 17 / 0 | 3 / 22 / 1 | 7 / 15 / 4 |
| As shipped (`v3-local-stems` vs `v3`) | 27 | 3 / 16 / 8 (0.23) | 6 / 18 / 3 | 11 / 16 / 0 | 2 / 25 / 0 | 3 / 18 / 6 |
| Stem actions (`v3-local-stems` vs `v3-local`) | 26 | 2 / 18 / 6 (0.29) | 2 / 20 / 4 | 3 / 23 / 0 | 1 / 24 / 1 | 1 / 20 / 5 |
| Keylock pass (`v3-local-stems-kl` vs `v3-kl`) | 25 | 9 / 12 / 4 (0.27) | 7 / 18 / 0 (p 0.02) | 10 / 15 / 0 | 2 / 23 / 0 | 2 / 16 / 7 |

Means, clean runs: `v3-local-stems` against `v3-local`.

| Metric | `v3-local-stems` | `v3-local` |
| --- | ---: | ---: |
| Vocal stems overlap (ms) | 2 | 303 |
| Voice on voice, YAMNet (ms) | 542 | 323 |
| Loudness dip (LU) | 7.34 | 7.12 |

### 7.3 Decisions (2) and (3) again

**2. Local refinement on by default.**

- **Recommendation: yes, without stem actions.**
- No refinement starts late any more: 0 runs, against 11.
- Against `v3` it brings:
  - voice on voice: 7 better, 2 worse;
  - vocal stems overlap: 9 better, 0 worse;
  - bass stems overlap: 3 better, 1 worse;
  - loudness dip: 7 better, 4 worse;
  - net on SM5's four: 6 / 16 / 4.
- The edges it leaves alone stay identical.
- The keylock pass now plays 12 refinements instead of 7.

**3. Stem actions on by default.**

- **Recommendation: no, keep them off.**
- Muting only from the full-level window did not repair the loudness: against the refinement
  alone, the dip is still worse on 5 pairs and better on 1, as in round 1.
- Against `v3`, the steepest change is worse on 6 of 27 (p 0.03).
- The action removes the collision the stems measure (303 to 2 ms). But YAMNet, which hears the
  mix as a listener would, measures more voice on voice, not less: 2 better, 4 worse; the mean
  goes from 323 to 542 ms. The muted vocals leave the outgoing deck's other stems, which YAMNet
  still hears as voice.
- Making up the vocals' level needs a boost that the plan's peak limit does not allow.
- Proposal: keep the code, which is tested and plays only on stem decks, behind the default
  "off". Revisit it if the server's limits ever leave headroom to restage the outgoing deck.

## Appendix A: the tables

Generated by `tools/crate-stems/stem_g2/tables.py` from the final runs. "Clean" leaves out the
runs listed at the end. "Refined (with stems)" in the per-pair table is the refiner's choice,
which the director may have refused (§3.2).

### Refinement dry run over the surveyed edges

| Refinement | Edges | Scored | Refined | Changes | Start against the server's | Median score gain | Server mode of refined |
| --- | ---: | ---: | ---: | --- | --- | ---: | --- |
| without stem actions | 254 | 254 | 91 (36 %) | option 89, 8 bars 2 | 30 earlier / 61 same or later (median 0.00 s) | 0.046 | adaptive 82, beatmatch 9 |
| with stem actions | 254 | 254 | 106 (42 %) | option 85, mute outgoing vocals 36, 8 bars 1 | 28 earlier / 78 same or later (median 0.00 s) | 0.055 | adaptive 97, beatmatch 9 |

### The runs

| Variant | Runs | Mixed by the director | decks_local | Stem actions played | Late start > 100 ms | Median abs. start offset (ms) |
| --- | ---: | ---: | ---: | --- | ---: | ---: |
| v3 | 32 | 32 | 0 | none | 3 | 15.3 |
| v3-stems | 32 | 32 | 0 | none | 2 | 15.3 |
| v3-local | 32 | 32 | 12 | none | 7 | 15.3 |
| v3-local-stems | 32 | 32 | 15 | muteOutgoingVocals 7 | 6 | 15.3 |
| v3-kl | 32 | 32 | 0 | none | 2 | 10.3 |
| v3-local-stems-kl | 32 | 32 | 7 | muteOutgoingVocals 4 | 8 | 13.6 |

### Summary against the baselines

| Comparison | Pairs | Net on SM5's four: better / same / worse | p | Voice on voice b/s/w | Vocal stems b/s/w | Bass stems b/s/w | Dip b/s/w |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1. Stems playback alone (v3-stems vs v3) | all (32) | 3 / 27 / 2 | 1.00 | 0 / 30 / 2 | 1 / 31 / 0 | 0 / 32 / 0 | 1 / 29 / 2 |
| 1. Stems playback alone (v3-stems vs v3) | G4 pairs (10) | 1 / 8 / 1 | 1.00 | 0 / 9 / 1 | 1 / 9 / 0 | 0 / 10 / 0 | 0 / 9 / 1 |
| 1. Stems playback alone (v3-stems vs v3) | beatmatch family (10) | 1 / 8 / 1 | 1.00 | 0 / 9 / 1 | 0 / 10 / 0 | 0 / 10 / 0 | 1 / 9 / 0 |
| 1. Stems playback alone (v3-stems vs v3) | refined (6) | 1 / 5 / 0 | 1.00 | 0 / 6 / 0 | 0 / 6 / 0 | 0 / 6 / 0 | 0 / 6 / 0 |
| 1. Stems playback alone (v3-stems vs v3) | control (6) | 0 / 6 / 0 | 1.00 | 0 / 6 / 0 | 0 / 6 / 0 | 0 / 6 / 0 | 0 / 5 / 1 |
| 2. Local refinement without stem actions (v3-local vs v3) | all (32) | 9 / 19 / 4 | 0.27 | 6 / 26 / 0 | 9 / 23 / 0 | 0 / 30 / 2 | 7 / 20 / 5 |
| 2. Local refinement without stem actions (v3-local vs v3) | G4 pairs (10) | 3 / 6 / 1 | 0.62 | 1 / 9 / 0 | 3 / 7 / 0 | 0 / 9 / 1 | 2 / 6 / 2 |
| 2. Local refinement without stem actions (v3-local vs v3) | beatmatch family (10) | 4 / 4 / 2 | 0.69 | 4 / 6 / 0 | 3 / 7 / 0 | 0 / 10 / 0 | 3 / 4 / 3 |
| 2. Local refinement without stem actions (v3-local vs v3) | refined (6) | 2 / 3 / 1 | 1.00 | 1 / 5 / 0 | 3 / 3 / 0 | 0 / 5 / 1 | 2 / 4 / 0 |
| 2. Local refinement without stem actions (v3-local vs v3) | control (6) | 0 / 6 / 0 | 1.00 | 0 / 6 / 0 | 0 / 6 / 0 | 0 / 6 / 0 | 0 / 6 / 0 |
| 3. Stems and local refinement (as shipped) (v3-local-stems vs v3) | all (32) | 4 / 20 / 8 | 0.39 | 6 / 25 / 1 | 11 / 21 / 0 | 2 / 29 / 1 | 4 / 17 / 11 |
| 3. Stems and local refinement (as shipped) (v3-local-stems vs v3) | G4 pairs (10) | 1 / 6 / 3 | 0.62 | 1 / 8 / 1 | 3 / 7 / 0 | 2 / 8 / 0 | 0 / 7 / 3 |
| 3. Stems and local refinement (as shipped) (v3-local-stems vs v3) | beatmatch family (10) | 3 / 5 / 2 | 1.00 | 4 / 6 / 0 | 4 / 6 / 0 | 0 / 10 / 0 | 3 / 3 / 4 |
| 3. Stems and local refinement (as shipped) (v3-local-stems vs v3) | refined (6) | 0 / 3 / 3 | 0.25 | 1 / 5 / 0 | 4 / 2 / 0 | 0 / 5 / 1 | 1 / 2 / 3 |
| 3. Stems and local refinement (as shipped) (v3-local-stems vs v3) | control (6) | 0 / 6 / 0 | 1.00 | 0 / 6 / 0 | 0 / 6 / 0 | 0 / 6 / 0 | 0 / 5 / 1 |
| 4. Stem actions (on top of the refinement) (v3-local-stems vs v3-local) | all (32) | 5 / 20 / 7 | 0.77 | 1 / 29 / 2 | 3 / 29 / 0 | 3 / 29 / 0 | 1 / 24 / 7 |
| 4. Stem actions (on top of the refinement) (v3-local-stems vs v3-local) | G4 pairs (10) | 2 / 4 / 4 | 0.69 | 0 / 9 / 1 | 0 / 10 / 0 | 3 / 7 / 0 | 1 / 6 / 3 |
| 4. Stem actions (on top of the refinement) (v3-local-stems vs v3-local) | beatmatch family (10) | 2 / 7 / 1 | 1.00 | 0 / 10 / 0 | 1 / 9 / 0 | 0 / 10 / 0 | 0 / 9 / 1 |
| 4. Stem actions (on top of the refinement) (v3-local-stems vs v3-local) | refined (6) | 1 / 3 / 2 | 1.00 | 1 / 4 / 1 | 2 / 4 / 0 | 0 / 6 / 0 | 0 / 4 / 2 |
| 4. Stem actions (on top of the refinement) (v3-local-stems vs v3-local) | control (6) | 0 / 6 / 0 | 1.00 | 0 / 6 / 0 | 0 / 6 / 0 | 0 / 6 / 0 | 0 / 5 / 1 |
| 5. Keylock pass: stems and refinement (v3-local-stems-kl vs v3-kl) | all (32) | 6 / 20 / 6 | 1.00 | 5 / 26 / 1 | 6 / 26 / 0 | 1 / 29 / 2 | 1 / 24 / 7 |
| 5. Keylock pass: stems and refinement (v3-local-stems-kl vs v3-kl) | G4 pairs (10) | 1 / 7 / 2 | 1.00 | 2 / 8 / 0 | 1 / 9 / 0 | 1 / 8 / 1 | 0 / 8 / 2 |
| 5. Keylock pass: stems and refinement (v3-local-stems-kl vs v3-kl) | beatmatch family (10) | 4 / 5 / 1 | 0.38 | 2 / 7 / 1 | 0 / 10 / 0 | 0 / 10 / 0 | 0 / 8 / 2 |
| 5. Keylock pass: stems and refinement (v3-local-stems-kl vs v3-kl) | refined (6) | 1 / 2 / 3 | 0.62 | 1 / 5 / 0 | 5 / 1 / 0 | 0 / 5 / 1 | 1 / 2 / 3 |
| 5. Keylock pass: stems and refinement (v3-local-stems-kl vs v3-kl) | control (6) | 0 / 6 / 0 | 1.00 | 0 / 6 / 0 | 0 / 6 / 0 | 0 / 6 / 0 | 0 / 6 / 0 |

### v3-local-stems against v3, every metric

| Metric | v3-local-stems mean | v3 mean | better / same / worse | p |
| --- | ---: | ---: | ---: | ---: |
| Beat clash (ms) | 2,306 | 2,810 | 6 / 21 / 5 | 1.00 |
| Phase error, median (ms) | 92.81 | 90.62 | 4 / 23 / 5 | 1.00 |
| Beats within 25 ms | 0.34 | 0.34 | 4 / 25 / 3 | 1.00 |
| Mix beat interval CV | 0.07 | 0.07 | 3 / 26 / 3 | 1.00 |
| Voice on voice, YAMNet (ms) | 282 | 932 | 6 / 25 / 1 | 0.12 |
| Bass on bass (ms) | 967 | 1,057 | 1 / 31 / 0 | 1.00 |
| Vocal stems overlap (ms) | 106 | 1,873 | 11 / 21 / 0 | 0.00 |
| Bass stems overlap (ms) | 793 | 893 | 2 / 29 / 1 | 1.00 |
| Loudness step, abs (LU) | 2.28 | 2.71 | 5 / 22 / 5 | 1.00 |
| Loudness bump (LU) | 1.05 | 1.07 | 4 / 26 / 2 | 0.69 |
| Loudness dip (LU) | 7.22 | 6.40 | 4 / 17 / 11 | 0.12 |
| Steepest change (LU/s) | 2.23 | 2.05 | 2 / 25 / 5 | 0.45 |

### v3-local against v3, every metric

| Metric | v3-local mean | v3 mean | better / same / worse | p |
| --- | ---: | ---: | ---: | ---: |
| Beat clash (ms) | 2,333 | 2,810 | 5 / 23 / 4 | 1.00 |
| Phase error, median (ms) | 93.75 | 90.62 | 3 / 24 / 5 | 0.73 |
| Beats within 25 ms | 0.33 | 0.34 | 3 / 26 / 3 | 1.00 |
| Mix beat interval CV | 0.07 | 0.07 | 2 / 29 / 1 | 1.00 |
| Voice on voice, YAMNet (ms) | 220 | 932 | 6 / 26 / 0 | 0.03 |
| Bass on bass (ms) | 1,082 | 1,057 | 1 / 30 / 1 | 1.00 |
| Vocal stems overlap (ms) | 322 | 1,873 | 9 / 23 / 0 | 0.00 |
| Bass stems overlap (ms) | 1,101 | 893 | 0 / 30 / 2 | 0.50 |
| Loudness step, abs (LU) | 2.30 | 2.71 | 4 / 24 / 4 | 1.00 |
| Loudness bump (LU) | 0.98 | 1.07 | 4 / 27 / 1 | 0.38 |
| Loudness dip (LU) | 6.79 | 6.40 | 7 / 20 / 5 | 0.77 |
| Steepest change (LU/s) | 2.13 | 2.05 | 3 / 26 / 3 | 1.00 |

### v3-stems against v3, every metric

| Metric | v3-stems mean | v3 mean | better / same / worse | p |
| --- | ---: | ---: | ---: | ---: |
| Beat clash (ms) | 2,822 | 2,810 | 4 / 26 / 2 | 0.69 |
| Phase error, median (ms) | 90.31 | 90.62 | 4 / 24 / 4 | 1.00 |
| Beats within 25 ms | 0.34 | 0.34 | 4 / 26 / 2 | 0.69 |
| Mix beat interval CV | 0.07 | 0.07 | 0 / 32 / 0 | 1.00 |
| Voice on voice, YAMNet (ms) | 972 | 932 | 0 / 30 / 2 | 0.50 |
| Bass on bass (ms) | 1,056 | 1,057 | 0 / 32 / 0 | 1.00 |
| Vocal stems overlap (ms) | 1,738 | 1,873 | 1 / 31 / 0 | 1.00 |
| Bass stems overlap (ms) | 896 | 893 | 0 / 32 / 0 | 1.00 |
| Loudness step, abs (LU) | 2.23 | 2.71 | 3 / 29 / 0 | 0.25 |
| Loudness bump (LU) | 1.12 | 1.07 | 1 / 29 / 2 | 1.00 |
| Loudness dip (LU) | 6.67 | 6.40 | 1 / 29 / 2 | 1.00 |
| Steepest change (LU/s) | 1.98 | 2.05 | 2 / 30 / 0 | 0.50 |

### v3-local-stems against v3-local, every metric

| Metric | v3-local-stems mean | v3-local mean | better / same / worse | p |
| --- | ---: | ---: | ---: | ---: |
| Beat clash (ms) | 2,306 | 2,333 | 5 / 24 / 3 | 0.73 |
| Phase error, median (ms) | 92.81 | 93.75 | 3 / 25 / 4 | 1.00 |
| Beats within 25 ms | 0.34 | 0.33 | 2 / 29 / 1 | 1.00 |
| Mix beat interval CV | 0.07 | 0.07 | 1 / 28 / 3 | 0.62 |
| Voice on voice, YAMNet (ms) | 282 | 220 | 1 / 29 / 2 | 1.00 |
| Bass on bass (ms) | 967 | 1,082 | 2 / 30 / 0 | 0.50 |
| Vocal stems overlap (ms) | 106 | 322 | 3 / 29 / 0 | 0.25 |
| Bass stems overlap (ms) | 793 | 1,101 | 3 / 29 / 0 | 0.25 |
| Loudness step, abs (LU) | 2.28 | 2.30 | 2 / 28 / 2 | 1.00 |
| Loudness bump (LU) | 1.05 | 0.98 | 1 / 29 / 2 | 1.00 |
| Loudness dip (LU) | 7.22 | 6.79 | 1 / 24 / 7 | 0.07 |
| Steepest change (LU/s) | 2.23 | 2.13 | 1 / 28 / 3 | 0.62 |

### Keylock pass, every metric

| Metric | v3-local-stems-kl mean | v3-kl mean | better / same / worse | p |
| --- | ---: | ---: | ---: | ---: |
| Beat clash (ms) | 2,792 | 2945 | 7 / 20 / 5 | 0.77 |
| Phase error, median (ms) | 91.25 | 93.12 | 7 / 20 / 5 | 0.77 |
| Beats within 25 ms | 0.31 | 0.29 | 7 / 21 / 4 | 0.55 |
| Mix beat interval CV | 0.09 | 0.07 | 1 / 23 / 8 | 0.04 |
| Voice on voice, YAMNet (ms) | 878 | 1,006 | 5 / 26 / 1 | 0.22 |
| Bass on bass (ms) | 983 | 1,026 | 1 / 31 / 0 | 1.00 |
| Vocal stems overlap (ms) | 1,203 | 1,794 | 6 / 26 / 0 | 0.03 |
| Bass stems overlap (ms) | 926 | 870 | 1 / 29 / 2 | 1.00 |
| Loudness step, abs (LU) | 2.00 | 2.27 | 2 / 27 / 3 | 1.00 |
| Loudness bump (LU) | 1.06 | 1.10 | 1 / 31 / 0 | 1.00 |
| Loudness dip (LU) | 7.21 | 6.78 | 1 / 24 / 7 | 0.07 |
| Steepest change (LU/s) | 2.13 | 2.08 | 1 / 28 / 3 | 0.62 |

### Transparency of stems playback (v3-stems against v3)

| Pair | Aligned | Seconds compared | Difference peak / RMS (dBFS) | Deck RMS (dBFS) |
| --- | --- | ---: | ---: | ---: |
| g01 | yes | 11.9 | exact | -9.70 |
| g02 | yes | 11.9 | exact | -12.30 |
| g03 | yes | 11.9 | exact | -9.20 |
| g04 | yes | 11.9 | exact | -10.30 |
| g05 | yes | 11.9 | exact | -21.40 |
| g06 | yes | 11.9 | exact | -9.90 |
| g07 | yes | 11.9 | exact | -14.90 |
| g08 | yes | 11.9 | exact | -15.70 |
| g09 | no | 11.9 | 6.00 / -6.50 | -10.50 |
| g10 | yes | 12.0 | exact | -15.70 |
| b01 | yes | 11.9 | exact | -9.60 |
| b02 | yes | 11.9 | exact | -18.30 |
| b03 | yes | 11.9 | exact | -9.50 |
| b04 | yes | 11.9 | exact | -10.30 |
| b05 | yes | 11.9 | exact | -8.30 |
| b06 | yes | 11.9 | exact | -11.70 |
| b07 | yes | 11.9 | exact | -17.20 |
| b08 | yes | 11.9 | exact | -9.40 |
| b09 | yes | 11.9 | -135 / -143 | -10.40 |
| b10 | yes | 11.9 | -132 / -142 | -12.40 |
| r01 | yes | 11.9 | -135 / -143 | -10.80 |
| r02 | yes | 11.9 | -135 / -143 | -12.70 |
| r03 | yes | 11.9 | exact | -10.50 |
| r04 | yes | 11.9 | -130 / -144 | -7.80 |
| r05 | yes | 11.9 | exact | -12.80 |
| r06 | yes | 19.9 | exact | -8.50 |
| c01 | yes | 12.0 | exact | -14.60 |
| c02 | yes | 11.9 | exact | -9.50 |
| c03 | yes | 11.9 | exact | -9.70 |
| c04 | yes | 11.9 | exact | -14.90 |
| c05 | yes | 11.9 | exact | -18.30 |
| c06 | yes | 11.9 | exact | -18.30 |

### Transient sharpness

| Variant | Pairs | Outgoing flux p95/median, mean | Incoming flux p95/median, mean |
| --- | ---: | ---: | ---: |
| v3 | 32 | 2.877 | 3.405 |
| v3-stems | 32 | 2.912 | 3.388 |
| v3-kl | 32 | 2.960 | 3.435 |
| v3-local-stems-kl | 32 | 3.025 | 3.457 |

### Per pair

| Pair | Edge | Server plan | Refined (with stems) | Voice on voice v3 / local / local+stems (ms) | Vocal stems v3 / local+stems (ms) | Dip v3 / local+stems (LU) |
| --- | --- | --- | --- | ---: | ---: | ---: |
| g01 | `02d7186a` → `e74114e7` | beatmatch 10.0 s | kept | 0 / 290 / 770 | 0 / 0 | 11.05 / 11.15 |
| g02 | `21de1c12` → `2205b4d1` | beatmatch 10.0 s | kept | 160 / 0 / 0 | 0 / 0 | 5.70 / 5.70 |
| g03 | `28a006aa` → `6fb180bc` | beatmatch 32.0 s | mute outgoing vocals | 0 / 0 / 0 | 1270 / 0 | 11.00 / 10.95 |
| g04 | `cb064389` → `60852b5f` | adaptive 10.0 s | option 8, mute outgoing vocals | 0 / 0 / 0 | 0 / 0 | 5.10 / 7.30 |
| g05 | `b73a62c3` → `cfc6eaa1` | adaptive 10.0 s | kept | 0 / 0 / 0 | 0 / 0 | 6.00 / 6.00 |
| g06 | `0bf3fae8` → `63c6046b` | adaptive 10.0 s | option 2 | 0 / 0 / 0 | 0 / 0 | 5.70 / 6.00 |
| g07 | `0dc51e28` → `ae384fc9` | adaptive 10.0 s | mute outgoing vocals | 2690 / 0 / 960 | 2550 / 0 | 5.50 / 7.50 |
| g08 | `19cab1c3` → `48443345` | adaptive 10.0 s | kept | 960 / 960 / 960 | 0 / 0 | 1.30 / 1.35 |
| g09 | `07edd51e` → `c7709c78` | beatmatch 14.4 s | option 3 | 0 / 0 / 0 | 4330 / 0 | 3.95 / 9.05 |
| g10 | `6a8952f2` → `da40c60b` | adaptive 10.0 s | kept | 640 / 640 / 640 | 0 / 0 | 4.70 / 4.70 |
| b01 | `02d7186a` → `d831ae05` | beatmatch 22.6 s | option 5 | 480 / 480 / 480 | 0 / 0 | 13.25 / 12.50 |
| b02 | `0fd0e8a9` → `6fb180bc` | beatmatch 15.9 s | kept | 0 / 0 / 0 | 0 / 0 | 10.40 / 10.35 |
| b03 | `075ac4dd` → `d05246ab` | beatmatch 10.0 s | kept | 0 / 0 / 0 | 0 / 0 | 8.80 / 9.05 |
| b04 | `0ae38072` → `fdc3efc6` | beatmatch 10.0 s | kept | 0 / 0 / 0 | 0 / 0 | 6.20 / 5.60 |
| b05 | `2c99a0f9` → `0dc51e28` | beatmatch 10.0 s | option 2 | 1730 / 0 / 0 | 0 / 0 | 9.90 / 12.45 |
| b06 | `3869b0a7` → `d53b362c` | beatmatch 10.0 s | kept | 0 / 0 / 0 | 0 / 0 | 12.85 / 12.80 |
| b07 | `5ed10834` → `2dbb326e` | beatmatch 10.0 s | option 2 | 2560 / 0 / 0 | 2550 / 0 | 3.75 / 4.45 |
| b08 | `67417dec` → `c2ea25d7` | beatmatch 29.5 s | option 2 | 9600 / 0 / 0 | 15190 / 0 | 9.70 / 18.90 |
| b09 | `7f84568b` → `b4533240` | beatmatch 22.1 s | 8 bars | 4320 / 580 / 960 | 510 / 0 | 6.40 / 4.50 |
| b10 | `9f93fb20` → `ef590241` | beatmatch 30.7 s | mute outgoing vocals | 480 / 0 / 0 | 16870 / 0 | 7.40 / 9.00 |
| r01 | `1c30416b` → `63c6046b` | adaptive 10.0 s | option 6, mute outgoing vocals | 2570 / 2210 / 960 | 3340 / 0 | 3.80 / 4.80 |
| r02 | `a7c70165` → `cb985724` | adaptive 10.0 s | option 5 | 780 / 480 / 480 | 3350 / 3330 | 1.90 / 0.60 |
| r03 | `b5ef177b` → `d831ae05` | adaptive 10.0 s | option 3 | 0 / 0 / 0 | 3340 / 0 | 10.20 / 10.40 |
| r04 | `6197b0a3` → `2c7acbee` | adaptive 10.0 s | option 3, mute outgoing vocals | 480 / 480 / 0 | 3260 / 0 | 5.90 / 6.50 |
| r05 | `cff4db36` → `0fd0e8a9` | adaptive 10.0 s | mute outgoing vocals | 1440 / 0 / 1440 | 3330 / 0 | 5.90 / 6.80 |
| r06 | `d3fedaa7` → `0bf3fae8` | adaptive 10.0 s | mute outgoing vocals | 0 / 0 / 450 | 0 / 0 | 6.40 / 6.40 |
| c01 | `73681f01` → `075ac4dd` | adaptive 10.0 s | kept | 0 / 0 / 0 | 50 / 50 | 3.75 / 3.75 |
| c02 | `075ac4dd` → `478ba8e2` | adaptive 10.0 s | kept | 480 / 480 / 480 | 0 / 0 | 6.30 / 6.30 |
| c03 | `0ae38072` → `33f5b832` | adaptive 10.0 s | kept | 460 / 450 / 450 | 0 / 0 | -1.10 / 2.90 |
| c04 | `0dc51e28` → `bc5904ff` | adaptive 10.0 s | kept | 0 / 0 / 0 | 0 / 0 | 5.20 / 5.20 |
| c05 | `0fd0e8a9` → `02d7186a` | adaptive 10.0 s | kept | 0 / 0 / 0 | 0 / 0 | 3.85 / 3.85 |
| c06 | `0fd0e8a9` → `27a870ac` | adaptive 10.0 s | kept | 0 / 0 / 0 | 0 / 0 | 4.10 / 4.10 |

### Summary against the baselines, clean runs only

| Comparison | Pairs | Net on SM5's four: better / same / worse | p | Voice on voice b/s/w | Vocal stems b/s/w | Bass stems b/s/w | Dip b/s/w |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1. Stems playback alone (v3-stems vs v3) | all (28) | 0 / 26 / 2 | 0.50 | 0 / 26 / 2 | 0 / 28 / 0 | 0 / 28 / 0 | 0 / 28 / 0 |
| 1. Stems playback alone (v3-stems vs v3) | G4 pairs (9) | 0 / 8 / 1 | 1.00 | 0 / 8 / 1 | 0 / 9 / 0 | 0 / 9 / 0 | 0 / 9 / 0 |
| 1. Stems playback alone (v3-stems vs v3) | beatmatch family (9) | 0 / 8 / 1 | 1.00 | 0 / 8 / 1 | 0 / 9 / 0 | 0 / 9 / 0 | 0 / 9 / 0 |
| 1. Stems playback alone (v3-stems vs v3) | refined (5) | 0 / 5 / 0 | 1.00 | 0 / 5 / 0 | 0 / 5 / 0 | 0 / 5 / 0 | 0 / 5 / 0 |
| 1. Stems playback alone (v3-stems vs v3) | control (5) | 0 / 5 / 0 | 1.00 | 0 / 5 / 0 | 0 / 5 / 0 | 0 / 5 / 0 | 0 / 5 / 0 |
| 2. Local refinement without stem actions (v3-local vs v3) | all (24) | 6 / 15 / 3 | 0.51 | 6 / 18 / 0 | 7 / 17 / 0 | 0 / 23 / 1 | 4 / 16 / 4 |
| 2. Local refinement without stem actions (v3-local vs v3) | G4 pairs (9) | 2 / 6 / 1 | 1.00 | 1 / 8 / 0 | 2 / 7 / 0 | 0 / 8 / 1 | 2 / 6 / 1 |
| 2. Local refinement without stem actions (v3-local vs v3) | beatmatch family (8) | 3 / 3 / 2 | 1.00 | 4 / 4 / 0 | 3 / 5 / 0 | 0 / 8 / 0 | 1 / 4 / 3 |
| 2. Local refinement without stem actions (v3-local vs v3) | refined (2) | 1 / 1 / 0 | 1.00 | 1 / 1 / 0 | 2 / 0 / 0 | 0 / 2 / 0 | 1 / 1 / 0 |
| 2. Local refinement without stem actions (v3-local vs v3) | control (5) | 0 / 5 / 0 | 1.00 | 0 / 5 / 0 | 0 / 5 / 0 | 0 / 5 / 0 | 0 / 5 / 0 |
| 3. Stems and local refinement (as shipped) (v3-local-stems vs v3) | all (24) | 2 / 16 / 6 | 0.29 | 5 / 18 / 1 | 8 / 16 / 0 | 2 / 22 / 0 | 1 / 16 / 7 |
| 3. Stems and local refinement (as shipped) (v3-local-stems vs v3) | G4 pairs (9) | 0 / 6 / 3 | 0.25 | 1 / 7 / 1 | 2 / 7 / 0 | 2 / 7 / 0 | 0 / 7 / 2 |
| 3. Stems and local refinement (as shipped) (v3-local-stems vs v3) | beatmatch family (8) | 2 / 4 / 2 | 1.00 | 4 / 4 / 0 | 4 / 4 / 0 | 0 / 8 / 0 | 1 / 3 / 4 |
| 3. Stems and local refinement (as shipped) (v3-local-stems vs v3) | refined (2) | 0 / 1 / 1 | 1.00 | 0 / 2 / 0 | 2 / 0 / 0 | 0 / 2 / 0 | 0 / 1 / 1 |
| 3. Stems and local refinement (as shipped) (v3-local-stems vs v3) | control (5) | 0 / 5 / 0 | 1.00 | 0 / 5 / 0 | 0 / 5 / 0 | 0 / 5 / 0 | 0 / 5 / 0 |
| 4. Stem actions (on top of the refinement) (v3-local-stems vs v3-local) | all (25) | 4 / 15 / 6 | 0.75 | 0 / 23 / 2 | 1 / 24 / 0 | 3 / 22 / 0 | 1 / 19 / 5 |
| 4. Stem actions (on top of the refinement) (v3-local-stems vs v3-local) | G4 pairs (9) | 2 / 3 / 4 | 0.69 | 0 / 8 / 1 | 0 / 9 / 0 | 3 / 6 / 0 | 1 / 5 / 3 |
| 4. Stem actions (on top of the refinement) (v3-local-stems vs v3-local) | beatmatch family (9) | 2 / 6 / 1 | 1.00 | 0 / 9 / 0 | 1 / 8 / 0 | 0 / 9 / 0 | 0 / 8 / 1 |
| 4. Stem actions (on top of the refinement) (v3-local-stems vs v3-local) | refined (2) | 0 / 1 / 1 | 1.00 | 0 / 1 / 1 | 0 / 2 / 0 | 0 / 2 / 0 | 0 / 1 / 1 |
| 4. Stem actions (on top of the refinement) (v3-local-stems vs v3-local) | control (5) | 0 / 5 / 0 | 1.00 | 0 / 5 / 0 | 0 / 5 / 0 | 0 / 5 / 0 | 0 / 5 / 0 |
| 5. Keylock pass: stems and refinement (v3-local-stems-kl vs v3-kl) | all (23) | 3 / 18 / 2 | 1.00 | 1 / 21 / 1 | 3 / 20 / 0 | 1 / 22 / 0 | 0 / 21 / 2 |
| 5. Keylock pass: stems and refinement (v3-local-stems-kl vs v3-kl) | G4 pairs (7) | 0 / 6 / 1 | 1.00 | 1 / 6 / 0 | 1 / 6 / 0 | 1 / 6 / 0 | 0 / 6 / 1 |
| 5. Keylock pass: stems and refinement (v3-local-stems-kl vs v3-kl) | beatmatch family (8) | 3 / 5 / 0 | 0.25 | 0 / 7 / 1 | 0 / 8 / 0 | 0 / 8 / 0 | 0 / 8 / 0 |
| 5. Keylock pass: stems and refinement (v3-local-stems-kl vs v3-kl) | refined (2) | 0 / 1 / 1 | 1.00 | 0 / 2 / 0 | 2 / 0 / 0 | 0 / 2 / 0 | 0 / 1 / 1 |
| 5. Keylock pass: stems and refinement (v3-local-stems-kl vs v3-kl) | control (6) | 0 / 6 / 0 | 1.00 | 0 / 6 / 0 | 0 / 6 / 0 | 0 / 6 / 0 | 0 / 6 / 0 |

### v3-local-stems against v3, every metric, clean runs

| Metric | v3-local-stems mean | v3 mean | better / same / worse | p |
| --- | ---: | ---: | ---: | ---: |
| Beat clash (ms) | 2,324 | 2,974 | 4 / 17 / 3 | 1.00 |
| Phase error, median (ms) | 96.67 | 91.67 | 2 / 19 / 3 | 1.00 |
| Beats within 25 ms | 0.34 | 0.33 | 3 / 20 / 1 | 0.62 |
| Mix beat interval CV | 0.08 | 0.08 | 3 / 18 / 3 | 1.00 |
| Voice on voice, YAMNet (ms) | 259 | 1,044 | 5 / 18 / 1 | 0.22 |
| Bass on bass (ms) | 705 | 773 | 1 / 23 / 0 | 1.00 |
| Vocal stems overlap (ms) | 2.08 | 1,902 | 8 / 16 / 0 | 0.01 |
| Bass stems overlap (ms) | 465 | 743 | 2 / 22 / 0 | 0.50 |
| Loudness step, abs (LU) | 2.60 | 2.47 | 1 / 20 / 3 | 0.62 |
| Loudness bump (LU) | 1.14 | 1.26 | 3 / 21 / 0 | 0.25 |
| Loudness dip (LU) | 7.61 | 6.86 | 1 / 16 / 7 | 0.07 |
| Steepest change (LU/s) | 2.43 | 2.10 | 0 / 19 / 5 | 0.06 |

### v3-stems against v3, every metric, clean runs

| Metric | v3-stems mean | v3 mean | better / same / worse | p |
| --- | ---: | ---: | ---: | ---: |
| Beat clash (ms) | 2,927 | 2,852 | 1 / 25 / 2 | 1.00 |
| Phase error, median (ms) | 89.29 | 90.00 | 3 / 23 / 2 | 1.00 |
| Beats within 25 ms | 0.34 | 0.34 | 2 / 25 / 1 | 1.00 |
| Mix beat interval CV | 0.07 | 0.07 | 0 / 28 / 0 | 1.00 |
| Voice on voice, YAMNet (ms) | 1,094 | 1,049 | 0 / 26 / 2 | 0.50 |
| Bass on bass (ms) | 976 | 975 | 0 / 28 / 0 | 1.00 |
| Vocal stems overlap (ms) | 1,986 | 1,986 | 0 / 28 / 0 | 1.00 |
| Bass stems overlap (ms) | 874 | 875 | 0 / 28 / 0 | 1.00 |
| Loudness step, abs (LU) | 2.36 | 2.36 | 0 / 28 / 0 | 1.00 |
| Loudness bump (LU) | 1.16 | 1.17 | 0 / 28 / 0 | 1.00 |
| Loudness dip (LU) | 6.77 | 6.76 | 0 / 28 / 0 | 1.00 |
| Steepest change (LU/s) | 2.01 | 2.00 | 0 / 28 / 0 | 1.00 |

### v3-local-stems against v3-local, every metric, clean runs

| Metric | v3-local-stems mean | v3-local mean | better / same / worse | p |
| --- | ---: | ---: | ---: | ---: |
| Beat clash (ms) | 2,330 | 2372 | 4 / 19 / 2 | 0.69 |
| Phase error, median (ms) | 96.40 | 94.40 | 1 / 21 / 3 | 0.62 |
| Beats within 25 ms | 0.33 | 0.32 | 2 / 23 / 0 | 0.50 |
| Mix beat interval CV | 0.08 | 0.07 | 1 / 21 / 3 | 0.62 |
| Voice on voice, YAMNet (ms) | 248 | 118 | 0 / 23 / 2 | 0.50 |
| Bass on bass (ms) | 677 | 820 | 2 / 23 / 0 | 0.50 |
| Vocal stems overlap (ms) | 2 | 104 | 1 / 24 / 0 | 1.00 |
| Bass stems overlap (ms) | 447 | 846 | 3 / 22 / 0 | 0.25 |
| Loudness step, abs (LU) | 2.50 | 2.49 | 1 / 22 / 2 | 1.00 |
| Loudness bump (LU) | 1.11 | 1.03 | 1 / 23 / 1 | 1.00 |
| Loudness dip (LU) | 7.53 | 7.19 | 1 / 19 / 5 | 0.22 |
| Steepest change (LU/s) | 2.40 | 2.28 | 1 / 21 / 3 | 0.62 |

### Keylock pass, every metric, clean runs

| Metric | v3-local-stems-kl mean | v3-kl mean | better / same / worse | p |
| --- | ---: | ---: | ---: | ---: |
| Beat clash (ms) | 2,417 | 2,586 | 5 / 17 / 1 | 0.22 |
| Phase error, median (ms) | 88.26 | 93.48 | 5 / 16 / 2 | 0.45 |
| Beats within 25 ms | 0.35 | 0.31 | 5 / 17 / 1 | 0.22 |
| Mix beat interval CV | 0.09 | 0.07 | 0 / 18 / 5 | 0.06 |
| Voice on voice, YAMNet (ms) | 667 | 637 | 1 / 21 / 1 | 1.00 |
| Bass on bass (ms) | 791 | 793 | 0 / 23 / 0 | 1.00 |
| Vocal stems overlap (ms) | 897 | 1,293 | 3 / 20 / 0 | 0.25 |
| Bass stems overlap (ms) | 507 | 648 | 1 / 22 / 0 | 1.00 |
| Loudness step, abs (LU) | 2.14 | 2.10 | 0 / 22 / 1 | 1.00 |
| Loudness bump (LU) | 1.28 | 1.26 | 0 / 23 / 0 | 1.00 |
| Loudness dip (LU) | 7.21 | 7.09 | 0 / 21 / 2 | 0.50 |
| Steepest change (LU/s) | 2.23 | 2.13 | 0 / 21 / 2 | 0.50 |

### Runs left out of the clean comparisons

b01/v3-local, b01/v3-local-stems, b04/v3, b04/v3-local-stems-kl, b08/v3-local-stems-kl, c03/v3, c03/v3-local, g04/v3-kl, g08/v3-local-stems-kl, g09/v3-kl, g09/v3-local, g09/v3-local-stems, g09/v3-local-stems-kl, g09/v3-stems, r01/v3-local, r01/v3-local-stems, r01/v3-local-stems-kl, r02/v3-local, r02/v3-local-stems, r02/v3-local-stems-kl, r04/v3-local, r04/v3-local-stems, r04/v3-local-stems-kl, r06/v3, r06/v3-local, r06/v3-local-stems, r06/v3-local-stems-kl, r06/v3-stems

## Appendix B: the tables of round 2

Generated the same way from the runs of round 2 (`v3` and `v3-stems` are round 1's).

### Refinement dry run over the surveyed edges

| Refinement | Edges | Scored | Refined | Changes | Start against the server's | Median score gain | Server mode of refined |
| --- | ---: | ---: | ---: | --- | --- | ---: | --- |
| without stem actions | 254 | 254 | 91 (36 %) | option 89, 8 bars 2 | 30 earlier / 61 same or later (median 0.00 s) | 0.046 | adaptive 82, beatmatch 9 |
| with stem actions | 254 | 254 | 106 (42 %) | option 85, mute outgoing vocals 36, 8 bars 1 | 28 earlier / 78 same or later (median 0.00 s) | 0.055 | adaptive 97, beatmatch 9 |

### The runs

| Variant | Runs | Mixed by the director | decks_local | Stem actions played | Late start > 100 ms | Median abs. start offset (ms) |
| --- | ---: | ---: | ---: | --- | ---: | ---: |
| v3 | 32 | 32 | 0 | none | 3 | 15.3 |
| v3-stems | 32 | 32 | 0 | none | 2 | 15.3 |
| v3-local | 32 | 32 | 13 | none | 5 | 15.3 |
| v3-local-stems | 32 | 32 | 12 | muteOutgoingVocals 6 | 4 | 15.3 |
| v3-kl | 32 | 32 | 0 | none | 4 | 10.3 |
| v3-local-stems-kl | 32 | 32 | 12 | muteOutgoingVocals 7 | 6 | 9.7 |

### Summary against the baselines

| Comparison | Pairs | Net on SM5's four: better / same / worse | p | Voice on voice b/s/w | Vocal stems b/s/w | Bass stems b/s/w | Dip b/s/w |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1. Stems playback alone (v3-stems vs v3) | all (32) | 3 / 27 / 2 | 1.00 | 0 / 30 / 2 | 1 / 31 / 0 | 0 / 32 / 0 | 1 / 29 / 2 |
| 1. Stems playback alone (v3-stems vs v3) | G4 pairs (10) | 1 / 8 / 1 | 1.00 | 0 / 9 / 1 | 1 / 9 / 0 | 0 / 10 / 0 | 0 / 9 / 1 |
| 1. Stems playback alone (v3-stems vs v3) | beatmatch family (10) | 1 / 8 / 1 | 1.00 | 0 / 9 / 1 | 0 / 10 / 0 | 0 / 10 / 0 | 1 / 9 / 0 |
| 1. Stems playback alone (v3-stems vs v3) | refined (6) | 1 / 5 / 0 | 1.00 | 0 / 6 / 0 | 0 / 6 / 0 | 0 / 6 / 0 | 0 / 6 / 0 |
| 1. Stems playback alone (v3-stems vs v3) | control (6) | 0 / 6 / 0 | 1.00 | 0 / 6 / 0 | 0 / 6 / 0 | 0 / 6 / 0 | 0 / 5 / 1 |
| 2. Local refinement without stem actions (v3-local vs v3) | all (32) | 8 / 19 / 5 | 0.58 | 8 / 20 / 4 | 10 / 22 / 0 | 4 / 26 / 2 | 7 / 17 / 8 |
| 2. Local refinement without stem actions (v3-local vs v3) | G4 pairs (10) | 4 / 5 / 1 | 0.38 | 2 / 8 / 0 | 3 / 7 / 0 | 1 / 7 / 2 | 2 / 6 / 2 |
| 2. Local refinement without stem actions (v3-local vs v3) | beatmatch family (10) | 3 / 5 / 2 | 1.00 | 4 / 4 / 2 | 3 / 7 / 0 | 0 / 10 / 0 | 2 / 5 / 3 |
| 2. Local refinement without stem actions (v3-local vs v3) | refined (6) | 1 / 4 / 1 | 1.00 | 2 / 3 / 1 | 4 / 2 / 0 | 2 / 4 / 0 | 3 / 2 / 1 |
| 2. Local refinement without stem actions (v3-local vs v3) | control (6) | 0 / 5 / 1 | 1.00 | 0 / 5 / 1 | 0 / 6 / 0 | 1 / 5 / 0 | 0 / 4 / 2 |
| 3. Stems and local refinement (as shipped) (v3-local-stems vs v3) | all (32) | 6 / 16 / 10 | 0.45 | 6 / 21 / 5 | 12 / 20 / 0 | 2 / 30 / 0 | 4 / 20 / 8 |
| 3. Stems and local refinement (as shipped) (v3-local-stems vs v3) | G4 pairs (10) | 2 / 5 / 3 | 1.00 | 1 / 7 / 2 | 3 / 7 / 0 | 0 / 10 / 0 | 1 / 7 / 2 |
| 3. Stems and local refinement (as shipped) (v3-local-stems vs v3) | beatmatch family (10) | 3 / 4 / 3 | 1.00 | 4 / 4 / 2 | 4 / 6 / 0 | 0 / 10 / 0 | 2 / 5 / 3 |
| 3. Stems and local refinement (as shipped) (v3-local-stems vs v3) | refined (6) | 1 / 2 / 3 | 0.62 | 1 / 5 / 0 | 5 / 1 / 0 | 2 / 4 / 0 | 1 / 3 / 2 |
| 3. Stems and local refinement (as shipped) (v3-local-stems vs v3) | control (6) | 0 / 5 / 1 | 1.00 | 0 / 5 / 1 | 0 / 6 / 0 | 0 / 6 / 0 | 0 / 5 / 1 |
| 4. Stem actions (on top of the refinement) (v3-local-stems vs v3-local) | all (32) | 5 / 19 / 8 | 0.58 | 3 / 24 / 5 | 3 / 29 / 0 | 2 / 28 / 2 | 4 / 23 / 5 |
| 4. Stem actions (on top of the refinement) (v3-local-stems vs v3-local) | G4 pairs (10) | 1 / 6 / 3 | 0.62 | 0 / 7 / 3 | 0 / 10 / 0 | 2 / 7 / 1 | 2 / 6 / 2 |
| 4. Stem actions (on top of the refinement) (v3-local-stems vs v3-local) | beatmatch family (10) | 2 / 6 / 2 | 1.00 | 1 / 9 / 0 | 1 / 9 / 0 | 0 / 10 / 0 | 1 / 8 / 1 |
| 4. Stem actions (on top of the refinement) (v3-local-stems vs v3-local) | refined (6) | 1 / 3 / 2 | 1.00 | 1 / 4 / 1 | 2 / 4 / 0 | 0 / 6 / 0 | 0 / 4 / 2 |
| 4. Stem actions (on top of the refinement) (v3-local-stems vs v3-local) | control (6) | 1 / 4 / 1 | 1.00 | 1 / 4 / 1 | 0 / 6 / 0 | 0 / 5 / 1 | 1 / 5 / 0 |
| 5. Keylock pass: stems and refinement (v3-local-stems-kl vs v3-kl) | all (32) | 10 / 17 / 5 | 0.30 | 9 / 22 / 1 | 10 / 21 / 1 | 3 / 28 / 1 | 2 / 20 / 10 |
| 5. Keylock pass: stems and refinement (v3-local-stems-kl vs v3-kl) | G4 pairs (10) | 2 / 7 / 1 | 1.00 | 2 / 8 / 0 | 2 / 8 / 0 | 1 / 8 / 1 | 0 / 7 / 3 |
| 5. Keylock pass: stems and refinement (v3-local-stems-kl vs v3-kl) | beatmatch family (10) | 5 / 3 / 2 | 0.45 | 5 / 5 / 0 | 3 / 7 / 0 | 0 / 10 / 0 | 1 / 6 / 3 |
| 5. Keylock pass: stems and refinement (v3-local-stems-kl vs v3-kl) | refined (6) | 2 / 2 / 2 | 1.00 | 2 / 4 / 0 | 5 / 1 / 0 | 2 / 4 / 0 | 1 / 2 / 3 |
| 5. Keylock pass: stems and refinement (v3-local-stems-kl vs v3-kl) | control (6) | 1 / 5 / 0 | 1.00 | 0 / 5 / 1 | 0 / 5 / 1 | 0 / 6 / 0 | 0 / 5 / 1 |

### v3-local-stems against v3, every metric

| Metric | v3-local-stems mean | v3 mean | better / same / worse | p |
| --- | ---: | ---: | ---: | ---: |
| Beat clash (ms) | 2,391 | 2,810 | 7 / 18 / 7 | 1.00 |
| Phase error, median (ms) | 94.69 | 90.62 | 4 / 22 / 6 | 0.75 |
| Beats within 25 ms | 0.34 | 0.34 | 5 / 25 / 2 | 0.45 |
| Mix beat interval CV | 0.07 | 0.07 | 3 / 29 / 0 | 0.25 |
| Voice on voice, YAMNet (ms) | 542 | 932 | 6 / 21 / 5 | 1.00 |
| Bass on bass (ms) | 737 | 1,057 | 6 / 25 / 1 | 0.12 |
| Vocal stems overlap (ms) | 1.56 | 1,873 | 12 / 20 / 0 | 0.00 |
| Bass stems overlap (ms) | 743 | 893 | 2 / 30 / 0 | 0.50 |
| Loudness step, abs (LU) | 2.83 | 2.71 | 4 / 24 / 4 | 1.00 |
| Loudness bump (LU) | 1.08 | 1.07 | 3 / 27 / 2 | 1.00 |
| Loudness dip (LU) | 6.89 | 6.40 | 4 / 20 / 8 | 0.39 |
| Steepest change (LU/s) | 2.34 | 2.05 | 1 / 25 / 6 | 0.12 |

### v3-local against v3, every metric

| Metric | v3-local mean | v3 mean | better / same / worse | p |
| --- | ---: | ---: | ---: | ---: |
| Beat clash (ms) | 2,324 | 2,810 | 4 / 26 / 2 | 0.69 |
| Phase error, median (ms) | 90.31 | 90.62 | 4 / 24 / 4 | 1.00 |
| Beats within 25 ms | 0.36 | 0.34 | 6 / 26 / 0 | 0.03 |
| Mix beat interval CV | 0.06 | 0.07 | 5 / 24 / 3 | 0.73 |
| Voice on voice, YAMNet (ms) | 326 | 932 | 8 / 20 / 4 | 0.39 |
| Bass on bass (ms) | 941 | 1,057 | 3 / 28 / 1 | 0.62 |
| Vocal stems overlap (ms) | 237 | 1,873 | 10 / 22 / 0 | 0.00 |
| Bass stems overlap (ms) | 760 | 893 | 4 / 26 / 2 | 0.69 |
| Loudness step, abs (LU) | 2.57 | 2.71 | 6 / 20 / 6 | 1.00 |
| Loudness bump (LU) | 0.87 | 1.07 | 7 / 23 / 2 | 0.18 |
| Loudness dip (LU) | 6.92 | 6.40 | 7 / 17 / 8 | 1.00 |
| Steepest change (LU/s) | 2.28 | 2.05 | 3 / 22 / 7 | 0.34 |

### v3-stems against v3, every metric

| Metric | v3-stems mean | v3 mean | better / same / worse | p |
| --- | ---: | ---: | ---: | ---: |
| Beat clash (ms) | 2,822 | 2,810 | 4 / 26 / 2 | 0.69 |
| Phase error, median (ms) | 90.31 | 90.62 | 4 / 24 / 4 | 1.00 |
| Beats within 25 ms | 0.34 | 0.34 | 4 / 26 / 2 | 0.69 |
| Mix beat interval CV | 0.07 | 0.07 | 0 / 32 / 0 | 1.00 |
| Voice on voice, YAMNet (ms) | 972 | 932 | 0 / 30 / 2 | 0.50 |
| Bass on bass (ms) | 1,056 | 1,057 | 0 / 32 / 0 | 1.00 |
| Vocal stems overlap (ms) | 1,738 | 1,873 | 1 / 31 / 0 | 1.00 |
| Bass stems overlap (ms) | 896 | 893 | 0 / 32 / 0 | 1.00 |
| Loudness step, abs (LU) | 2.23 | 2.71 | 3 / 29 / 0 | 0.25 |
| Loudness bump (LU) | 1.12 | 1.07 | 1 / 29 / 2 | 1.00 |
| Loudness dip (LU) | 6.67 | 6.40 | 1 / 29 / 2 | 1.00 |
| Steepest change (LU/s) | 1.98 | 2.05 | 2 / 30 / 0 | 0.50 |

### v3-local-stems against v3-local, every metric

| Metric | v3-local-stems mean | v3-local mean | better / same / worse | p |
| --- | ---: | ---: | ---: | ---: |
| Beat clash (ms) | 2,391 | 2,324 | 5 / 21 / 6 | 1.00 |
| Phase error, median (ms) | 94.69 | 90.31 | 3 / 24 / 5 | 0.73 |
| Beats within 25 ms | 0.34 | 0.36 | 1 / 26 / 5 | 0.22 |
| Mix beat interval CV | 0.07 | 0.06 | 4 / 25 / 3 | 1.00 |
| Voice on voice, YAMNet (ms) | 542 | 326 | 3 / 24 / 5 | 0.73 |
| Bass on bass (ms) | 737 | 941 | 3 / 28 / 1 | 0.62 |
| Vocal stems overlap (ms) | 1.56 | 237 | 3 / 29 / 0 | 0.25 |
| Bass stems overlap (ms) | 743 | 760 | 2 / 28 / 2 | 1.00 |
| Loudness step, abs (LU) | 2.83 | 2.57 | 2 / 28 / 2 | 1.00 |
| Loudness bump (LU) | 1.08 | 0.87 | 0 / 28 / 4 | 0.12 |
| Loudness dip (LU) | 6.89 | 6.92 | 4 / 23 / 5 | 1.00 |
| Steepest change (LU/s) | 2.34 | 2.28 | 2 / 28 / 2 | 1.00 |

### Keylock pass, every metric

| Metric | v3-local-stems-kl mean | v3-kl mean | better / same / worse | p |
| --- | ---: | ---: | ---: | ---: |
| Beat clash (ms) | 2,313 | 2,999 | 10 / 19 / 3 | 0.09 |
| Phase error, median (ms) | 84.38 | 93.75 | 8 / 19 / 5 | 0.58 |
| Beats within 25 ms | 0.32 | 0.29 | 6 / 21 / 5 | 1.00 |
| Mix beat interval CV | 0.08 | 0.07 | 3 / 23 / 6 | 0.51 |
| Voice on voice, YAMNet (ms) | 518 | 1,018 | 9 / 22 / 1 | 0.02 |
| Bass on bass (ms) | 768 | 1,026 | 5 / 27 / 0 | 0.06 |
| Vocal stems overlap (ms) | 101 | 1,693 | 10 / 21 / 1 | 0.01 |
| Bass stems overlap (ms) | 670 | 870 | 3 / 28 / 1 | 0.62 |
| Loudness step, abs (LU) | 2.47 | 2.42 | 3 / 26 / 3 | 1.00 |
| Loudness bump (LU) | 0.97 | 1.11 | 4 / 28 / 0 | 0.12 |
| Loudness dip (LU) | 7.24 | 6.67 | 2 / 20 / 10 | 0.04 |
| Steepest change (LU/s) | 2.36 | 2.08 | 1 / 26 / 5 | 0.22 |

### Transparency of stems playback (v3-stems against v3)

| Pair | Aligned | Seconds compared | Difference peak / RMS (dBFS) | Deck RMS (dBFS) |
| --- | --- | ---: | ---: | ---: |
| g01 | yes | 11.9 | exact | -9.70 |
| g02 | yes | 11.9 | exact | -12.30 |
| g03 | yes | 11.9 | exact | -9.20 |
| g04 | yes | 11.9 | exact | -10.30 |
| g05 | yes | 11.9 | exact | -21.40 |
| g06 | yes | 11.9 | exact | -9.90 |
| g07 | yes | 11.9 | exact | -14.90 |
| g08 | yes | 11.9 | exact | -15.70 |
| g09 | no | 11.9 | 6.00 / -6.50 | -10.50 |
| g10 | yes | 12.0 | exact | -15.70 |
| b01 | yes | 11.9 | exact | -9.60 |
| b02 | yes | 11.9 | exact | -18.30 |
| b03 | yes | 11.9 | exact | -9.50 |
| b04 | yes | 11.9 | exact | -10.30 |
| b05 | yes | 11.9 | exact | -8.30 |
| b06 | yes | 11.9 | exact | -11.70 |
| b07 | yes | 11.9 | exact | -17.20 |
| b08 | yes | 11.9 | exact | -9.40 |
| b09 | yes | 11.9 | -135 / -143 | -10.40 |
| b10 | yes | 11.9 | -132 / -142 | -12.40 |
| r01 | yes | 11.9 | -135 / -143 | -10.80 |
| r02 | yes | 11.9 | -135 / -143 | -12.70 |
| r03 | yes | 11.9 | exact | -10.50 |
| r04 | yes | 11.9 | -130 / -144 | -7.80 |
| r05 | yes | 11.9 | exact | -12.80 |
| r06 | yes | 19.9 | exact | -8.50 |
| c01 | yes | 12.0 | exact | -14.60 |
| c02 | yes | 11.9 | exact | -9.50 |
| c03 | yes | 11.9 | exact | -9.70 |
| c04 | yes | 11.9 | exact | -14.90 |
| c05 | yes | 11.9 | exact | -18.30 |
| c06 | yes | 11.9 | exact | -18.30 |

### Transient sharpness

| Variant | Pairs | Outgoing flux p95/median, mean | Incoming flux p95/median, mean |
| --- | ---: | ---: | ---: |
| v3 | 32 | 2.877 | 3.405 |
| v3-stems | 32 | 2.912 | 3.388 |
| v3-kl | 32 | 2.960 | 3.432 |
| v3-local-stems-kl | 32 | 3.304 | 3.477 |

### Per pair

| Pair | Edge | Server plan | Refined (with stems) | Voice on voice v3 / local / local+stems (ms) | Vocal stems v3 / local+stems (ms) | Dip v3 / local+stems (LU) |
| --- | --- | --- | --- | ---: | ---: | ---: |
| g01 | `02d7186a` → `e74114e7` | beatmatch 10.0 s | kept | 0 / 0 / 780 | 0 / 0 | 11.05 / 11.05 |
| g02 | `21de1c12` → `2205b4d1` | beatmatch 10.0 s | kept | 160 / 160 / 0 | 0 / 0 | 5.70 / 5.70 |
| g03 | `28a006aa` → `6fb180bc` | beatmatch 32.0 s | mute outgoing vocals | 0 / 0 / 0 | 1270 / 0 | 11.00 / 10.95 |
| g04 | `cb064389` → `60852b5f` | adaptive 10.0 s | option 8, mute outgoing vocals | 0 / 0 / 0 | 0 / 0 | 5.10 / 4.05 |
| g05 | `b73a62c3` → `cfc6eaa1` | adaptive 10.0 s | kept | 0 / 0 / 0 | 0 / 0 | 6.00 / 6.00 |
| g06 | `0bf3fae8` → `63c6046b` | adaptive 10.0 s | option 2 | 0 / 0 / 0 | 0 / 0 | 5.70 / 5.70 |
| g07 | `0dc51e28` → `ae384fc9` | adaptive 10.0 s | mute outgoing vocals | 2690 / 0 / 1440 | 2550 / 0 | 5.50 / 7.50 |
| g08 | `19cab1c3` → `48443345` | adaptive 10.0 s | kept | 960 / 0 / 2080 | 0 / 0 | 1.30 / 1.35 |
| g09 | `07edd51e` → `c7709c78` | beatmatch 14.4 s | option 3 | 0 / 0 / 0 | 4330 / 0 | 3.95 / 9.05 |
| g10 | `6a8952f2` → `da40c60b` | adaptive 10.0 s | kept | 640 / 640 / 640 | 0 / 0 | 4.70 / 4.70 |
| b01 | `02d7186a` → `d831ae05` | beatmatch 22.6 s | option 5 | 480 / 1440 / 1920 | 0 / 0 | 13.25 / 11.80 |
| b02 | `0fd0e8a9` → `6fb180bc` | beatmatch 15.9 s | kept | 0 / 0 / 0 | 0 / 0 | 10.40 / 10.35 |
| b03 | `075ac4dd` → `d05246ab` | beatmatch 10.0 s | kept | 0 / 0 / 0 | 0 / 0 | 8.80 / 9.05 |
| b04 | `0ae38072` → `fdc3efc6` | beatmatch 10.0 s | kept | 0 / 1250 / 1250 | 0 / 0 | 6.20 / 6.00 |
| b05 | `2c99a0f9` → `0dc51e28` | beatmatch 10.0 s | option 2 | 1730 / 770 / 0 | 0 / 0 | 9.90 / 9.90 |
| b06 | `3869b0a7` → `d53b362c` | beatmatch 10.0 s | kept | 0 / 0 / 0 | 0 / 0 | 12.85 / 12.80 |
| b07 | `5ed10834` → `2dbb326e` | beatmatch 10.0 s | option 2 | 2560 / 0 / 0 | 2550 / 0 | 3.75 / 4.45 |
| b08 | `67417dec` → `c2ea25d7` | beatmatch 29.5 s | option 2 | 9600 / 0 / 0 | 15190 / 0 | 9.70 / 18.95 |
| b09 | `7f84568b` → `b4533240` | beatmatch 22.1 s | 8 bars | 4320 / 1440 / 1440 | 510 / 0 | 6.40 / 4.50 |
| b10 | `9f93fb20` → `ef590241` | beatmatch 30.7 s | mute outgoing vocals | 480 / 0 / 0 | 16870 / 0 | 7.40 / 9.00 |
| r01 | `1c30416b` → `63c6046b` | adaptive 10.0 s | option 6, mute outgoing vocals | 2570 / 3170 / 2560 | 3340 / 0 | 3.80 / 6.05 |
| r02 | `a7c70165` → `cb985724` | adaptive 10.0 s | option 5 | 780 / 0 / 0 | 3350 / 0 | 1.90 / -3.80 |
| r03 | `b5ef177b` → `d831ae05` | adaptive 10.0 s | option 3 | 0 / 0 / 0 | 3340 / 0 | 10.20 / 10.30 |
| r04 | `6197b0a3` → `2c7acbee` | adaptive 10.0 s | option 3, mute outgoing vocals | 480 / 0 / 0 | 3260 / 0 | 5.90 / 5.80 |
| r05 | `cff4db36` → `0fd0e8a9` | adaptive 10.0 s | mute outgoing vocals | 1440 / 0 / 1440 | 3330 / 0 | 5.90 / 6.80 |
| r06 | `d3fedaa7` → `0bf3fae8` | adaptive 10.0 s | mute outgoing vocals | 0 / 0 / 0 | 0 / 0 | 6.40 / 6.40 |
| c01 | `73681f01` → `075ac4dd` | adaptive 10.0 s | kept | 0 / 0 / 0 | 50 / 50 | 3.75 / 3.70 |
| c02 | `075ac4dd` → `478ba8e2` | adaptive 10.0 s | kept | 480 / 480 / 480 | 0 / 0 | 6.30 / 6.30 |
| c03 | `0ae38072` → `33f5b832` | adaptive 10.0 s | kept | 460 / 450 / 3330 | 0 / 0 | -1.10 / 2.90 |
| c04 | `0dc51e28` → `bc5904ff` | adaptive 10.0 s | kept | 0 / 0 / 0 | 0 / 0 | 5.20 / 5.20 |
| c05 | `0fd0e8a9` → `02d7186a` | adaptive 10.0 s | kept | 0 / 640 / 0 | 0 / 0 | 3.85 / 3.85 |
| c06 | `0fd0e8a9` → `27a870ac` | adaptive 10.0 s | kept | 0 / 0 / 0 | 0 / 0 | 4.10 / 4.10 |

### Summary against the baselines, clean runs only

| Comparison | Pairs | Net on SM5's four: better / same / worse | p | Voice on voice b/s/w | Vocal stems b/s/w | Bass stems b/s/w | Dip b/s/w |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1. Stems playback alone (v3-stems vs v3) | all (28) | 0 / 26 / 2 | 0.50 | 0 / 26 / 2 | 0 / 28 / 0 | 0 / 28 / 0 | 0 / 28 / 0 |
| 1. Stems playback alone (v3-stems vs v3) | G4 pairs (9) | 0 / 8 / 1 | 1.00 | 0 / 8 / 1 | 0 / 9 / 0 | 0 / 9 / 0 | 0 / 9 / 0 |
| 1. Stems playback alone (v3-stems vs v3) | beatmatch family (9) | 0 / 8 / 1 | 1.00 | 0 / 8 / 1 | 0 / 9 / 0 | 0 / 9 / 0 | 0 / 9 / 0 |
| 1. Stems playback alone (v3-stems vs v3) | refined (5) | 0 / 5 / 0 | 1.00 | 0 / 5 / 0 | 0 / 5 / 0 | 0 / 5 / 0 | 0 / 5 / 0 |
| 1. Stems playback alone (v3-stems vs v3) | control (5) | 0 / 5 / 0 | 1.00 | 0 / 5 / 0 | 0 / 5 / 0 | 0 / 5 / 0 | 0 / 5 / 0 |
| 2. Local refinement without stem actions (v3-local vs v3) | all (26) | 6 / 16 / 4 | 0.75 | 7 / 17 / 2 | 9 / 17 / 0 | 3 / 22 / 1 | 7 / 15 / 4 |
| 2. Local refinement without stem actions (v3-local vs v3) | G4 pairs (8) | 2 / 5 / 1 | 1.00 | 1 / 7 / 0 | 2 / 6 / 0 | 1 / 6 / 1 | 2 / 6 / 0 |
| 2. Local refinement without stem actions (v3-local vs v3) | beatmatch family (9) | 3 / 4 / 2 | 1.00 | 4 / 4 / 1 | 3 / 6 / 0 | 0 / 9 / 0 | 2 / 4 / 3 |
| 2. Local refinement without stem actions (v3-local vs v3) | refined (5) | 1 / 3 / 1 | 1.00 | 2 / 2 / 1 | 4 / 1 / 0 | 2 / 3 / 0 | 3 / 1 / 1 |
| 2. Local refinement without stem actions (v3-local vs v3) | control (4) | 0 / 4 / 0 | 1.00 | 0 / 4 / 0 | 0 / 4 / 0 | 0 / 4 / 0 | 0 / 4 / 0 |
| 3. Stems and local refinement (as shipped) (v3-local-stems vs v3) | all (27) | 3 / 16 / 8 | 0.23 | 6 / 18 / 3 | 11 / 16 / 0 | 2 / 25 / 0 | 3 / 18 / 6 |
| 3. Stems and local refinement (as shipped) (v3-local-stems vs v3) | G4 pairs (8) | 0 / 5 / 3 | 0.25 | 1 / 5 / 2 | 2 / 6 / 0 | 0 / 8 / 0 | 0 / 7 / 1 |
| 3. Stems and local refinement (as shipped) (v3-local-stems vs v3) | beatmatch family (9) | 3 / 4 / 2 | 1.00 | 4 / 4 / 1 | 4 / 5 / 0 | 0 / 9 / 0 | 2 / 4 / 3 |
| 3. Stems and local refinement (as shipped) (v3-local-stems vs v3) | refined (5) | 0 / 2 / 3 | 0.25 | 1 / 4 / 0 | 5 / 0 / 0 | 2 / 3 / 0 | 1 / 2 / 2 |
| 3. Stems and local refinement (as shipped) (v3-local-stems vs v3) | control (5) | 0 / 5 / 0 | 1.00 | 0 / 5 / 0 | 0 / 5 / 0 | 0 / 5 / 0 | 0 / 5 / 0 |
| 4. Stem actions (on top of the refinement) (v3-local-stems vs v3-local) | all (26) | 2 / 18 / 6 | 0.29 | 2 / 20 / 4 | 3 / 23 / 0 | 1 / 24 / 1 | 1 / 20 / 5 |
| 4. Stem actions (on top of the refinement) (v3-local-stems vs v3-local) | G4 pairs (7) | 0 / 5 / 2 | 0.50 | 0 / 5 / 2 | 0 / 7 / 0 | 1 / 5 / 1 | 0 / 5 / 2 |
| 4. Stem actions (on top of the refinement) (v3-local-stems vs v3-local) | beatmatch family (9) | 2 / 6 / 1 | 1.00 | 1 / 8 / 0 | 1 / 8 / 0 | 0 / 9 / 0 | 1 / 7 / 1 |
| 4. Stem actions (on top of the refinement) (v3-local-stems vs v3-local) | refined (5) | 0 / 3 / 2 | 0.50 | 1 / 3 / 1 | 2 / 3 / 0 | 0 / 5 / 0 | 0 / 3 / 2 |
| 4. Stem actions (on top of the refinement) (v3-local-stems vs v3-local) | control (5) | 0 / 4 / 1 | 1.00 | 0 / 4 / 1 | 0 / 5 / 0 | 0 / 5 / 0 | 0 / 5 / 0 |
| 5. Keylock pass: stems and refinement (v3-local-stems-kl vs v3-kl) | all (25) | 9 / 12 / 4 | 0.27 | 7 / 18 / 0 | 10 / 15 / 0 | 2 / 23 / 0 | 2 / 16 / 7 |
| 5. Keylock pass: stems and refinement (v3-local-stems-kl vs v3-kl) | G4 pairs (7) | 1 / 6 / 0 | 1.00 | 1 / 6 / 0 | 2 / 5 / 0 | 0 / 7 / 0 | 0 / 6 / 1 |
| 5. Keylock pass: stems and refinement (v3-local-stems-kl vs v3-kl) | beatmatch family (9) | 5 / 2 / 2 | 0.45 | 4 / 5 / 0 | 3 / 6 / 0 | 0 / 9 / 0 | 1 / 5 / 3 |
| 5. Keylock pass: stems and refinement (v3-local-stems-kl vs v3-kl) | refined (5) | 2 / 1 / 2 | 1.00 | 2 / 3 / 0 | 5 / 0 / 0 | 2 / 3 / 0 | 1 / 1 / 3 |
| 5. Keylock pass: stems and refinement (v3-local-stems-kl vs v3-kl) | control (4) | 1 / 3 / 0 | 1.00 | 0 / 4 / 0 | 0 / 4 / 0 | 0 / 4 / 0 | 0 / 4 / 0 |

### v3-local-stems against v3, every metric, clean runs

| Metric | v3-local-stems mean | v3 mean | better / same / worse | p |
| --- | ---: | ---: | ---: | ---: |
| Beat clash (ms) | 2,401 | 2,836 | 4 / 17 / 6 | 0.75 |
| Phase error, median (ms) | 93.33 | 90.37 | 3 / 20 / 4 | 1.00 |
| Beats within 25 ms | 0.34 | 0.34 | 3 / 22 / 2 | 1.00 |
| Mix beat interval CV | 0.07 | 0.08 | 3 / 24 / 0 | 0.25 |
| Voice on voice, YAMNet (ms) | 473 | 1,088 | 6 / 18 / 3 | 0.51 |
| Bass on bass (ms) | 600 | 899 | 4 / 22 / 1 | 0.38 |
| Vocal stems overlap (ms) | 1.85 | 2,060 | 11 / 16 / 0 | 0.00 |
| Bass stems overlap (ms) | 601 | 784 | 2 / 25 / 0 | 0.50 |
| Loudness step, abs (LU) | 2.97 | 2.42 | 2 / 21 / 4 | 0.69 |
| Loudness bump (LU) | 1.06 | 1.18 | 3 / 24 / 0 | 0.25 |
| Loudness dip (LU) | 7.11 | 6.83 | 3 / 18 / 6 | 0.51 |
| Steepest change (LU/s) | 2.40 | 2.03 | 0 / 21 / 6 | 0.03 |

### v3-stems against v3, every metric, clean runs

| Metric | v3-stems mean | v3 mean | better / same / worse | p |
| --- | ---: | ---: | ---: | ---: |
| Beat clash (ms) | 2,927 | 2,852 | 1 / 25 / 2 | 1.00 |
| Phase error, median (ms) | 89.29 | 90.00 | 3 / 23 / 2 | 1.00 |
| Beats within 25 ms | 0.34 | 0.34 | 2 / 25 / 1 | 1.00 |
| Mix beat interval CV | 0.07 | 0.07 | 0 / 28 / 0 | 1.00 |
| Voice on voice, YAMNet (ms) | 1,094 | 1,049 | 0 / 26 / 2 | 0.50 |
| Bass on bass (ms) | 976 | 975 | 0 / 28 / 0 | 1.00 |
| Vocal stems overlap (ms) | 1,986 | 1,986 | 0 / 28 / 0 | 1.00 |
| Bass stems overlap (ms) | 874 | 875 | 0 / 28 / 0 | 1.00 |
| Loudness step, abs (LU) | 2.36 | 2.36 | 0 / 28 / 0 | 1.00 |
| Loudness bump (LU) | 1.16 | 1.17 | 0 / 28 / 0 | 1.00 |
| Loudness dip (LU) | 6.77 | 6.76 | 0 / 28 / 0 | 1.00 |
| Steepest change (LU/s) | 2.01 | 2.00 | 0 / 28 / 0 | 1.00 |

### v3-local-stems against v3-local, every metric, clean runs

| Metric | v3-local-stems mean | v3-local mean | better / same / worse | p |
| --- | ---: | ---: | ---: | ---: |
| Beat clash (ms) | 2,371 | 2,288 | 3 / 19 / 4 | 1.00 |
| Phase error, median (ms) | 91.15 | 89.62 | 2 / 20 / 4 | 0.69 |
| Beats within 25 ms | 0.36 | 0.37 | 1 / 22 / 3 | 0.62 |
| Mix beat interval CV | 0.07 | 0.07 | 3 / 21 / 2 | 1.00 |
| Voice on voice, YAMNet (ms) | 540 | 329 | 2 / 20 / 4 | 0.69 |
| Bass on bass (ms) | 614 | 831 | 2 / 24 / 0 | 0.50 |
| Vocal stems overlap (ms) | 1.92 | 292 | 3 / 23 / 0 | 0.25 |
| Bass stems overlap (ms) | 537 | 537 | 1 / 24 / 1 | 1.00 |
| Loudness step, abs (LU) | 2.65 | 2.76 | 2 / 24 / 0 | 0.50 |
| Loudness bump (LU) | 0.98 | 0.84 | 0 / 24 / 2 | 0.50 |
| Loudness dip (LU) | 7.30 | 7.09 | 1 / 20 / 5 | 0.22 |
| Steepest change (LU/s) | 2.38 | 2.37 | 2 / 23 / 1 | 1.00 |

### Keylock pass, every metric, clean runs

| Metric | v3-local-stems-kl mean | v3-kl mean | better / same / worse | p |
| --- | ---: | ---: | ---: | ---: |
| Beat clash (ms) | 2,338 | 3,159 | 7 / 17 / 1 | 0.07 |
| Phase error, median (ms) | 82.00 | 86.40 | 6 / 15 / 4 | 0.75 |
| Beats within 25 ms | 0.34 | 0.29 | 5 / 18 / 2 | 0.45 |
| Mix beat interval CV | 0.09 | 0.07 | 2 / 19 / 4 | 0.69 |
| Voice on voice, YAMNet (ms) | 460 | 1,153 | 7 / 18 / 0 | 0.02 |
| Bass on bass (ms) | 687 | 938 | 4 / 21 / 0 | 0.12 |
| Vocal stems overlap (ms) | 19.60 | 2,166 | 10 / 15 / 0 | 0.00 |
| Bass stems overlap (ms) | 632 | 820 | 2 / 23 / 0 | 0.50 |
| Loudness step, abs (LU) | 2.59 | 2.13 | 2 / 21 / 2 | 1.00 |
| Loudness bump (LU) | 1.06 | 1.17 | 2 / 23 / 0 | 0.50 |
| Loudness dip (LU) | 7.53 | 7.11 | 2 / 16 / 7 | 0.18 |
| Steepest change (LU/s) | 2.46 | 2.08 | 0 / 21 / 4 | 0.12 |

### Runs left out of the clean comparisons

b04/v3, b04/v3-kl, b04/v3-local, b04/v3-local-stems, b04/v3-local-stems-kl, c01/v3-local-stems-kl, c03/v3, c03/v3-local-stems-kl, c05/v3-local, g04/v3-kl, g04/v3-local-stems, g08/v3-local, g08/v3-local-stems-kl, g09/v3-kl, g09/v3-local, g09/v3-local-stems, g09/v3-local-stems-kl, g09/v3-stems, r06/v3, r06/v3-kl, r06/v3-local, r06/v3-local-stems, r06/v3-local-stems-kl, r06/v3-stems
