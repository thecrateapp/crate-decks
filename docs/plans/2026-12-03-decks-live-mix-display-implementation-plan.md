# Decks live mix display Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Decks shows what Smart Mix is doing while it mixes: the deck's Smart Mix line, mix marks and span, bar lines, phrase rule, "Cached", and low EQ and crossfader lanes.

**Architecture:** One model, `crate::LiveMix`, turns the assistant's or Auto DJ's plan into moments and progress; thin Qt controls, binders and widgets read it. Grid math lives in `crate::grid`. Only the two beat renderers of Mixxx change.

**Tech Stack:** C++20, Qt 6 widgets, Mixxx skin XML, GoogleTest (`mixxx-test`), CMake/Ninja.

**Spec:** `docs/plans/2026-12-03-decks-live-mix-display-design.md`

## Global Constraints

- Branch `feat/decks-live-mix`, worktree `~/Code/Ninja/crate-decks-live-mix`; one PR to `main` at the end. Push and PR only when Diego asks.
- Crate code in `src/crate/`, tests in `src/test/crate/`; new sources and tests are added by hand to `CMakeLists.txt`.
- UI logic in models without `QWidget`; views are thin.
- No colour, size, radius or font by hand: `res/crate-design/tokens.json` and its generator (`tools/crate-design/generate.py`).
- Visible C++ strings are translatable (`tr()`); no upstream product name in our code or comments (`tools/crate-brand/inventory.py --check`).
- The main thread never blocks more than 16 ms; nothing here touches the engine thread or how a transition is played.
- Per-deck controls cover `[Channel1]` to `[Channel4]`, are -1 (positions) or 0 (flags) without a value, and exist before the skin loads.
- Without a downbeat, a plan or a Crate track, an element is empty; nothing guesses.
- Commits: `feat(decks): …`, subject under 72 characters, body with the reason, every commit builds, no attribution.
- Build: `-j8` under `flock ~/Code/Ninja/crate-agents/locks/cxx-build.lock`. Tests: `build/mixxx-test --gtest_filter=…`.

## Review Focus

1. A track ejected or replaced during a transition: line, marks and span clear at once; nothing of the old plan stays on the new track (Tasks 2 and 3).
2. A local file, or a Crate track without a downbeat: no bar lines, no phrase rule, no "Cached" for local files, no assertion (Tasks 6 and 7).
3. The DJ moves or halves the grid after loading: bars follow the grid or disappear, never off the beats (Task 7).
4. The outgoing deck seeks or loops past the mix start while the plan waits: the countdown stays at 0:00 and the lane full, never negative (Task 1).
5. A transition between decks 3 and 4, or from B to A: every element lands on the right deck (Tasks 3 and 4).

---

### Task 1: `crate::LiveMix`

**Files:**
- Create: `src/crate/smartmix/livemix.{h,cpp}`
- Test: `src/test/crate/livemix_test.cpp` (fixtures as `transitionplanviewmodel_test.cpp`)
- Modify: `CMakeLists.txt`

**Interfaces:**
- Consumes: `widgets::PlanDeck`, `widgets::TransitionPlanViewModel` (`windowStartMs()`, `windowEndMs()`, `bassSwap()`, `barAt()`, `incomingPositionAt()`, the entry moment's label), `TransitionPlan::startIncomingCueMs()`.
- Produces, namespace `crate`:

```cpp
struct LiveMixInput {
    enum class Phase { Planned, Prepared, Running };
    Phase phase = Phase::Planned;
    TransitionPlan plan;
    widgets::PlanDeck outgoing;
    widgets::PlanDeck incoming;
    double outgoingPositionMs = 0.0;
    /// Running: where the director started and how long it plays.
    std::optional<std::pair<double, double>> played;
};
class LiveMix : public QObject {
  public:
    struct Snapshot {
        LiveMixInput::Phase phase;
        QString outgoingGroup, incomingGroup;
        TransitionPlan::Mode mode;
        bool bassHandoff;
        double startMs, exitMs;                       // outgoing track time
        std::optional<double> bassSwapMs;
        double entryMs, incomingExitMs;               // incoming track time
        std::optional<double> incomingBassSwapMs;
        std::optional<int> entryBar;                  // outgoing bar of the entry
        bool entryOnIntroCue;
    };
    struct Progress { bool running; double msLeft; double fraction; };
    using Source = std::function<std::optional<LiveMixInput>()>;
    explicit LiveMix(QObject* pParent = nullptr);
    void setSource(Source source);                    // {} clears
    void refresh();                                   // rebuilds if the edge changed
    void tick();                                      // position only
    const std::optional<Snapshot>& snapshot() const;
    std::optional<Progress> progress() const;
  signals:
    void changed();
    void progressed();
};
```

It runs its own 10 Hz `QTimer` (`tick()`, and `refresh()` every tenth). The view model is rebuilt only when the groups, track locations, beats, plan cues, duration, candidate index or phase change.

- [ ] **Step 1: Write the failing tests** (`CrateLiveMixTest`):
  - `EmptyWithoutASource`: no snapshot, no progress.
  - `MomentsOfABeatmatchWithBassSwap`: `startMs == SmartMixDirector::startAtMs(plan, outgoing.durationMs)`; `exitMs == startMs + plan.durationMs`; `bassSwapMs` equals the view model's `bassSwap()->atMs`; `entryMs == plan.startIncomingCueMs()`; `incomingExitMs == entryMs + plan.durationMs * plan.incomingTempoRatio` (±1 ms).
  - `NoHandoffNoSwap`: both swap fields empty.
  - `CountsDownInRealTime`: position `startMs - 10000`, outgoing rate 1.0 gives `msLeft` 10000, `fraction == position / startMs`, `running` false; rate 1.25 gives `msLeft` 8000.
  - `RunningFollowsWhatTheDirectorPlays`: phase `Running`, `played {start, duration}`: `msLeft == (start + duration - position) / rate`, `fraction == (position - start) / duration`.
  - `PastTheStartWhileWaiting`: position `startMs + 5000`, phase `Planned`: `msLeft` 0, `fraction` 1.
  - `ClearsOnceWhenTheSourceEmpties`: `changed` once, then silent.
  - `RebuildsForAnotherTrack`: a new incoming track emits `changed`; the same input does not.
- [ ] **Step 2: Run** `--gtest_filter='CrateLiveMixTest.*'`. Expected: build fails, `livemix.h` missing.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run** the same filter. Expected: 8 passed.
- [ ] **Step 5: Commit** `feat(decks): model the Smart Mix transition in progress`.

### Task 2: Feed it from the assistant and Auto DJ

**Files:**
- Modify: `src/crate/smartmix/autodjsmartmixadapter.{h,cpp}`, `src/crate/smartmix/smartmixassist.h`, `src/crate/crateservers.{h,cpp}`, `src/library/crateserver/crateserverfeature.cpp`
- Create: `src/crate/smartmix/livemixsources.{h,cpp}`
- Test: `src/test/crate/autodjsmartmix_test.cpp`, `src/test/crate/assistpanel_test.cpp`

**Interfaces:**
- Produces:
  - `struct AutoDJSmartMixAdapter::Edge { QString fromGroup, toGroup; TransitionPlan plan; SmartMixDirector::State state; };`
  - `std::optional<Edge> AutoDJSmartMixAdapter::upcomingEdge() const;` empty unless Auto DJ is on in Crate Smart Mix; the director's plan and decks once active; else `cachedPlanFor()` from the playing deck of `autoDjDecks()` to the other.
  - `const SmartMixDirector& SmartMixAssist::director() const;`
  - `std::optional<LiveMixInput> readLiveMix(const SmartMixAssist* pAssist, const AutoDJSmartMixAdapter* pAutoDj, PlayerInfo& playerInfo);` with `[AutoDJ],enabled` the adapter's edge, else the assistant's plan in `Ready`, `Prepared`, `Executing` or `Running`. Positions from `playposition` and `duration`, rate from `rate_ratio`, decks via `PlanDeck::fromTrack()`. `played` from the director's `report()` when running.
  - `LiveMix* CrateServers::liveMix() const;` created in `start()` before the skin loads.
- The feature calls `liveMix()->setSource(…)` after creating both, refreshes it on `SmartMixAssist::changed`, `AutoDJSmartMixAdapter::refreshed` and both directors' `stateChanged`, and sets an empty source before destroying them.

- [ ] **Step 1: Write the failing tests:** `AutoDJSmartMixAdapterTest.UpcomingEdgeIsTheCachedPlanBeforeTheHandover`; `.NoUpcomingEdgeInAnotherAutoDjMode`; `CrateSmartMixAssistTest.LiveMixReadsTheAssistantsPlan` (groups, `Planned`, position); `.LiveMixEmptiesWhenATrackIsEjected` (eject the incoming track, `refresh()`, no snapshot).
- [ ] **Step 2: Run** them. Expected: build fails on `upcomingEdge` and `readLiveMix`.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run** `--gtest_filter='AutoDJSmartMix*:CrateSmartMixAssist*:CrateServerFeature*'`. Expected: all pass.
- [ ] **Step 5: Commit** `feat(decks): feed the live mix from the assistant and Auto DJ`.

### Task 3: Deck controls and mix marks

**Files:**
- Create: `src/crate/ui/skin/deckdisplaycontrols.{h,cpp}`
- Modify: `src/crate/crateservers.{h,cpp}`, `res/skins/CrateDecks/waveform_visual.xml`
- Test: `src/test/crate/deckdisplaycontrols_test.cpp`, `src/test/crate/skinloadtest.cpp`

**Interfaces:**
- Consumes: `LiveMix::snapshot()`, `LiveMix::changed`.
- Produces, namespace `crate`:
  - `class DeckDisplayControls : public QObject` with `static constexpr int kDecks = 4;`, `explicit DeckDisplayControls(std::function<TrackPointer(const QString& group)> trackOn, QObject* pParent = nullptr);`
  - `void showMix(const std::optional<LiveMix::Snapshot>& snapshot);`
  - `void setDownbeat(const QString& group, std::optional<double> engineSamples);`
  - `void setCached(const QString& group, bool cached);`
  - `DeckDisplayControls* CrateServers::deckControls() const;`
  - Controls per deck: `crate_mix_start_position`, `crate_mix_entry_position`, `crate_bass_swap_position`, `crate_mix_end_position`, `crate_downbeat_position` (-1), `crate_track_cached` (0).
- Positions are `mixxx::audio::FramePos(ms * sampleRate / 1000).toEngineSamplePos()` at the deck's track sample rate; -1 without a track or sample rate. Outgoing: start, bass swap, end. Incoming: entry, bass swap.
- Skin: four `<Mark>`s with `<Text>` `MIX START`, `ENTRY`, `BASS SWAP`, `EXIT`, `<Align>top|right</Align>`, deck colour.

- [ ] **Step 1: Write the failing tests:** `CrateDeckDisplayControlsTest.MarksTheMixInEngineSamples` (44100 Hz, `startMs` 1000 gives 88200); `.ClearsEveryDeckWithoutAMix`; `.MarksDecksThreeAndFour` (outgoing `[Channel4]`, incoming `[Channel3]`; decks 1 and 2 stay -1); `.NoPositionWithoutATrack`; `CrateSkinLoadTest.WaveformsDeclareTheMixMarks` (parse `waveform_visual.xml` with `QDomDocument`: a `<Mark><Control>` for each of the four).
- [ ] **Step 2: Run** them. Expected: build fails, header missing.
- [ ] **Step 3: Implement**; `CrateServers` owns it next to `LiveMix` and connects `changed` to `showMix()`.
- [ ] **Step 4: Run** `--gtest_filter='CrateDeckDisplayControls*:CrateSkinLoadTest.*'`. Expected: all pass.
- [ ] **Step 5: Commit** `feat(decks): mark the transition on the scrolling waveforms`.

### Task 4: Smart Mix line

**Files:**
- Create: `src/crate/smartmix/mixlinetext.{h,cpp}`, `src/crate/ui/widgets/progresslane.{h,cpp}`, `src/crate/ui/skin/mixline.{h,cpp}`
- Modify: `res/skins/CrateDecks/{deck_next.xml,skin.xml,style.qss}`, `src/crate/ui/skin/crateskin.cpp`
- Test: `src/test/crate/mixlinetext_test.cpp`, `src/test/crate/skinloadtest.cpp`

**Interfaces:**
- Consumes: `LiveMix` (`snapshot()`, `progress()`, `changed`, `progressed`).
- Produces: `struct MixLine { QString text; QString countdown; double fraction = 0.0; };`
  `MixLine mixLineFor(const QString& group, const std::optional<LiveMix::Snapshot>&, const std::optional<LiveMix::Progress>&);`
  `void bindMixLines(QWidget* pSkinRoot, const SkinVariables& variables, LiveMix* pMix);`, as `placeDownloadedRanges`.
- Exact copy: outgoing `Smart Mix · next → B · beatmatch · bass swap` (kinds `beatmatch`, `crossfade` for Adaptive, `gapless`; ` · bass swap` only with a handoff); countdown `m:ss` of `msLeft`, rounded up. Incoming `Smart Mix · incoming from A · enters at intro cue`, or `enters at 0:32` (`entryMs`); countdown `bar 65` while waiting (`m:ss` without a bar), `mixing` while running. A deck outside the mix: all empty, fraction 0.
- `deck_next.xml`: visible while `[CrateDecks],layout_short` is 0 (`<Transform><Not/></Transform>`); the lane takes a slot label `CrateNextSlot` naming its deck. The `show_smartmix_line` attribute leaves `skin.xml`; the screenshot test's placeholder loops drop it.

- [ ] **Step 1: Write the failing tests:** `CrateMixLineTest.OutgoingWaiting`, `.IncomingWaitingOnItsIntroCue`, `.IncomingAtATime`, `.Running`, `.GaplessWithoutSwap`, `.EmptyForAnotherDeck`, each asserting the strings above; `CrateSkinLoadTest.SmartMixLineFollowsTheMix` (a source on `liveMix()`, label texts of decks A and B, then empty source: texts empty, row height unchanged); `.SmartMixLineHidesOnAShortScreen` (visible at 1920×1080, hidden at 1366×768).
- [ ] **Step 2: Run** them. Expected: build fails.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run** `--gtest_filter='CrateMixLine*:CrateSkinLoadTest.*'`. Expected: all pass.
- [ ] **Step 5: Commit** `feat(decks): show the Smart Mix line on each deck`.

### Task 5: Mix span under the overview

**Files:**
- Create: `src/crate/ui/widgets/mixspanlane.{h,cpp}`
- Modify: `res/skins/CrateDecks/deck_overview.xml`, `src/crate/ui/skin/crateskin.cpp`
- Test: `src/test/crate/mixspanlane_test.cpp`, `src/test/crate/skinloadtest.cpp`

**Interfaces:**
- Produces: `std::optional<std::pair<double, double>> mixSpanOf(const QString& group, const std::optional<LiveMix::Snapshot>&, double trackDurationMs);` fractions in [0, 1]: outgoing `[startMs, exitMs]`, incoming `[entryMs, incomingExitMs]`. `widgets::MixSpanLane` paints it as a `StrokePattern::Telemetry` hairline in the deck colour, from a slot label `CrateMixSpanSlot` above the download slot.

- [ ] **Step 1: Write the failing tests:** `CrateMixSpanTest.OutgoingAndIncomingFractions`; `.ClampsToTheTrack` (exit past the end gives 1.0); `.NoneWithoutDurationOrMix`; `CrateSkinLoadTest.ALaneUnderEveryOverviewShowsTheMixSpan`.
- [ ] **Step 2: Run.** Expected: build fails.
- [ ] **Step 3: Implement**, as `placeDownloadedRanges` places its lane.
- [ ] **Step 4: Run** `--gtest_filter='CrateMixSpan*:CrateSkinLoadTest.*'`. Expected: all pass.
- [ ] **Step 5: Commit** `feat(decks): draw the transition's span under the overview`.

### Task 6: Bar and phrase math

**Files:**
- Create: `src/crate/grid/barlines.{h,cpp}`
- Test: `src/test/crate/barlines_test.cpp`

**Interfaces:**
- Produces, namespace `crate::grid`:
  - `constexpr int kBeatsPerBar = 4; constexpr int kBarsPerPhrase = 16; constexpr double kDownbeatToleranceMs = 10.0;`
  - `std::optional<double> downbeatSamplePosition(const analysis::MixProfile&, const mixxx::BeatsPointer&);` the grid beat nearest `downbeatAnchorMs`, if within the tolerance and `timeSignature` is 4 or absent.
  - `bool isBarBeat(const mixxx::Beats&, mixxx::audio::FramePos beat, mixxx::audio::FramePos downbeat);` iterator distance modulo 4, also before the downbeat.
  - `struct PhrasePosition { int bar; int beat; int phrase; int barInPhrase; int beatInPhrase; };` (`bar`, `beat`, `phrase`, `barInPhrase` from 1; `beatInPhrase` 0 to 63).
  - `std::optional<PhrasePosition> phrasePositionAt(const mixxx::Beats&, mixxx::audio::FramePos downbeat, mixxx::audio::FramePos position);` bar 1 is the first bar beat at or after frame 0; empty before it.
  - `double barLineAlpha(int gridAlphaPercent);` `min(1.0, 2 * percent / 100.0)`.

- [ ] **Step 1: Write the failing tests** on a 120 BPM constant grid at 44100 Hz (beat 22050 frames): `DownbeatOnTheGrid`; `NoneFurtherThanTenMs` (anchor 11 ms off); `NoneInThreeFour`; `NoneWithoutAnchorOrGrid`; `EveryFourthBeatIsABar` (including beats before the anchor); `PhrasePositionAtBar49Beat3` (`bar` 49, `beat` 3, `phrase` 4, `barInPhrase` 1); `EmptyBeforeTheFirstBar`; `BarAlphaDoublesAndCaps` (20 gives 0.4, 90 gives 1.0).
- [ ] **Step 2: Run** `--gtest_filter='CrateBarLines*'`. Expected: build fails.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run** it. Expected: 8 passed.
- [ ] **Step 5: Commit** `feat(decks): find bars and phrases on a Crate grid`.

### Task 7: Downbeat and "Cached" per deck

**Files:**
- Create: `src/crate/library/deckcratestate.{h,cpp}`
- Modify: `src/library/crateserver/crateserverfeature.cpp`, `res/skins/CrateDecks/{deck_head.xml,skin.xml}`
- Test: `src/test/crate/deckcratestate_test.cpp`, `src/test/crate/skinloadtest.cpp`

**Interfaces:**
- Consumes: `crate::DeckDisplayControls::setDownbeat/setCached`, `grid::downbeatSamplePosition`.
- Produces: `class crate::library::DeckCrateState : public QObject` with `Options { PlayerInfo* pPlayerInfo; std::function<std::optional<cache::TrackKey>(const QString& location)> trackOfFile; std::function<bool(const cache::TrackKey&)> isCached; std::function<void(const cache::TrackKey&, std::function<void(std::optional<analysis::MixProfile>)>)> profileOf; crate::DeckDisplayControls* pControls; }` and slot `void cacheChanged();`.
- It follows `PlayerInfo::trackChanged` and the track's `beatsUpdated`. A profile that arrives after the deck took another track is dropped. The feature gives `profileOf` from `ProfileStore::get()`, `isCached` from `AudioCache::cachedPath()` and connects `AudioCache::trackChanged`.
- `deck_head.xml`: `CrateDeckTrackState` visible on `[Channel<N>],crate_track_cached`; `show_track_state` leaves `skin.xml`.

- [ ] **Step 1: Write the failing tests:** `CrateDeckStateTest.CrateTrackGetsItsDownbeatAndCached`; `.LocalTrackHasNeither`; `.GridMovedByTheDjDropsTheBars` (set beats 30 ms off: downbeat -1); `.LateProfileOfAnotherTrackIsIgnored`; `.CachedFollowsTheCache`; `CrateSkinLoadTest.DeckHeadSaysCached` (as the buffering head test: `Deck A|·|124.00|BPM|Cached` while the control is 1).
- [ ] **Step 2: Run.** Expected: build fails.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run** `--gtest_filter='CrateDeckState*:CrateSkinLoadTest.*'`. Expected: all pass.
- [ ] **Step 5: Commit** `feat(decks): publish each deck's downbeat and cache state`.

### Task 8: Bar lines in the beat grid

**Files:**
- Modify (Mixxx): `src/waveform/renderers/waveformrenderbeat.{h,cpp}`, `src/waveform/renderers/allshader/waveformrenderbeat.{h,cpp}`, `CRATE_PATCHES.md`

**Interfaces:**
- Consumes: `[ChannelN],crate_downbeat_position`, `grid::isBarBeat`, `grid::barLineAlpha`.
- Under `#ifdef __CRATE__` only. Software renderer: bar lines in a second vector, drawn with `barLineAlpha()`; where that file forces alpha 1 (QOpenGL), with twice the pen width. `allshader`: bar lines in a child geometry node with the beat colour at `barLineAlpha()`. Without a downbeat both draw as before.

- [ ] **Step 1:** `TEST_GAP:` painting in both renderers needs a GL context and a waveform widget; the decision and the alpha are covered by Task 6. Write this note in the PR.
- [ ] **Step 2: Implement.**
- [ ] **Step 3: Add the `CRATE_PATCHES.md` row** with the four files, the reason and this task.
- [ ] **Step 4: Verify:** `-DCRATE=ON` build passes; `python3 tools/crate-brand/inventory.py --check` passes; `--gtest_filter='CrateSkinLoadTest.*'` passes.
- [ ] **Step 5: Commit** `feat(decks): mark bar lines on the beat grid`.

### Task 9: Phrase rule

**Files:**
- Create: `src/crate/ui/widgets/phraseruler.{h,cpp}`, `src/crate/ui/skin/phraserule.{h,cpp}`
- Modify: `res/skins/CrateDecks/{deck_phrase.xml,skin.xml,style.qss}`, `src/crate/ui/skin/crateskin.cpp`
- Test: `src/test/crate/phraserule_test.cpp`, `src/test/crate/skinloadtest.cpp`

**Interfaces:**
- Consumes: `grid::phrasePositionAt`, `crate_downbeat_position`, `playposition`, `track_samples`, the track's beats.
- Produces: `struct PhraseTexts { QString bar; QString phrase; std::optional<int> beatInPhrase; }; PhraseTexts phraseTexts(const std::optional<grid::PhrasePosition>&);` exact copy `Bar · 49.3` and `Phrase 4 · bar 1 of 16`; empty without a position. `widgets::PhraseRuler` paints 64 beats with beat, bar and phrase ticks and the position in the deck colour, from the slot `CratePhraseRulerSlot`; it repaints only when the beat changes.
- `deck_phrase.xml` visible while `layout_short` is 0; `show_phrase_rule` leaves `skin.xml`.

- [ ] **Step 1: Write the failing tests:** `CratePhraseRuleTest.Texts`; `.EmptyWithoutAPosition`; `CrateSkinLoadTest.PhraseRuleFollowsTheDeck` (a track with a grid, downbeat control set, `playposition` moved: texts change; downbeat -1: empty, height unchanged); `.PhraseRuleHidesOnAShortScreen`.
- [ ] **Step 2: Run.** Expected: build fails.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run** `--gtest_filter='CratePhraseRule*:CrateSkinLoadTest.*'`. Expected: all pass.
- [ ] **Step 5: Commit** `feat(decks): count bars and phrases under the overview`.

### Task 10: Low EQ and crossfader lanes in the Smart Mix view

**Files:**
- Modify: `src/crate/ui/widgets/{transitionplanviewmodel,transitionplanview,instrumentpainter}.{h,cpp}`, `res/crate-design/tokens.json` (and generated files)
- Test: `src/test/crate/transitionplanviewmodel_test.cpp`, `src/test/crate/transitionplanview_test.cpp`

**Interfaces:**
- Produces: `const std::optional<Levels>& lows() const;` 1 is flat, 0 is `curves::kBassCutDb`; flat without a handoff; empty for a gapless plan or `stemActions.bassOnStems`. `const std::optional<QVector<Point>>& blend() const;` `curves::crossfade(progress, djBlend)`, empty for gapless. `StrokePattern::Blend` from the new token `dashBlend` `"12 3 2 3"`.
- Lane order: Tempo, Gain, Low EQ, Crossfader, Beatmatch. Low EQ uses the bass swap's `Queue` pattern (it is the same aspect); the legend adds "Crossfader". When five lanes do not keep `planLaneMinGap`, Low EQ and Crossfader are left out first; then the view falls back as today.

- [ ] **Step 1: Write the failing tests:** `.LowsFollowTheBassSwap` (first point outgoing 1, incoming 0; last outgoing 0, incoming 1); `.LowsAreFlatWithoutAHandoff`; `.NoLowsWhenTheBassStemsSwap`; `.BlendFollowsThePlansCurve` (0, 1, and `curves::crossfade(0.5, true)` in the middle); view: `.ShortStageDropsLowAndCrossfaderFirst` (five lanes at the mockup's height, three at `lanesHeight()` of three).
- [ ] **Step 2: Run** `--gtest_filter='CrateTransitionPlan*'`. Expected: build fails.
- [ ] **Step 3: Implement**; run `python3 tools/crate-design/generate.py`.
- [ ] **Step 4: Run** the same filter, `generate.py --check` and `make test-design`. Expected: all pass.
- [ ] **Step 5: Commit** `feat(decks): draw the bass cut and crossfader in the plan view`.

### Task 11: Evidence and checks

**Files:**
- Modify: `src/test/crate/skinloadtest.cpp` (a `CrateSkinScreenshots.LiveMix` capture), `docs/plans/2026-12-03-decks-live-mix-display-implementation-plan.md` (results)

- [ ] **Step 1:** Add the capture: two analyzed tracks from `CRATE_SKIN_TRACKS`, the fake-server assistant, decks A and B during the transition, 1920×1080 and 1366×768, with the Smart Mix view.
- [ ] **Step 2:** Run it with `CRATE_SKIN_SCREENSHOTS=<dir>`; compare each element with the hero mockup; record in the plan what the headless run cannot paint (GL waveforms).
- [ ] **Step 3:** If the waveforms are not painted, run `build/crate-decks --settingsPath "$(mktemp -d)"` on a virtual X display with software GL; if that fails too, list elements 2 and 4 for Diego's desktop check.
- [ ] **Step 4:** `make checks BASE=origin/main`, `make test-asserts`, `python3 tools/crate-brand/inventory.py --check`, `ctest` in `build/`. Expected: all pass.
- [ ] **Step 5: Commit** `test(decks): capture the live mix display`.

## Results (2026-12-04)

- `make checks BASE=origin/main`: passed. `ctest` in `build/`: 2328 of 2328. With assertions (`build-asserts/`):
  2321 of 2321. `tools/crate-brand/inventory.py --check`: passed.
- Evidence: `CrateSkinScreenshots.SmartMix` with two synthetic tracks and the fake-server assistant, offscreen at
  1920 x 1080, 1366 x 768 and 2304 x 1400, and on a headless weston for the GL waveforms. Seen: the Smart Mix line,
  the phrase rule, "Cached", the span under the overviews, MIX START and ENTRY on the waveforms, the stronger bar
  lines, and the five lanes of the plan view.
- Found by the captures and fixed, each with a test seen red: a crash on quit with a track loaded, the line's and
  rule's texts going blank, the mix marks never showing, and bar lines indistinguishable at the default opacity.
- At 1920 x 1080 the Smart Mix view is too short for the low EQ and crossfader lanes; they show on a taller screen
  or with the library maximised.
- The review of the whole branch found no critical problem and three important ones, fixed with tests seen red:
  a log line each time the decks looked up Auto DJ's upcoming edge, the incoming deck naming a bar the phrase rule
  did not, and no test of the live mix through an Auto DJ transition. Also fixed: a grid halved on a paused deck
  left the phrase rule's numbering stale.
- `TEST_GAP`: painting in the beat renderers (needs a GL context and a waveform widget).
- Not seen: BASS SWAP and EXIT on the waveforms (outside the captured window), and a transition actually running
  on the engine; for Diego's desktop.
