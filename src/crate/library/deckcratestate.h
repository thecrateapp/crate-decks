#pragma once

#include <QObject>
#include <QPointer>
#include <QString>
#include <array>
#include <functional>
#include <optional>

#include "crate/analysis/mixprofile.h"
#include "crate/cache/audiocache.h"
#include "crate/ui/skin/deckdisplaycontrols.h"
#include "track/track_decl.h"

class PlayerInfo;

namespace crate::library {

/// What Crate knows of the track on each deck, for the deck's controls: the
/// grid beat on its profile's downbeat and whether its file is complete in
/// the audio cache. Local tracks have neither.
class DeckCrateState : public QObject {
    Q_OBJECT
  public:
    using ProfileDone = std::function<void(std::optional<analysis::MixProfile>)>;

    struct Options {
        /// The decks' tracks
        PlayerInfo* pPlayerInfo = nullptr;
        /// The Crate track whose cached file `location` is, if any
        std::function<std::optional<cache::TrackKey>(const QString& location)> trackOfFile;
        /// The cache has the track's complete file
        std::function<bool(const cache::TrackKey&)> isCached;
        /// Calls `done` with the track's mix profile, or none, now or later
        std::function<void(const cache::TrackKey&, ProfileDone done)> profileOf;
        /// Not owned: at quit CrateServers, and its controls, go before the
        /// decks unload their tracks
        QPointer<DeckDisplayControls> pControls;
    };

    explicit DeckCrateState(Options options, QObject* pParent = nullptr);
    ~DeckCrateState() override;

  public slots:
    /// A file came into the cache or left it.
    void cacheChanged();

  private:
    static constexpr int kDecks = 4;

    struct Deck {
        TrackPointer pTrack;
        std::optional<cache::TrackKey> key;
        std::optional<analysis::MixProfile> profile;
        /// Counts the deck's tracks, so a late profile is not taken
        quint64 serial = 0;
    };

    void take(const QString& group, const TrackPointer& pTrack);
    void showDownbeat(int index);
    void showCached(int index);

    const Options m_options;
    std::array<Deck, kDecks> m_decks;
};

} // namespace crate::library
