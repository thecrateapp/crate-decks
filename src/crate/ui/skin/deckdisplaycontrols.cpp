#include "crate/ui/skin/deckdisplaycontrols.h"

#include "audio/frame.h"
#include "control/controlobject.h"
#include "moc_deckdisplaycontrols.cpp"
#include "track/track.h"

namespace crate {

namespace {

constexpr double kNone = -1.0;

QString deckGroup(int index) {
    return QStringLiteral("[Channel%1]").arg(index + 1);
}

std::unique_ptr<ControlObject> control(const QString& group, const char* item, double value) {
    return std::make_unique<ControlObject>(
            ConfigKey(group, QString::fromLatin1(item)), true, false, false, value);
}

} // namespace

DeckDisplayControls::DeckDisplayControls(
        std::function<TrackPointer(const QString& group)> trackOn, QObject* pParent)
        : QObject(pParent),
          m_trackOn(std::move(trackOn)) {
    for (int index = 0; index < kDecks; ++index) {
        const QString group = deckGroup(index);
        Deck& deck = m_decks[index];
        deck.pMixStart = control(group, "crate_mix_start_position", kNone);
        deck.pMixEntry = control(group, "crate_mix_entry_position", kNone);
        deck.pBassSwap = control(group, "crate_bass_swap_position", kNone);
        deck.pMixEnd = control(group, "crate_mix_end_position", kNone);
        deck.pDownbeat = control(group, "crate_downbeat_position", kNone);
        deck.pCached = control(group, "crate_track_cached", 0.0);
    }
}

DeckDisplayControls::~DeckDisplayControls() = default;

DeckDisplayControls::Deck* DeckDisplayControls::deckOf(const QString& group) {
    for (int index = 0; index < kDecks; ++index) {
        if (group == deckGroup(index)) {
            return &m_decks[index];
        }
    }
    return nullptr;
}

double DeckDisplayControls::engineSamples(
        const QString& group, std::optional<double> trackMs) const {
    if (!trackMs || *trackMs < 0.0) {
        return kNone;
    }
    const TrackPointer pTrack = m_trackOn(group);
    if (!pTrack || !pTrack->getSampleRate().isValid()) {
        return kNone;
    }
    return mixxx::audio::FramePos(*trackMs * pTrack->getSampleRate().toDouble() / 1000.0)
            .toEngineSamplePos();
}

void DeckDisplayControls::showMix(const std::optional<LiveMix::Snapshot>& snapshot) {
    for (int index = 0; index < kDecks; ++index) {
        const QString group = deckGroup(index);
        std::optional<double> start;
        std::optional<double> entry;
        std::optional<double> swap;
        std::optional<double> end;
        if (snapshot && group == snapshot->outgoingGroup) {
            start = snapshot->startMs;
            swap = snapshot->bassSwapMs;
            end = snapshot->exitMs;
        } else if (snapshot && group == snapshot->incomingGroup) {
            entry = snapshot->entryMs;
            swap = snapshot->incomingBassSwapMs;
        }
        Deck& deck = m_decks[index];
        deck.pMixStart->set(engineSamples(group, start));
        deck.pMixEntry->set(engineSamples(group, entry));
        deck.pBassSwap->set(engineSamples(group, swap));
        deck.pMixEnd->set(engineSamples(group, end));
    }
}

void DeckDisplayControls::setDownbeat(
        const QString& group, std::optional<double> engineSamples) {
    if (Deck* const pDeck = deckOf(group)) {
        pDeck->pDownbeat->set(engineSamples.value_or(kNone));
    }
}

void DeckDisplayControls::setCached(const QString& group, bool cached) {
    if (Deck* const pDeck = deckOf(group)) {
        pDeck->pCached->set(cached ? 1.0 : 0.0);
    }
}

} // namespace crate
