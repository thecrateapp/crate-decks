#pragma once

#include <QObject>
#include <QString>
#include <array>
#include <functional>
#include <memory>
#include <optional>

#include "crate/smartmix/livemix.h"
#include "track/track_decl.h"

class ControlObject;

namespace crate {

/// The decks' controls the skin and the waveforms read to show the live mix:
/// positions in engine samples, -1 without a value, and flags. Only Crate
/// writes them.
class DeckDisplayControls : public QObject {
    Q_OBJECT
  public:
    static constexpr int kDecks = 4;

    /// `trackOn` is the track a deck holds, for its sample rate.
    explicit DeckDisplayControls(std::function<TrackPointer(const QString& group)> trackOn,
            QObject* pParent = nullptr);
    ~DeckDisplayControls() override;

    /// `crate_mix_start_position`, `crate_mix_entry_position`,
    /// `crate_bass_swap_position` and `crate_mix_end_position`: the outgoing
    /// deck's start, bass swap and end, the incoming deck's entry and bass
    /// swap; every other deck has none. `crate_mix_marks`, which the skin's
    /// marks take as their visibility, is 1 while the deck has any, and
    /// goes through 0 when one moves: the waveforms only read their marks
    /// again on a visibility or cue change.
    void showMix(const std::optional<LiveMix::Snapshot>& snapshot);
    /// `crate_downbeat_position`. Setting the value it has again goes through
    /// none: the grid under it may have changed.
    void setDownbeat(const QString& group, std::optional<double> engineSamples);
    /// `crate_track_cached`
    void setCached(const QString& group, bool cached);

  private:
    struct Deck {
        std::unique_ptr<ControlObject> pMixStart;
        std::unique_ptr<ControlObject> pMixEntry;
        std::unique_ptr<ControlObject> pBassSwap;
        std::unique_ptr<ControlObject> pMixEnd;
        std::unique_ptr<ControlObject> pMarks;
        std::unique_ptr<ControlObject> pDownbeat;
        std::unique_ptr<ControlObject> pCached;
    };

    Deck* deckOf(const QString& group);
    double engineSamples(const QString& group, std::optional<double> trackMs) const;

    const std::function<TrackPointer(const QString& group)> m_trackOn;
    std::array<Deck, kDecks> m_decks;
};

} // namespace crate
