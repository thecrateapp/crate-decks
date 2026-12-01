#pragma once

#include <QHash>
#include <QObject>
#include <QString>
#include <QStringList>
#include <functional>
#include <memory>

#include "track/track_decl.h"

class ControlProxy;
class PlayerInfo;

namespace crate {

/// Stems that are ready while their track is in a deck (plan ST6.PR1).
///
/// A main deck picks a track's sidecar when it loads the track
/// (openMainDeckSource()), so stems that finish while the track is in a deck
/// apply on its next load. A deck that is stopped does not wait for that: it
/// loads the track again by itself, and goes back to where it was. A playing
/// deck is never reloaded.
///
/// Main thread.
class StemReload : public QObject {
    Q_OBJECT
  public:
    struct Options {
        /// The decks' tracks. Required; not owned, and must outlive this.
        PlayerInfo* pPlayerInfo = nullptr;
        /// Loads the track into the deck, stopped. Required.
        std::function<void(const TrackPointer& pTrack, const QString& group)> load;
        /// The main decks. Defaults to [Channel1] to [ChannelN] with N from
        /// [App],num_decks.
        std::function<QStringList()> decks;
    };

    explicit StemReload(Options options, QObject* parent = nullptr);

  public slots:
    /// The sidecar at `sidecarPath` is in place (StemJobs::stemsReady()).
    void onStemsReady(const QString& sidecarPath);

  private:
    struct Reload {
        TrackPointer pTrack;
        /// Where the deck was, from 0 to 1.
        double position = 0;
        /// Watches `playposition` once the track is back.
        std::shared_ptr<ControlProxy> pPosition;
    };

    void onTrackChanged(const QString& group, TrackPointer pNewTrack, TrackPointer pOldTrack);
    /// Seeks the deck back where it was, and ends its reload.
    void seekBack(const QString& group);

    const Options m_options;
    /// Decks reloading their track.
    QHash<QString, Reload> m_reloading;
};

} // namespace crate
