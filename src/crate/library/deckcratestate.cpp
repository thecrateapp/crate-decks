#include "crate/library/deckcratestate.h"

#include <QPointer>

#include "crate/grid/barlines.h"
#include "crate/ui/skin/deckdisplaycontrols.h"
#include "mixer/playerinfo.h"
#include "moc_deckcratestate.cpp"
#include "track/track.h"

namespace crate::library {

namespace {

QString deckGroup(int index) {
    return QStringLiteral("[Channel%1]").arg(index + 1);
}

} // namespace

DeckCrateState::DeckCrateState(Options options, QObject* pParent)
        : QObject(pParent),
          m_options(std::move(options)) {
    connect(m_options.pPlayerInfo,
            &PlayerInfo::trackChanged,
            this,
            [this](const QString& group, const TrackPointer& pNewTrack, const TrackPointer&) {
                take(group, pNewTrack);
            });
    for (int index = 0; index < kDecks; ++index) {
        take(deckGroup(index), m_options.pPlayerInfo->getTrackInfo(deckGroup(index)));
    }
}

DeckCrateState::~DeckCrateState() = default;

void DeckCrateState::take(const QString& group, const TrackPointer& pTrack) {
    int index = 0;
    while (index < kDecks && deckGroup(index) != group) {
        ++index;
    }
    if (index == kDecks) {
        return;
    }
    Deck& deck = m_decks[index];
    if (deck.pTrack) {
        disconnect(deck.pTrack.get(), nullptr, this, nullptr);
    }
    const quint64 serial = ++deck.serial;
    deck.pTrack = pTrack;
    deck.profile.reset();
    deck.key = pTrack && m_options.trackOfFile
            ? m_options.trackOfFile(pTrack->getLocation())
            : std::nullopt;
    if (pTrack) {
        // The grid may change under the profile's downbeat: an analysis or
        // the DJ's own edit
        connect(pTrack.get(), &Track::beatsUpdated, this, [this, index] {
            showDownbeat(index);
        });
    }
    showDownbeat(index);
    showCached(index);
    if (!deck.key || !m_options.profileOf) {
        return;
    }
    m_options.profileOf(*deck.key,
            [pSelf = QPointer<DeckCrateState>(this), index, serial](
                    std::optional<analysis::MixProfile> profile) {
                if (!pSelf || pSelf->m_decks[index].serial != serial) {
                    return;
                }
                pSelf->m_decks[index].profile = std::move(profile);
                pSelf->showDownbeat(index);
            });
}

void DeckCrateState::showDownbeat(int index) {
    const Deck& deck = m_decks[index];
    std::optional<double> position;
    if (deck.pTrack && deck.profile) {
        position = grid::downbeatSamplePosition(*deck.profile, deck.pTrack->getBeats());
    }
    if (m_options.pControls) {
        m_options.pControls->setDownbeat(deckGroup(index), position);
    }
}

void DeckCrateState::showCached(int index) {
    const Deck& deck = m_decks[index];
    if (m_options.pControls) {
        m_options.pControls->setCached(deckGroup(index),
                deck.key && m_options.isCached && m_options.isCached(*deck.key));
    }
}

void DeckCrateState::cacheChanged() {
    for (int index = 0; index < kDecks; ++index) {
        showCached(index);
    }
}

} // namespace crate::library
