#pragma once

#include <QList>
#include <QString>
#include <optional>
#include <vector>

namespace crate::test {

/// One callback of the render, on the kept window's clock (seconds).
struct DemoTraceRow {
    double tS = 0.0;
    /// Each deck's gain as the engine applied it (pregain ride).
    double gain[2] = {0.0, 0.0};
    /// Each deck's low EQ cut in dB, 0 or below.
    double lowDb[2] = {0.0, 0.0};
    /// The crossfader's position, -1 (outgoing) to 1 (incoming).
    double xfader = 0.0;
};

struct DemoTrackInfo {
    QString title;
    QString artist;
    double bpm = 0.0;
    /// Camelot notation, 1A to 12B; empty without a key.
    QString camelot;
};

/// What one G4 render played, for the decks.cratemusic.app hero: everything
/// comes from the same render, so what is shown is what sounded.
struct DemoInput {
    /// `<outgoing-uid>-<incoming-uid>`, also the bundle's file names.
    QString id;
    QString mode;
    /// The render's own sample rate; the audio is written as rendered.
    int sampleRate = 44100;
    /// The plan on the kept window's clock, in seconds.
    double startS = 0.0;
    double endS = 0.0;
    double entryS = 0.0;
    std::optional<double> bassHandoffS;
    DemoTrackInfo outgoing;
    DemoTrackInfo incoming;
    QList<DemoTraceRow> trace;
    /// Interleaved stereo float: the main output, and each deck's solo
    /// output (its channel with pregain and post-fader gain divided out).
    std::vector<float> mix;
    std::vector<float> solo[2];
};

/// Writes `dir/demo.json` (schema decks-demo/1: the plan, the curves
/// resampled to 30 Hz and the solo waveforms' peaks and RMS per 10 ms, all
/// scaled to 0..1) and `dir/mix.wav` (the main output, stereo float as rendered).
/// Returns false when a file cannot be written.
bool writeDemoBundle(const QString& dir, const DemoInput& in);

} // namespace crate::test
