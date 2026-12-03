#pragma once

#include <QString>
#include <optional>

#include "audio/frame.h"
#include "track/beats.h"

namespace crate::analysis {
struct MixProfile;
} // namespace crate::analysis

/// Bars and phrases on a Crate track's beat grid, counted from the downbeat
/// its mix profile names. Without one, nothing is a bar.
namespace crate::grid {

constexpr int kBeatsPerBar = 4;
constexpr int kBarsPerPhrase = 16;
/// How far a beat of the grid may be from the profile's downbeat and still be
/// it: a grid the DJ moved away from the anchor has no bars.
constexpr double kDownbeatToleranceMs = 10.0;

/// The engine sample position of the grid's beat on the profile's
/// `downbeatAnchorMs`; none without one within kDownbeatToleranceMs, or in
/// another time signature than four.
std::optional<double> downbeatSamplePosition(
        const analysis::MixProfile& profile, const mixxx::BeatsPointer& pBeats);

/// Whether `beat` starts a bar: a multiple of kBeatsPerBar beats from
/// `downbeat`, either way. Both are beats of the grid.
bool isBarBeat(const mixxx::Beats& beats,
        mixxx::audio::FramePos beat,
        mixxx::audio::FramePos downbeat);

struct PhrasePosition {
    /// From 1, the first bar beat of the track
    int bar = 1;
    /// From 1 within the bar
    int beat = 1;
    /// From 1: blocks of kBarsPerPhrase bars
    int phrase = 1;
    /// From 1 within the phrase
    int barInPhrase = 1;
    /// From 0 within the phrase
    int beatInPhrase = 0;
};

/// Where `position` is, in bars and phrases; none before the first bar.
std::optional<PhrasePosition> phrasePositionAt(const mixxx::Beats& beats,
        mixxx::audio::FramePos downbeat,
        mixxx::audio::FramePos position);

/// The downbeat of the track on the deck `group`, from its
/// `crate_downbeat_position` control; none without the control or a value.
std::optional<mixxx::audio::FramePos> deckDownbeat(const QString& group);

/// The opacity of a bar line on a grid with a downbeat, for the beat grid
/// opacity `gridAlphaPercent`: twice it, at most 1.
double barLineAlpha(int gridAlphaPercent);
/// And of the other beat lines there: half a bar line's, so that bars stand
/// out whatever the opacity. Without a downbeat the grid keeps its own.
double beatLineAlpha(int gridAlphaPercent);

} // namespace crate::grid
