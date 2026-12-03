#include "crate/smartmix/localrefiner.h"

#include <algorithm>
#include <cmath>

#include "crate/smartmix/curves.h"
#include "crate/smartmix/planvalidator.h"
#include "crate/stems/stemanalyzer.h"

namespace crate {

namespace {

/// The server's `OVERLAP_FLOOR_GAIN`: a deck is at full level from this
/// crossfade gain, and a bass from as much in dB with its EQ cut.
constexpr double kFullLevelGain = 0.5;

/// The rows of StemAnalysis::levels (drums, bass, other, vocals) of each
/// StemEvidence::Stem.
constexpr std::array<int, 3> kLevelRows{0, 1, 3};
constexpr std::array<StemEvidence::PresenceCut, 3> kCuts{
        StemEvidence::kDrumsCut,
        StemEvidence::kBassCut,
        StemEvidence::kVocalsCut,
};

/// Two plans that play the same window.
bool sameWindow(const TransitionPlan& a, const TransitionPlan& b) {
    return a.mode == b.mode && a.curve == b.curve && a.bassHandoff == b.bassHandoff &&
            a.outgoingCueMs == b.outgoingCueMs && a.incomingCueMs == b.incomingCueMs &&
            std::abs(a.durationMs - b.durationMs) <= 1;
}

/// The stem actions a plan can take on decks that play their stems, the
/// fewest first; only none without stems.
std::vector<TransitionPlan::StemActions> actionsFor(const TransitionPlan& plan, bool stems) {
    std::vector<TransitionPlan::StemActions> sets{TransitionPlan::StemActions()};
    if (!stems || !plan.mixes()) {
        return sets;
    }
    for (const bool mute : {false, true}) {
        for (const bool drums : {false, true}) {
            for (const bool bass : {false, true}) {
                const TransitionPlan::StemActions actions{mute, drums, bass};
                if (!actions.any() || (drums && !plan.isBeatmatch()) ||
                        (bass && !plan.hasBassHandoff())) {
                    continue;
                }
                sets.push_back(actions);
            }
        }
    }
    std::stable_sort(sets.begin(),
            sets.end(),
            [](const TransitionPlan::StemActions& a, const TransitionPlan::StemActions& b) {
                const auto count = [](const TransitionPlan::StemActions& actions) {
                    return int{actions.muteOutgoingVocals} + int{actions.drumsOnlyEntry} +
                            int{actions.bassOnStems};
                };
                return count(a) < count(b);
            });
    return sets;
}

int actionCount(const TransitionPlan::StemActions& actions) {
    return int{actions.muteOutgoingVocals} + int{actions.drumsOnlyEntry} +
            int{actions.bassOnStems};
}

QStringList actionNames(const TransitionPlan::StemActions& actions) {
    QStringList names;
    if (actions.muteOutgoingVocals) {
        names.append(QStringLiteral("mute outgoing vocals"));
    }
    if (actions.drumsOnlyEntry) {
        names.append(QStringLiteral("drums only entry"));
    }
    if (actions.bassOnStems) {
        names.append(QStringLiteral("bass handoff on stems"));
    }
    return names;
}

} // namespace

std::optional<StemEvidence> StemEvidence::fromAnalysis(const StemAnalysis& analysis) {
    if (analysis.hopMs <= 0 || analysis.durationMs <= 0) {
        return std::nullopt;
    }
    StemEvidence evidence;
    evidence.m_hopMs = analysis.hopMs;
    evidence.m_durationMs = analysis.durationMs;
    for (std::size_t stem = 0; stem < kLevelRows.size(); ++stem) {
        const QByteArray& levels = analysis.levels[kLevelRows[stem]];
        if (levels.isEmpty()) {
            return std::nullopt;
        }
        const int windows = static_cast<int>(levels.size());
        std::vector<double> smoothed(windows, 0.0);
        double loudest = 0.0;
        for (int window = 0; window < windows; ++window) {
            const int first = std::max(0, window - kSmoothingWindows);
            const int last = std::min(windows - 1, window + kSmoothingWindows);
            double sum = 0.0;
            for (int other = first; other <= last; ++other) {
                sum += static_cast<quint8>(levels[other]);
            }
            smoothed[window] = sum / (last - first + 1);
            loudest = std::max(loudest, smoothed[window]);
        }
        const PresenceCut cut = kCuts[stem];
        std::vector<bool>& present = evidence.m_present[stem];
        present.resize(windows);
        for (int window = 0; window < windows; ++window) {
            present[window] = smoothed[window] >= cut.floor &&
                    smoothed[window] >= loudest - cut.drop;
        }
    }
    return evidence;
}

bool StemEvidence::present(Stem stem, double trackMs) const {
    if (!(trackMs >= 0.0) || trackMs >= static_cast<double>(m_durationMs)) {
        return false;
    }
    const std::vector<bool>& windows = m_present[static_cast<std::size_t>(stem)];
    const auto window = static_cast<std::size_t>(trackMs / m_hopMs);
    return window < windows.size() && windows[window];
}

LocalRefiner::Measure LocalRefiner::measure(const TransitionPlan& plan,
        const StemEvidence& outgoing,
        const StemEvidence& incoming) {
    Measure measure;
    const double durationMs = static_cast<double>(plan.durationMs);
    if (durationMs <= 0.0) {
        return measure;
    }
    using Stem = StemEvidence::Stem;
    using curves::Role;
    const TransitionPlan::StemActions& actions = plan.stemActions;
    const bool djBlend = plan.isBeatmatch() && plan.curve == TransitionPlan::Curve::DjBlend;
    const bool eqHandoff = plan.hasBassHandoff() && !actions.bassOnStems;
    const double rate = plan.isBeatmatch() ? plan.incomingTempoRatio : 1.0;
    const double handoff = plan.handoffProgress;
    const double fullLevelDb = curves::dbFromGain(kFullLevelGain);
    double vocalMs = 0.0;
    double bassMs = 0.0;
    int entrySteps = 0;
    int entryCovered = 0;
    int steps = 0;
    int exitCovered = 0;
    for (double startMs = 0.0; startMs < durationMs; startMs += kMeasureStepMs) {
        const double stepMs = std::min(kMeasureStepMs, durationMs - startMs);
        const double atMs = startMs + stepMs / 2.0;
        const double progress = atMs / durationMs;
        const double outgoingMs = static_cast<double>(plan.outgoingCueMs) + atMs;
        const double incomingMs = static_cast<double>(plan.startIncomingCueMs()) + atMs * rate;
        const curves::EqualPowerGains gains =
                curves::equalPower(curves::crossfade(progress, djBlend));
        const bool outgoingFull = gains.outgoing >= kFullLevelGain;
        const bool incomingFull = gains.incoming >= kFullLevelGain;
        const bool beforeHandoff = progress < handoff;
        const bool incomingDrumsOnly = actions.drumsOnlyEntry && beforeHandoff;

        // Voice on voice
        if (outgoingFull && incomingFull && !actions.muteOutgoingVocals && !incomingDrumsOnly &&
                outgoing.present(Stem::Vocals, outgoingMs) &&
                incoming.present(Stem::Vocals, incomingMs)) {
            vocalMs += stepMs;
        }

        // Bass on bass: the crossfade and the bass handoff, on the EQ or
        // on the stems
        bool outgoingBass = false;
        bool incomingBass = false;
        if (actions.bassOnStems) {
            outgoingBass = outgoingFull && beforeHandoff;
            incomingBass = incomingFull && !beforeHandoff;
        } else {
            const double outgoingDb = curves::dbFromGain(gains.outgoing) +
                    (eqHandoff ? curves::bassCutDb(Role::Outgoing, progress, handoff) : 0.0);
            const double incomingDb = curves::dbFromGain(gains.incoming) +
                    (eqHandoff ? curves::bassCutDb(Role::Incoming, progress, handoff) : 0.0);
            outgoingBass = outgoingDb >= fullLevelDb;
            incomingBass = incomingDb >= fullLevelDb;
        }
        if (outgoingBass && incomingBass && !incomingDrumsOnly &&
                outgoing.present(Stem::Bass, outgoingMs) &&
                incoming.present(Stem::Bass, incomingMs)) {
            bassMs += stepMs;
        }

        // The music's own entry and exit, whatever the actions
        if (beforeHandoff) {
            ++entrySteps;
            if (incoming.present(Stem::Drums, incomingMs) &&
                    !incoming.present(Stem::Bass, incomingMs) &&
                    !incoming.present(Stem::Vocals, incomingMs)) {
                ++entryCovered;
            }
        }
        ++steps;
        if (!outgoing.present(Stem::Vocals, outgoingMs)) {
            ++exitCovered;
        }
    }
    measure.vocalOverlapMs = std::llround(vocalMs);
    measure.bassOverlapMs = std::llround(bassMs);
    measure.drumsOnlyEntry = entrySteps > 0 ? static_cast<double>(entryCovered) / entrySteps : 0.0;
    measure.vocalFreeExit = steps > 0 ? static_cast<double>(exitCovered) / steps : 0.0;
    return measure;
}

double LocalRefiner::score(const TransitionPlanCandidate::Breakdown& breakdown,
        const std::optional<Measure>& measure,
        qint64 durationMs,
        const TransitionPlan::StemActions& actions,
        int adjustments) {
    double bass = breakdown.bass;
    double vocal = breakdown.vocal.value_or(0.0);
    double entry = breakdown.stems ? breakdown.stems->drumsOnlyEntry : 0.0;
    double exit = breakdown.stems ? breakdown.stems->vocalFreeExit : 0.0;
    if (measure && durationMs > 0) {
        bass = std::clamp(1.0 -
                        static_cast<double>(measure->bassOverlapMs) /
                                static_cast<double>(durationMs),
                0.0,
                1.0);
        vocal = std::clamp(
                static_cast<double>(measure->vocalOverlapMs) / kVocalReferenceMs, 0.0, 1.0);
        entry = measure->drumsOnlyEntry;
        exit = measure->vocalFreeExit;
    }
    return kAlignmentWeight * breakdown.alignment + kEnergyWeight * breakdown.energy +
            kHarmonicWeight * breakdown.harmonic + kStabilityWeight * breakdown.stability +
            kBassWeight * bass + kPositionWeight * breakdown.position - kVocalWeight * vocal +
            kDrumsOnlyEntryWeight * entry + kVocalFreeExitWeight * exit -
            kChangeCost * (adjustments + actionCount(actions));
}

std::optional<LocalRefiner::Result> LocalRefiner::refine(const Input& input) {
    const TransitionPlan& server = input.plan;
    if (server.candidates.empty() || !server.policyLimits || !input.outgoing ||
            !input.incoming) {
        return std::nullopt;
    }
    const std::optional<TransitionPlan> playable =
            server.playable(input.outgoingDurationMs, input.incomingDurationMs);
    if (!playable) {
        return std::nullopt;
    }
    const TransitionPlanCandidate* pPlayed = nullptr;
    for (const TransitionPlanCandidate& candidate : server.candidates) {
        if (candidate.index == playable->candidateIndex) {
            pPlayed = &candidate;
            break;
        }
    }
    if (!pPlayed) {
        return std::nullopt;
    }
    const auto measured = [&input](const TransitionPlan& plan) -> std::optional<Measure> {
        if (!plan.mixes()) {
            return std::nullopt;
        }
        return LocalRefiner::measure(plan, *input.outgoing, *input.incoming);
    };

    Result kept;
    kept.plan = *playable;
    const std::optional<Measure> keptMeasure = measured(kept.plan);
    kept.measure = keptMeasure.value_or(Measure());
    kept.serverScore = score(pPlayed->breakdown,
            keptMeasure,
            kept.plan.durationMs,
            TransitionPlan::StemActions(),
            0);
    kept.score = kept.serverScore;

    std::optional<Result> best;
    const QList<int>& lengths = server.policyLimits->phraseLengths;
    for (const TransitionPlanCandidate& candidate : server.candidates) {
        // The entry as served, then its length one step shorter and longer
        QList<std::pair<TransitionPlan, QString>> variants{{candidate.plan, QString()}};
        if (candidate.lengthBars && *candidate.lengthBars > 0) {
            const int bars = *candidate.lengthBars;
            const auto at = std::find(lengths.cbegin(), lengths.cend(), bars);
            if (at != lengths.cend()) {
                QList<int> steps;
                if (at != lengths.cbegin()) {
                    steps.append(*(at - 1));
                }
                if (at + 1 != lengths.cend()) {
                    steps.append(*(at + 1));
                }
                for (const int stepBars : std::as_const(steps)) {
                    TransitionPlan stepped = candidate.plan;
                    stepped.durationMs = std::llround(
                            static_cast<double>(candidate.plan.durationMs) *
                            stepBars / bars);
                    const bool inMenu = std::any_of(server.candidates.cbegin(),
                            server.candidates.cend(),
                            [&stepped](const TransitionPlanCandidate& other) {
                                return sameWindow(other.plan, stepped);
                            });
                    if (!inMenu) {
                        variants.append({stepped, QStringLiteral("%1 bars").arg(stepBars)});
                    }
                }
            }
        }
        for (const auto& [variant, adjustment] : std::as_const(variants)) {
            const int adjustments = adjustment.isEmpty() ? 0 : 1;
            for (const TransitionPlan::StemActions& actions :
                    actionsFor(variant, input.stemActions)) {
                if (input.earliestStartMs && variant.outgoingCueMs < *input.earliestStartMs) {
                    // The director could no longer start it on time
                    continue;
                }
                TransitionPlan option = variant;
                option.stemActions = actions;
                if (!PlanValidator::accepts(
                            option, input.outgoingDurationMs, input.incomingDurationMs)) {
                    continue;
                }
                const std::optional<Measure> optionMeasure = measured(option);
                const double optionScore = score(candidate.breakdown,
                        optionMeasure,
                        option.durationMs,
                        actions,
                        adjustments);
                if (best && optionScore <= best->score) {
                    continue;
                }
                Result result;
                result.plan = option;
                result.score = optionScore;
                result.serverScore = kept.serverScore;
                result.measure = optionMeasure.value_or(Measure());
                if (option.candidateIndex != playable->candidateIndex) {
                    result.changes.append(QStringLiteral("option %1").arg(candidate.index + 1));
                }
                if (adjustments > 0) {
                    result.changes.append(adjustment);
                }
                result.changes.append(actionNames(actions));
                best = result;
            }
        }
    }
    if (!best || best->changes.isEmpty() || best->score <= kept.score) {
        return kept;
    }
    best->refined = true;
    best->plan.source = TransitionPlan::Source::DecksLocal;
    return best;
}

} // namespace crate
