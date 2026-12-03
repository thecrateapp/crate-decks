#pragma once

#include <QHash>
#include <QList>
#include <QObject>
#include <QSet>
#include <QSqlDatabase>
#include <QString>
#include <QUrl>
#include <memory>
#include <optional>
#include <vector>

#include "crate/client/cratecapabilities.h"
#include "crate/crateserverrows.h"
#include "crate/session/cratesession.h"
#include "preferences/usersettings.h"
#include "util/db/dbconnectionpool.h"

class EffectsManager;
class QNetworkAccessManager;

namespace crate {

class DeckDisplayControls;
class LiveMix;

class Client;
class CratePreferences;
class SecretStore;

namespace analysis {
class ProfileStore;
} // namespace analysis

namespace cache {
class AudioCache;
} // namespace cache

namespace playback {
class ProgressivePlayback;
} // namespace playback

namespace writeback {
class CrateCorrections;
class CrateCueSync;
class CrateLikes;
class CrateRatings;
class HistoryReporter;
class Outbox;
} // namespace writeback

/// The Crate servers of this installation, each with its Client and Session.
///
/// CoreServices creates it at start (`CRATE` builds); the interface reaches
/// it through instance(). A server added with addServer() lives in memory
/// until its session signs in; then its profile is saved in
/// `crateserver_servers` and restored at every start.
class CrateServers : public QObject {
    Q_OBJECT
  public:
    struct Dependencies {
        /// For the installation's device fingerprint.
        UserSettingsPointer pConfig;
        mixxx::DbConnectionPoolPtr pDbConnectionPool;
        /// Not owned. Without one, CrateServers makes its own.
        QNetworkAccessManager* pNetworkAccessManager = nullptr;
        /// Not owned. Without one, the OS keychain is used.
        SecretStore* pSecretStore = nullptr;
        /// The audio cache's directory; empty for the one of the
        /// preferences, or else cache::AudioCache::defaultDirectory().
        QString audioCacheDirectory;
        /// Not owned; optional. The decks' effects, whose mixing EQ Smart
        /// Mix's bass handoff needs (eqmap::isDefaultEqOn()).
        EffectsManager* pEffectsManager = nullptr;
    };

    explicit CrateServers(const Dependencies& dependencies, QObject* parent = nullptr);
    ~CrateServers() override;

    /// The instance CoreServices created, or nullptr.
    static CrateServers* instance();
    static void setInstance(CrateServers* pInstance);

    /// Creates the Crate tables, loads the saved servers and restores their
    /// sessions from the keychain.
    void start();

    QList<Session*> sessions() const;
    Session* session(const QString& serverId) const;
    Client* client(const QString& serverId) const;

    /// A new server at `origin`. Returns its session, to sign in with; the
    /// server is kept once it signs in. Returns nullptr for an address that
    /// parseServerAddress() rejects, such as plain HTTP on the internet.
    Session* addServer(const QUrl& origin, const QString& displayName);
    /// Signs out of the server, revoking its session, and forgets it.
    void removeServer(const QString& serverId);
    /// Keeps the last `GET /api/capabilities` answer of a saved server.
    void rememberCapabilities(const QString& serverId, const QByteArray& capabilitiesJson);
    /// That answer, or empty if there is none.
    QByteArray lastCapabilities(const QString& serverId) const;

    /// The decks' effects, or nullptr (Dependencies::pEffectsManager).
    EffectsManager* effectsManager() const {
        return m_dependencies.pEffectsManager;
    }

    /// The cache and analysis choices of the Crate preferences page.
    CratePreferences* preferences() const {
        return m_pPreferences.get();
    }

    /// The playback rules of the decks that read a track while it
    /// downloads (plan F4b.PR3), with their controls; created by start(),
    /// before the skin binds them. nullptr before.
    /// The Smart Mix transition the decks are on, which the skin shows; the
    /// library feature gives it its source. None before start().
    LiveMix* liveMix() const {
        return m_pLiveMix.get();
    }
    /// The decks' controls of the live mix display. None before start().
    DeckDisplayControls* deckControls() const {
        return m_pDeckControls.get();
    }
    playback::ProgressivePlayback* progressivePlayback() const {
        return m_pPlayback.get();
    }

    /// The audio cache of every server (design D4), created the first time
    /// it is asked for, in the preferences' directory and with their limit,
    /// which it follows.
    cache::AudioCache* audioCache();
    /// The audio cache if it was created; never creates it.
    cache::AudioCache* existingAudioCache() const {
        return m_pAudioCache.get();
    }
    /// The mix profiles of a server; nullptr for an unknown server. Created
    /// the first time they are asked for.
    analysis::ProfileStore* profileStore(const QString& serverId);

    /// What Decks writes back to the servers (plan F7). It starts sending
    /// once start() created the Crate tables. A server's entries go out
    /// while its session is signed in; signing in and the network coming
    /// back send whatever waits.
    writeback::Outbox* outbox() const {
        return m_pOutbox.get();
    }
    /// Reports the tracks on air to their servers. The library connects it to
    /// PlayerInfo.
    writeback::HistoryReporter* historyReporter() const {
        return m_pHistory.get();
    }
    /// The tracks the user likes on each server, and the likes Decks sends.
    writeback::CrateLikes* likes() const {
        return m_pLikes.get();
    }
    /// Sends the ratings of Crate tracks. The library connects it to
    /// TrackCollection::tracksChanged.
    writeback::CrateRatings* ratings() const {
        return m_pRatings.get();
    }
    /// The user's cues of Crate tracks, synced with the servers that
    /// announce the `cues` feature (plan F8.C-PR1). The library attaches the
    /// tracks it loads.
    writeback::CrateCueSync* cueSync() const {
        return m_pCueSync.get();
    }
    /// The user's BPM, grid and key corrections of Crate tracks (plan
    /// F8.C-PR2).
    writeback::CrateCorrections* corrections() const {
        return m_pCorrections.get();
    }
    /// Whether the saved server announces `feature` in its last
    /// capabilities.
    bool serverHas(const QString& serverId, DecksFeature feature) const;

    /// Whether the server answers (Diego, 2026-11-19, plan V3.PR3): what
    /// its last request learned (Client::answered()), Unknown until one
    /// finishes.
    Reachability reachability(const QString& serverId) const;
    /// Asks every signed-in server that is not being asked already for its
    /// capabilities (`GET /api/capabilities`, without the session): a light
    /// check that the preferences page runs when it opens, and CrateServers
    /// when the network changes. Its answer updates the server's features.
    void checkReachability();

    /// Whether a server with this origin is kept or being added.
    bool hasOrigin(const QUrl& origin) const;
    /// Whether the server is saved: signed in once and stored.
    bool isSaved(const QString& serverId) const;

  signals:
    void serversChanged();
    /// rememberCapabilities() kept a new answer of the saved server.
    void capabilitiesChanged(const QString& serverId);
    /// audioCache() created the cache.
    void audioCacheCreated();
    /// reachability() of the server changed.
    void reachabilityChanged(const QString& serverId);

  private:
    struct Server;
    Server* createServer(const ServerProfile& profile, bool saved);
    /// The outbox, started once the tables exist, and the history reporter.
    void createWriteback();
    bool save(Server* pServer);
    void setReachability(const QString& serverId, Reachability reachability);
    QSqlDatabase database() const;

    Dependencies m_dependencies;
    std::unique_ptr<QNetworkAccessManager> m_pOwnNetworkAccessManager;
    std::unique_ptr<SecretStore> m_pOwnSecretStore;
    std::vector<std::unique_ptr<Server>> m_servers;
    /// Removed servers, kept until their sign-out reached the server.
    std::vector<std::unique_ptr<Server>> m_retired;
    std::unique_ptr<CratePreferences> m_pPreferences;
    std::unique_ptr<playback::ProgressivePlayback> m_pPlayback;
    std::unique_ptr<LiveMix> m_pLiveMix;
    std::unique_ptr<DeckDisplayControls> m_pDeckControls;
    std::unique_ptr<cache::AudioCache> m_pAudioCache;
    std::unique_ptr<writeback::Outbox> m_pOutbox;
    std::unique_ptr<writeback::HistoryReporter> m_pHistory;
    std::unique_ptr<writeback::CrateLikes> m_pLikes;
    std::unique_ptr<writeback::CrateRatings> m_pRatings;
    std::unique_ptr<writeback::CrateCueSync> m_pCueSync;
    std::unique_ptr<writeback::CrateCorrections> m_pCorrections;
    /// The last capabilities of each server, as serverHas() read them.
    mutable QHash<QString, std::optional<Capabilities>> m_features;
    QHash<QString, Reachability> m_reachability;
    /// The servers that checkReachability() is asking.
    QSet<QString> m_checking;
};

} // namespace crate
