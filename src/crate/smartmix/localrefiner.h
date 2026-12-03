#pragma once

#include <QStringList>
#include <array>
#include <optional>
#include <vector>

#include "crate/smartmix/transitionplan.h"

namespace crate {

struct StemAnalysis;

/// Where a track has its drums, its bass and its vocals: local stem
/// evidence, from the `stem-analysis/1` levels of the stems Decks plays.
///
/// A stem is present at a window of 250 ms when its level, averaged over
/// that window and the two on each side (1.25 s, so a breath does not
/// split a phrase), passes the server's presence cut of that stem
/// (`STEM_PRESENCE_CUTS` of crate.smart_mix.stems, calibrated in ST3): at
/// least its floor, and at most its drop below the track's loudest. The
/// server applies the same cuts to the mean of each phrase; Decks applies
/// them where the stems actually play.
class StemEvidence {
  public:
    enum class Stem {
        Drums,
        Bass,
        Vocals,
    };

    /// The cuts, in level bytes (4.25 per dB): vocals from -45 dBFS and
    /// 18 dB, bass from -40 dBFS and 17 dB, drums from -40 dBFS and 14 dB.
    struct PresenceCut {
        int floor;
        int drop;
    };
    static constexpr PresenceCut kDrumsCut{85, 60};
    static constexpr PresenceCut kBassCut{85, 72};
    static constexpr PresenceCut kVocalsCut{64, 76};
    /// Windows on each side of the one a level is averaged for.
    static constexpr int kSmoothingWindows = 2;

    /// The evidence of an analysis; none for one without levels.
    static std::optional<StemEvidence> fromAnalysis(const StemAnalysis& analysis);

    /// Whether the stem plays at `trackMs` of the track; never outside it.
    bool present(Stem stem, double trackMs) const;

    qint64 durationMs() const {
        return m_durationMs;
    }

  private:
    int m_hopMs = 250;
    qint64 m_durationMs = 0;
    /// Per stem, in Stem's order, per window.
    std::array<std::vector<bool>, 3> m_present;
};

/// Decks' local refinement of a Smart Mix plan (STEM-D10, plan ST7): a
/// deterministic scorer that ranks the server's candidate menu again with
/// stem evidence measured on the decks' own stems, and picks a candidate,
/// a discrete adjustment and stem actions.
///
/// **The score** is the server's (`CandidateWeights` of the v3 planner, in
/// crate.smart_mix.candidates): its six components weighted, less the
/// vocal penalty, plus the drums-only entry and vocal-free exit bonuses.
/// Its alignment, energy, harmonic, stability and position stay the
/// server's (the candidate's breakdown). Its stem terms are measured
/// locally on the transition as the director plays it (curves.h), every
/// 50 ms of mix time:
///
/// - voice on voice: time with both decks at full level (a crossfade gain
///   of at least 0.5, the server's `OVERLAP_FLOOR_GAIN`) and the vocals of
///   both present, over 48 s for the penalty;
/// - bass on bass: time with both basses at full level (the crossfade and
///   the plan's bass handoff on the low EQ, at least -6 dB) and present,
///   over the transition's length for the component;
/// - drums-only entry: the share of the mix before the bass handoff where
///   the incoming deck plays drums without bass or vocals;
/// - vocal-free exit: the share of the mix where the outgoing deck plays no
///   vocals.
///
/// **The options** are each entry of the menu as served, and with its
/// length stepped to the next shorter and longer of the server's
/// `phraseLengths` (SM3-D1: from the same cue, unless the menu already has
/// that window). A phrase shift is already in the menu, whose entries span
/// the neighbouring phrases. On decks that play their stems (ST6), each
/// option may add stem actions: mute the outgoing vocals from the
/// full-level window on (curves::fullLevelStart()), start the incoming track on
/// drums only (beatmatch), or hand the bass off on the stems (a plan with a
/// bass handoff). Actions remove a measured collision and earn no bonus: the
/// entry and exit terms are the music's. Each adjustment and each action costs
/// kChangeCost, so a change is only made for what it measurably fixes.
///
/// **The choice:** every option must pass PlanValidator. The highest score
/// wins, ties in the server's order with the fewest changes. It replaces
/// the plan the server would have Decks play (TransitionPlan::playable())
/// only when it scores higher; otherwise that plan stays, as it is.
class LocalRefiner {
  public:
    /// The server's candidate weights.
    static constexpr double kAlignmentWeight = 0.25;
    static constexpr double kEnergyWeight = 0.20;
    static constexpr double kHarmonicWeight = 0.15;
    static constexpr double kStabilityWeight = 0.10;
    static constexpr double kBassWeight = 0.15;
    static constexpr double kPositionWeight = 0.15;
    static constexpr double kVocalWeight = 6.0;
    static constexpr double kDrumsOnlyEntryWeight = 0.05;
    static constexpr double kVocalFreeExitWeight = 0.05;
    /// `candidate_vocal_reference_ms`.
    static constexpr double kVocalReferenceMs = 48000.0;
    /// Decks' own: the cost of each adjustment and stem action.
    static constexpr double kChangeCost = 0.01;
    /// The step of the measure, in mix time.
    static constexpr double kMeasureStepMs = 50.0;

    /// The stem terms of a plan measured on the decks' stems, as the
    /// server's `StemScore`.
    struct Measure {
        qint64 vocalOverlapMs = 0;
        qint64 bassOverlapMs = 0;
        double drumsOnlyEntry = 0.0;
        double vocalFreeExit = 0.0;
    };

    struct Input {
        /// The server's plan of the edge, with its candidate menu and
        /// policyLimits.
        TransitionPlan plan;
        qint64 outgoingDurationMs = 0;
        qint64 incomingDurationMs = 0;
        std::optional<StemEvidence> outgoing;
        std::optional<StemEvidence> incoming;
        /// Both decks play their stems, so stem actions can be added.
        bool stemActions = false;
        /// The earliest start, in the outgoing track's time, the director
        /// can still meet: options that start before it are left out. The
        /// server's plan stays the baseline whatever its start.
        std::optional<qint64> earliestStartMs;
    };

    struct Result {
        /// What to play: the refined plan (TransitionPlan::Source::DecksLocal,
        /// without the menu), or the server's (playable()) when nothing
        /// scored better.
        TransitionPlan plan;
        bool refined = false;
        /// The local scores of `plan` and of the server's.
        double score = 0.0;
        double serverScore = 0.0;
        /// `plan`'s stem terms.
        Measure measure;
        /// What it changed, for logs and the plan view: "option 2",
        /// "8 bars", "mute outgoing vocals", "drums only entry",
        /// "bass handoff on stems". Empty when it kept the server's plan.
        QStringList changes;
    };

    /// The stem terms of `plan` on these stems, with its stem actions.
    static Measure measure(const TransitionPlan& plan,
            const StemEvidence& outgoing,
            const StemEvidence& incoming);

    /// The score of a candidate with the server's `breakdown`: with the
    /// server's stem terms without a measure, with the measured ones
    /// otherwise. `changes` adjustments and actions cost kChangeCost each.
    static double score(const TransitionPlanCandidate::Breakdown& breakdown,
            const std::optional<Measure>& measure,
            qint64 durationMs,
            const TransitionPlan::StemActions& actions,
            int adjustments);

    /// The plan to play. None, and the server's plan plays, when the
    /// refinement cannot score: no menu, no policyLimits, no evidence of
    /// either track, or no plan the server would have Decks play.
    static std::optional<Result> refine(const Input& input);
};

} // namespace crate
