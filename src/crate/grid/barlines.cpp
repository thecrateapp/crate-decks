#include "crate/grid/barlines.h"

#include <algorithm>
#include <cmath>

#include "control/controlobject.h"
#include "crate/analysis/mixprofile.h"

namespace crate::grid {

namespace {

/// Slack for positions that went through engine samples
constexpr double kOnBeatFrames = 1.0;

mixxx::Beats::ConstIterator beatAt(const mixxx::Beats& beats, mixxx::audio::FramePos beat) {
    return beats.iteratorFrom(mixxx::audio::FramePos(beat.value() - kOnBeatFrames));
}

int floorMod(int value, int divisor) {
    const int rest = value % divisor;
    return rest < 0 ? rest + divisor : rest;
}

} // namespace

std::optional<double> downbeatSamplePosition(
        const analysis::MixProfile& profile, const mixxx::BeatsPointer& pBeats) {
    if (!pBeats || !profile.downbeatAnchorMs ||
            profile.timeSignature.value_or(kBeatsPerBar) != kBeatsPerBar) {
        return std::nullopt;
    }
    const double framesPerMs = pBeats->getSampleRate().toDouble() / 1000.0;
    const double anchor = static_cast<double>(*profile.downbeatAnchorMs) * framesPerMs;
    const double tolerance = kDownbeatToleranceMs * framesPerMs;
    const auto it = pBeats->iteratorFrom(mixxx::audio::FramePos(anchor - tolerance));
    if (it == pBeats->cend() || std::abs((*it).value() - anchor) > tolerance) {
        return std::nullopt;
    }
    return (*it).toEngineSamplePos();
}

bool isBarBeat(const mixxx::Beats& beats,
        mixxx::audio::FramePos beat,
        mixxx::audio::FramePos downbeat) {
    return floorMod(beatAt(beats, beat) - beatAt(beats, downbeat), kBeatsPerBar) == 0;
}

std::optional<PhrasePosition> phrasePositionAt(const mixxx::Beats& beats,
        mixxx::audio::FramePos downbeat,
        mixxx::audio::FramePos position) {
    const auto anchor = beatAt(beats, downbeat);
    auto first = beatAt(beats, mixxx::audio::FramePos(0.0));
    first += floorMod(anchor - first, kBeatsPerBar);
    // The last beat at or before the position
    auto current = beats.iteratorFrom(mixxx::audio::FramePos(position.value() + kOnBeatFrames));
    --current;
    const int count = current - first;
    if (count < 0) {
        return std::nullopt;
    }
    constexpr int kBeatsPerPhrase = kBeatsPerBar * kBarsPerPhrase;
    PhrasePosition result;
    result.bar = count / kBeatsPerBar + 1;
    result.beat = count % kBeatsPerBar + 1;
    result.phrase = count / kBeatsPerPhrase + 1;
    result.beatInPhrase = count % kBeatsPerPhrase;
    result.barInPhrase = result.beatInPhrase / kBeatsPerBar + 1;
    return result;
}

std::optional<mixxx::audio::FramePos> deckDownbeat(const QString& group) {
    const ControlObject* pControl = ControlObject::getControl(
            ConfigKey(group, QStringLiteral("crate_downbeat_position")),
            ControlFlag::NoWarnIfMissing);
    if (!pControl || pControl->get() < 0.0) {
        return std::nullopt;
    }
    return mixxx::audio::FramePos::fromEngineSamplePos(pControl->get());
}

double barLineAlpha(int gridAlphaPercent) {
    return std::clamp(2 * gridAlphaPercent / 100.0, 0.0, 1.0);
}

double beatLineAlpha(int gridAlphaPercent) {
    return barLineAlpha(gridAlphaPercent) / 2;
}

} // namespace crate::grid
