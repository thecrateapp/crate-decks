# Smart Mix Stems · Gate STEM-G2 measurement plan

> **Input for Diego's gate STEM-G2** (stems playback and local refinement), as decided on
> 2026-11-10: automatic metrics on rendered transitions instead of a set with a real DJ setup. This
> is the plan of the measurement, written with ST7. Nothing here is measured yet, and the agent
> does not decide the gate.

- **Plan:** [Smart Mix Stems implementation plan](2026-11-08-smart-mix-stems-implementation-plan.md),
  ST6, ST7 and Gate STEM-G2. Design: STEM-D9 (playback, with the keylock check) and STEM-D10 (local
  refinement).
- **Harness:** the G4 one, `src/test/crate/decksg4render_test.cpp` (skipped without
  `CRATE_DECKS_G4_PAIRS`), and the monorepo's `tools/smart-mix-eval/decks_g4/` for pairs, metrics
  and tables, as in the [G4 and G4b report](2026-11-19-decks-g4-g4b-report.md).
- **Server:** the dev stack, never production, with the Decks flags for beatmatch, bass handoff
  and `local_refinement` on, and the stems layer of rules revision 5 (Decks only).

## 1. What STEM-G2 compares

Two switches, over the same pairs and the same server plans:

| Variant | Stems playback (ST6) | Local refinement (ST7) | What it answers |
| --- | --- | --- | --- |
| `decks-v3` | off: the original file | off: the server's plan | The baseline, as G4 after its fixes |
| `decks-v3-stems` | on: the sidecar | off | Stems playback is transparent: the same transition as the baseline |
| `decks-v3-local` | off | on, without stem actions | The local choice of candidate and length alone |
| `decks-v3-local-stems` | on | on, with stem actions | The whole of ST6 and ST7, as the app ships it |

`decks-v3-local-stems` runs a second time with keylock on and the incoming tempo off by 2–4 %
(STEM-D9: "STEM-G2 includes a listening check with keylock on"), against `decks-v3` with keylock on
over the same pairs.

## 2. Pairs

The 10 pairs of G4 (`select_pairs.py`, §2.4 of the G4 report), plus pairs for what only stems
change:

- **Beatmatch family** (STEM-G1: the stems layer applies only there): 6 edges of "G3 · Electronic
  (Q3 Q5 grids)" and 4 of "G3 · Auto DJ (industrial EBM)", both voiced on at least one side, and
  beatmatched by the server.
- **Refined edges:** a dry run of `LocalRefiner` over the 254 surveyed edges with the tracks'
  evidence, logging how often it changes the server's plan and what it changes (candidate, length,
  each stem action). Up to 6 pairs where it changes most (the largest score gain), and the same
  number where it keeps the server's plan, as a control.

Every track of these pairs gets its stems before the run: the server's stem files where the
playlists are Smart Mix playlists, Decks' own separation otherwise (`htdemucs`, the app's model),
so that each deck plays a real sidecar and the refiner reads the evidence of that sidecar.

## 3. Metrics

Per run, from the two renders of the G4 harness (the mix, and each deck alone at unity gain):

- **SM5's four** (`listen_metrics.py`, unchanged): beat clash and phase error in the overlap (Beat
  This! on each deck alone), voice on voice (YAMNet), and EBU R128 loudness step and dip, plus the
  bump and steepest change. Bass on bass below 150 Hz.
- **Stem overlap**, new and measured on the stems the decks played, not on YAMNet: vocal and bass
  overlap in milliseconds with both decks at full level, as `LocalRefiner::measure()` counts them
  but on the rendered gains. It checks that what the refiner predicted is what played.
- **Transparency of stems playback** (`decks-v3-stems` against `decks-v3`): the difference of the
  two mixes, sample for sample, at most -120 dBFS with no stem touched (ST6.PR1's own test, here on
  real tracks), and the same four metrics within SM5's noise floors.
- **Keylock:** the same four metrics with keylock on, plus the spectral flux of each deck alone
  around its drum onsets (transient smearing of four stretched stems against one).
- **Deviation CSV:** the director's report per run (`candidateIndex`, start deviation, lateness),
  with three new columns: `transitionSource` (`deterministic` or `decks_local`), the refiner's
  `changes` and its `serverScore` and `score`.

Better and worse as in G4: beyond SM5's noise floors, net on SM5's four, two-sided sign test per
variant against `decks-v3`; with about 30 pairs it flags moderate effects. The refined and control
subsets are reported apart, since the refiner leaves most edges alone.

## 4. What the harness needs first

ST6.PR2 (stem actions in the director) must be on `main`. Then, in the harness only:

1. `CRATE_DECKS_G4_VARIANTS` takes the four variants of §1, and `CRATE_DECKS_G4_KEYLOCK` the
   keylock run.
2. Each deck loads the pair's sidecar (ST6.PR1's hook) when the variant has stems.
3. The adapter gets a `StemEvidenceStore` and `deckPlaysStems` when the variant refines, as the app
   wires them (`CrateServerFeature`).
4. `report.json` and the deviation CSV gain the columns of §3.

## 5. What Diego decides at STEM-G2

The agent writes the report with the numbers of §3 and a verdict proposal per question, and stops.

1. **Stems playback on by default** for tracks with a valid sidecar, if `decks-v3-stems` is
   transparent.
2. **Local refinement on by default**, if `decks-v3-local` measures better than or the same as
   `decks-v3` on SM5's four.
3. **Stem actions on by default**, if `decks-v3-local-stems` measures better than `decks-v3-local`
   on voice on voice and bass on bass without a worse loudness dip.
4. **Length steps** (SM3-D1) kept, if the refined edges that took one measure no worse than those
   that only changed candidate: their alignment, harmonic, stability and position stay the
   server's for the original length (an approximation of ST7).
5. **Keylock with stems**, if the keylock run measures the same as `decks-v3` with keylock on.
