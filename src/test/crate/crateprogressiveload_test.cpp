// CrateLoadCoordinator's progressive loads (plan F4b.PR3): a track that plays
// while it downloads loads once its head, tail and first seconds are there,
// stays registered while a deck has it, and its analysis, tags and cover wait
// for the whole file.

#include <gtest/gtest.h>

#include <QFileInfo>
#include <QMutex>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QtEndian>
#include <atomic>
#include <memory>

#include "control/controlobject.h"
#include "control/controlproxy.h"
#include "control/controlpushbutton.h"
#include "crate/cache/audiocache.h"
#include "crate/cache/progressivedownload.h"
#include "crate/cache/progressiveregistry.h"
#include "crate/client/crateclient.h"
#include "crate/library/crateloadcoordinator.h"
#include "crate/playback/progressiveplayback.h"
#include "mixer/playerinfo.h"
#include "test/crate/fakecratenetwork.h"
#include "test/crate/fakestreamserver.h"
#include "test/mixxxtest.h"
#include "track/track.h"

namespace {

using crate::cache::AudioCache;
using crate::cache::ProgressiveDownload;
using crate::cache::ProgressiveRegistry;
using crate::library::CrateLoadCoordinator;
using crate::library::CrateTrackRef;
using crate::library::CrateTrackTags;
using crate::test::FakeNetworkAccessManager;
using crate::test::FakeScheduler;
using crate::test::FakeTokenSource;
using crate::test::StreamServer;

const QString kServer = QStringLiteral("srv-1");
const QString kUid = QStringLiteral("0f6b3d9e-5a1c-4e2b-8d7f-1a2b3c4d5e61");
const QString kDeck1 = QStringLiteral("[Channel1]");
const QString kDeck2 = QStringLiteral("[Channel2]");
constexpr int kWaitMs = 5000;
constexpr qint64 kHead = 4096;
constexpr qint64 kTail = 4096;
/// A FLAC of 100 s: "fLaC", one metadata block of 20,000 bytes (its cover),
/// then 1,000,000 bytes of frames, 10,000 a second.
constexpr qint64 kMetadata = 20'000;
constexpr qint64 kAudioStart = 4 + 4 + kMetadata;
constexpr qint64 kAudioBytes = 1'000'000;
constexpr qint64 kDurationMs = 100'000;
constexpr qint64 kBytesPerSecond = kAudioBytes * 1000 / kDurationMs;

QByteArray fakeFlac() {
    QByteArray bytes("fLaC");
    // The last metadata block, of kMetadata bytes
    bytes.append(static_cast<char>(0x80 | 6));
    bytes.append(static_cast<char>((kMetadata >> 16) & 0xff));
    bytes.append(static_cast<char>((kMetadata >> 8) & 0xff));
    bytes.append(static_cast<char>(kMetadata & 0xff));
    bytes.append(QByteArray(kMetadata, 'c'));
    for (qint64 i = 0; i < kAudioBytes; ++i) {
        bytes.append(static_cast<char>(i % 251));
    }
    return bytes;
}

class FakeStorageInfo : public crate::cache::StorageInfo {
  public:
    qint64 bytesAvailable(const QString&) const override {
        return 100 * AudioCache::kGiB;
    }
};

struct Load {
    QString location;
    QString group;
    bool play = false;
    TrackPointer pTrack;
};

class CrateProgressiveLoadTest : public MixxxTest {
  protected:
    CrateProgressiveLoadTest()
            : m_play1(ConfigKey(kDeck1, QStringLiteral("play"))),
              m_play2(ConfigKey(kDeck2, QStringLiteral("play"))),
              // The guard's hook, which each deck's engine buffer creates
              m_playInhibit1(ConfigKey(kDeck1, QStringLiteral("crate_play_inhibit"))),
              m_playInhibit2(ConfigKey(kDeck2, QStringLiteral("crate_play_inhibit"))),
              m_playHeld1(ConfigKey(kDeck1, QStringLiteral("crate_play_held")), false),
              m_playHeld2(ConfigKey(kDeck2, QStringLiteral("crate_play_held")), false),
              m_duration1(ConfigKey(kDeck1, QStringLiteral("duration"))),
              m_position1(ConfigKey(kDeck1, QStringLiteral("playposition"))),
              // What PlayerInfo reads
              m_crossfader(ConfigKey(QStringLiteral("[Master]"), QStringLiteral("crossfader"))),
              m_numDecks(ConfigKey(QStringLiteral("[App]"), QStringLiteral("num_decks"))),
              m_numSamplers(ConfigKey(QStringLiteral("[App]"), QStringLiteral("num_samplers"))),
              m_numPreviewDecks(
                      ConfigKey(QStringLiteral("[App]"), QStringLiteral("num_preview_decks"))),
              m_server(&m_network, fakeFlac(), QByteArrayLiteral("\"e1\"")) {
        m_play1.setButtonMode(mixxx::control::ButtonMode::Toggle);
        // Deck 1's engine buffer refuses play while the guard holds it, as
        // EngineBuffer::updateIndicatorsAndModifyPlay() does
        // (ProgressiveGuardEngineTest runs the real one)
        m_play1.connectValueChangeRequest(
                &m_play1,
                [this](double value) {
                    if (value > 0.0 && m_play1.get() <= 0.0 && m_playInhibit1.get() > 0.0) {
                        m_playHeld1.set(1.0);
                        return;
                    }
                    m_play1.setAndConfirm(value);
                },
                Qt::DirectConnection);
    }

    void SetUp() override {
        ASSERT_TRUE(m_dir.isValid());
        PlayerInfo::create();
        crate::ClientOptions options;
        options.deviceFingerprint = QStringLiteral("install-1");
        options.schedule = m_scheduler.function();
        options.random = [] { return 0.5; };
        m_pClient = std::make_unique<crate::Client>(
                QUrl(QStringLiteral("https://crate.test")), &m_network, options);
        m_pClient->setTokenSource(&m_tokens);

        AudioCache::Options cacheOptions;
        cacheOptions.directory = m_dir.path();
        cacheOptions.clientFor = [this](const QString& serverId) {
            return serverId == kServer ? m_pClient.get() : nullptr;
        };
        cacheOptions.pStorageInfo = std::make_shared<FakeStorageInfo>();
        cacheOptions.progressiveHeadBytes = kHead;
        cacheOptions.progressiveTailBytes = kTail;
        cacheOptions.progressiveNearBytes = 1024;
        m_pCache = std::make_unique<AudioCache>(std::move(cacheOptions));
        ASSERT_TRUE(QTest::qWaitFor([this] { return m_pCache->isLoaded(); }, kWaitMs));

        m_pPlayback = std::make_unique<crate::playback::ProgressivePlayback>([] { return 10; });
        makeCoordinator(true);
    }

    void TearDown() override {
        m_pPlayValues.reset();
        m_pCoordinator.reset();
        m_pPlayback.reset();
        m_pCache.reset();
        PlayerInfo::destroy();
    }

    void makeCoordinator(bool progressive) {
        m_pCoordinator.reset();
        CrateLoadCoordinator::Options options;
        options.pCache = m_pCache.get();
        options.pConfig = config();
        // A library track, with an id for the analysis
        options.trackOfFile = [](const QString& path) {
            return Track::newDummy(path, TrackId(QVariant(1)));
        };
        options.readCover = [this](const TrackPointer& pTrack) {
            const QMutexLocker locker(&m_mutex);
            m_covers.append(pTrack->getLocation());
        };
        options.pPlayerInfo = &PlayerInfo::instance();
        options.progressivePlayback = [progressive] {
            return progressive;
        };
        options.secondsAhead = [] {
            return 10;
        };
        options.pPlayback = m_pPlayback.get();
        options.analyzeTrack = [this](const TrackPointer& pTrack) {
            m_analyses.append(pTrack->getLocation());
        };
        m_pCoordinator = std::make_unique<CrateLoadCoordinator>(std::move(options));
        QObject::connect(m_pCoordinator.get(),
                &CrateLoadCoordinator::loadTrackToPlayer,
                m_pCoordinator.get(),
                [this](const TrackPointer& pTrack, const QString& group, bool play) {
                    m_loads.append({pTrack->getLocation(), group, play, pTrack});
                });
    }

    CrateTrackRef track(const QString& format = QStringLiteral("flac")) const {
        CrateTrackRef ref;
        ref.serverId = kServer;
        ref.entityUid = kUid;
        ref.hints.format = format;
        ref.hints.byteLength = m_server.content.size();
        return ref;
    }
    static CrateTrackTags tags() {
        CrateTrackTags crateTags;
        crateTags.title = QStringLiteral("Northbound Static");
        crateTags.artist = QStringLiteral("Kessler & Moor");
        crateTags.durationMs = kDurationMs;
        return crateTags;
    }
    QString pathOf(const QString& suffix = QStringLiteral("flac")) const {
        return m_dir.filePath(kServer + QLatin1Char('/') + kUid.left(2) + QLatin1Char('/') + kUid +
                QLatin1Char('.') + suffix);
    }

    /// Sends what `serves` accepts of the open requests, `bytes` at a time,
    /// until `done`.
    bool serveUntil(const std::function<bool()>& done,
            const std::function<bool(qint64 start, qint64 end)>& serves = nullptr,
            qint64 bytes = 2048) {
        return QTest::qWaitFor(
                [&] {
                    m_server.watch();
                    m_server.pump(bytes, serves);
                    return done();
                },
                kWaitMs);
    }

    /// The download of the deck's track, once it started.
    std::shared_ptr<ProgressiveDownload> download() const {
        return ProgressiveRegistry::instance().find(pathOf());
    }

    /// Sends the head and the tail, and the audio up to `seconds`.
    void serveUpTo(double seconds) {
        const qint64 end = kAudioStart + static_cast<qint64>(seconds * kBytesPerSecond);
        const qint64 size = m_server.content.size();
        ASSERT_TRUE(serveUntil(
                [&] {
                    const auto pDownload = download();
                    return pDownload && pDownload->contains(0, end) &&
                            pDownload->contains(size - kTail, kTail);
                },
                [end, size](qint64 start, qint64 requestEnd) {
                    Q_UNUSED(requestEnd);
                    return start < end || start >= size - kTail;
                }));
    }

    /// From now on, every value deck 1's play takes, as its engine could
    /// read it.
    void recordPlay() {
        m_pPlayValues = std::make_unique<ControlProxy>(kDeck1, QStringLiteral("play"));
        m_pPlayValues->connectValueChanged(
                m_pPlayValues.get(),
                [this](double value) { m_playValues.append(value); },
                Qt::DirectConnection);
    }

    /// The deck takes the track it was sent, as BaseTrackPlayer tells
    /// PlayerInfo once the engine loaded it.
    void deckLoads(const Load& load) {
        m_duration1.set(static_cast<double>(kDurationMs) / 1000);
        PlayerInfo::instance().setTrackInfo(load.group, load.pTrack);
    }

    QTemporaryDir m_dir;
    FakeNetworkAccessManager m_network;
    FakeScheduler m_scheduler;
    FakeTokenSource m_tokens;
    std::unique_ptr<crate::Client> m_pClient;
    ControlPushButton m_play1;
    ControlPushButton m_play2;
    ControlObject m_playInhibit1;
    ControlObject m_playInhibit2;
    ControlObject m_playHeld1;
    ControlObject m_playHeld2;
    ControlObject m_duration1;
    ControlObject m_position1;
    ControlObject m_crossfader;
    ControlObject m_numDecks;
    ControlObject m_numSamplers;
    ControlObject m_numPreviewDecks;
    StreamServer m_server;
    std::unique_ptr<AudioCache> m_pCache;
    std::unique_ptr<crate::playback::ProgressivePlayback> m_pPlayback;
    std::unique_ptr<CrateLoadCoordinator> m_pCoordinator;
    QList<Load> m_loads;
    std::unique_ptr<ControlProxy> m_pPlayValues;
    QList<double> m_playValues;
    QMutex m_mutex;
    QStringList m_covers;
    QStringList m_analyses;
};

TEST_F(CrateProgressiveLoadTest, LoadsOnceTheFirstSecondsAreThere) {
    m_pCoordinator->requestLoad(track(), kDeck1, false, tags());
    ASSERT_TRUE(QTest::qWaitFor([this] { return download() != nullptr; }, kWaitMs));
    EXPECT_TRUE(m_pCoordinator->isLoadPending(kDeck1));
    EXPECT_TRUE(ProgressiveRegistry::instance().isDownloading(pathOf()));

    // The head, the tail and 6 s: not yet
    serveUpTo(6);
    QTest::qWait(50);
    EXPECT_TRUE(m_loads.isEmpty());

    // 10 s of its audio, after its 20 kB of metadata
    serveUpTo(10.5);
    ASSERT_TRUE(QTest::qWaitFor([this] { return !m_loads.isEmpty(); }, kWaitMs));
    ASSERT_EQ(1, m_loads.size());
    EXPECT_EQ(pathOf(), m_loads[0].location);
    EXPECT_EQ(kDeck1, m_loads[0].group);
    EXPECT_NE(ProgressiveDownload::State::Complete, download()->state());
    // Crate's tags until the file can be read
    EXPECT_EQ(QStringLiteral("Northbound Static"), m_loads[0].pTrack->getTitle());
    EXPECT_EQ(QStringLiteral("Kessler & Moor"), m_loads[0].pTrack->getArtist());
    EXPECT_TRUE(m_pCoordinator->isReadWhileDownloading(pathOf()));
}

TEST_F(CrateProgressiveLoadTest, DeckGetsThePlaybackRulesAndUnloadLetsGo) {
    m_pCoordinator->requestLoad(track(), kDeck1, false, tags());
    ASSERT_TRUE(QTest::qWaitFor([this] { return download() != nullptr; }, kWaitMs));
    serveUpTo(11);
    ASSERT_TRUE(QTest::qWaitFor([this] { return !m_loads.isEmpty(); }, kWaitMs));
    std::weak_ptr<ProgressiveDownload> pWeak = download();

    deckLoads(m_loads[0]);
    crate::playback::ProgressiveGuard* pGuard = m_pPlayback->guard(kDeck1);
    EXPECT_TRUE(pGuard->isAttached());
    pGuard->update();
    EXPECT_GE(pGuard->secondsAhead(), 11.0);
    // Exactly what is downloaded without a gap from the start: a slow
    // runner gets bigger chunks past the 11 s, so no fixed upper bound
    {
        // Scoped: holding the download would keep it alive after the eject
        const auto pDownload = download();
        ASSERT_NE(nullptr, pDownload);
        const auto gap =
                pDownload->downloadedRanges().firstGapAfter(0, pDownload->byteLength());
        const qint64 contiguousEnd = gap ? gap->start : pDownload->byteLength();
        const double downloadedSeconds =
                static_cast<double>(contiguousEnd - kAudioStart) / kBytesPerSecond;
        // Never more than is there; the download may have grown since the
        // guard measured it
        EXPECT_LE(pGuard->secondsAhead(), downloadedSeconds + 0.05);
    }

    // Ejected: unregistered, and the download lets go
    PlayerInfo::instance().setTrackInfo(kDeck1, TrackPointer());
    EXPECT_FALSE(pGuard->isAttached());
    EXPECT_FALSE(m_pCoordinator->isReadWhileDownloading(pathOf()));
    EXPECT_EQ(nullptr, ProgressiveRegistry::instance().find(pathOf()));
    EXPECT_TRUE(QTest::qWaitFor([&] { return pWeak.expired(); }, kWaitMs));
    // Its file waits as a part file, to resume
    EXPECT_TRUE(QTest::qWaitFor([this] { return !QFileInfo::exists(pathOf()); }, kWaitMs));
}

TEST_F(CrateProgressiveLoadTest, AnotherTrackLetsGoOfAWaitingLoad) {
    m_pCoordinator->requestLoad(track(), kDeck1, false, tags());
    ASSERT_TRUE(QTest::qWaitFor([this] { return download() != nullptr; }, kWaitMs));
    serveUpTo(3);
    std::weak_ptr<ProgressiveDownload> pWeak = download();

    // The DJ picks an MP3 for the deck: whole, as before
    CrateTrackRef other = track(QStringLiteral("mp3"));
    other.entityUid = QStringLiteral("1a2b3c4d-5a1c-4e2b-8d7f-1a2b3c4d5e62");
    m_pCoordinator->requestLoad(other, kDeck1, false, tags());
    EXPECT_FALSE(m_pCoordinator->isReadWhileDownloading(pathOf()));
    EXPECT_EQ(nullptr, ProgressiveRegistry::instance().find(pathOf()));
    EXPECT_TRUE(QTest::qWaitFor([&] { return pWeak.expired(); }, kWaitMs));
    EXPECT_FALSE(ProgressiveRegistry::instance().isDownloading(m_dir.filePath(kServer +
            QLatin1Char('/') + other.entityUid.left(2) + QLatin1Char('/') + other.entityUid +
            QStringLiteral(".mp3"))));
}

TEST_F(CrateProgressiveLoadTest, PreferenceOffDownloadsWholeAsBefore) {
    makeCoordinator(false);
    m_pCoordinator->requestLoad(track(), kDeck1, false, tags());
    ASSERT_TRUE(serveUntil([this] { return !m_loads.isEmpty(); }, nullptr, 64 * 1024));
    EXPECT_EQ(pathOf(), m_loads[0].location);
    // It loaded once the whole file was there, never registered
    EXPECT_TRUE(m_pCache->cachedPath(kServer, kUid).has_value());
    EXPECT_FALSE(m_pCoordinator->isReadWhileDownloading(pathOf()));
    EXPECT_EQ(nullptr, ProgressiveRegistry::instance().find(pathOf()));
}

TEST_F(CrateProgressiveLoadTest, Mp3DownloadsWhole) {
    m_pCoordinator->requestLoad(track(QStringLiteral("mp3")), kDeck1, false, tags());
    ASSERT_TRUE(serveUntil([this] { return !m_loads.isEmpty(); }, nullptr, 64 * 1024));
    EXPECT_EQ(pathOf(QStringLiteral("mp3")), m_loads[0].location);
    EXPECT_TRUE(m_pCache->cachedPath(kServer, kUid).has_value());
    EXPECT_FALSE(m_pCoordinator->isReadWhileDownloading(pathOf(QStringLiteral("mp3"))));
}

// Decisions 4 and 5 of F4b.PR3: upstream's analysis and the file's cover
// wait for the whole file.
TEST_F(CrateProgressiveLoadTest, CoverAndAnalysisWaitForTheWholeFile) {
    m_pCoordinator->requestLoad(track(), kDeck1, false, tags());
    ASSERT_TRUE(QTest::qWaitFor([this] { return download() != nullptr; }, kWaitMs));
    serveUpTo(11);
    ASSERT_TRUE(QTest::qWaitFor([this] { return !m_loads.isEmpty(); }, kWaitMs));
    deckLoads(m_loads[0]);
    QTest::qWait(100);
    {
        const QMutexLocker locker(&m_mutex);
        EXPECT_TRUE(m_covers.isEmpty());
    }
    EXPECT_TRUE(m_analyses.isEmpty());

    const std::shared_ptr<ProgressiveDownload> pDownload = download();
    ASSERT_TRUE(serveUntil(
            [&] { return pDownload->state() == ProgressiveDownload::State::Complete; },
            nullptr,
            64 * 1024));
    EXPECT_EQ(QStringList{pathOf()}, m_analyses);
    EXPECT_TRUE(QTest::qWaitFor(
            [this] {
                const QMutexLocker locker(&m_mutex);
                return m_covers == QStringList{pathOf()};
            },
            kWaitMs));
    // Whole: a file as any other, not registered, and the deck has no rules
    EXPECT_FALSE(m_pCoordinator->isReadWhileDownloading(pathOf()));
    EXPECT_FALSE(ProgressiveRegistry::instance().isDownloading(pathOf()));
    EXPECT_FALSE(m_pPlayback->guard(kDeck1)->isAttached());
}

// Decision 3 of F4b.PR3: the file changes on the server while a deck reads
// it; the deck loads the track again.
TEST_F(CrateProgressiveLoadTest, ReloadsTheDeckWhenTheFileChanges) {
    m_pCoordinator->requestLoad(track(), kDeck1, false, tags());
    ASSERT_TRUE(QTest::qWaitFor([this] { return download() != nullptr; }, kWaitMs));
    serveUpTo(11);
    ASSERT_TRUE(QTest::qWaitFor([this] { return !m_loads.isEmpty(); }, kWaitMs));
    deckLoads(m_loads[0]);
    const std::shared_ptr<ProgressiveDownload> pDownload = download();
    const quint64 generation = pDownload->generation();

    // The next answer brings another file
    m_server.etag = QByteArrayLiteral("\"e2\"");
    QByteArray changed = fakeFlac();
    changed[kAudioStart] = 'X';
    m_server.content = changed;
    // A hot cue far ahead: a request of its own, which brings the new file
    m_position1.set(0.6);
    m_pPlayback->guard(kDeck1)->update();
    ASSERT_TRUE(serveUntil([&] { return pDownload->generation() != generation; }));
    EXPECT_TRUE(m_pCoordinator->isLoadPending(kDeck1));
    EXPECT_FALSE(m_pPlayback->guard(kDeck1)->isAttached());

    // Its first seconds again: loaded again into the deck
    ASSERT_TRUE(serveUntil([this] { return m_loads.size() >= 2; }, nullptr, 16 * 1024));
    EXPECT_EQ(2, m_loads.size());
    EXPECT_EQ(kDeck1, m_loads[1].group);
    EXPECT_EQ(pathOf(), m_loads[1].location);
    EXPECT_FALSE(m_loads[1].play);
}

TEST_F(CrateProgressiveLoadTest, SecondDeckSharesTheDownload) {
    m_pCoordinator->requestLoad(track(), kDeck1, false, tags());
    ASSERT_TRUE(QTest::qWaitFor([this] { return download() != nullptr; }, kWaitMs));
    serveUpTo(11);
    ASSERT_TRUE(QTest::qWaitFor([this] { return !m_loads.isEmpty(); }, kWaitMs));
    deckLoads(m_loads[0]);

    m_pCoordinator->requestLoad(track(), kDeck2, false, tags());
    ASSERT_TRUE(QTest::qWaitFor([this] { return m_loads.size() == 2; }, kWaitMs));
    EXPECT_EQ(kDeck2, m_loads[1].group);
    PlayerInfo::instance().setTrackInfo(kDeck2, m_loads[1].pTrack);

    // One deck lets go: the other still reads it
    PlayerInfo::instance().setTrackInfo(kDeck1, TrackPointer());
    EXPECT_TRUE(m_pCoordinator->isReadWhileDownloading(pathOf()));
    EXPECT_TRUE(ProgressiveRegistry::instance().isDownloading(pathOf()));
    PlayerInfo::instance().setTrackInfo(kDeck2, TrackPointer());
    EXPECT_FALSE(m_pCoordinator->isReadWhileDownloading(pathOf()));
}

// Load and play (LoadSelectedTrackAndPlay, "Load and play", controllers) of a
// track that plays while it downloads: the deck loads it paused and play is
// pressed once its guard holds the deck, so the press goes through the
// engine's hook and the confirmation like any other.
TEST_F(CrateProgressiveLoadTest, LoadAndPlayBelowTheRuleAsksBeforeItPlays) {
    // The guard needs 30 s ahead; the track loads at its first 10
    m_pPlayback = std::make_unique<crate::playback::ProgressivePlayback>([] { return 30; });
    makeCoordinator(true);
    QSignalSpy confirmations(
            m_pPlayback.get(), &crate::playback::ProgressivePlayback::confirmationNeeded);
    recordPlay();
    m_pCoordinator->requestLoad(track(), kDeck1, true, tags());
    ASSERT_TRUE(QTest::qWaitFor([this] { return download() != nullptr; }, kWaitMs));
    serveUpTo(11);
    ASSERT_TRUE(QTest::qWaitFor([this] { return !m_loads.isEmpty(); }, kWaitMs));
    // Loaded paused: the engine never starts it before the guard holds it
    EXPECT_FALSE(m_loads[0].play);

    deckLoads(m_loads[0]);
    EXPECT_TRUE(m_pPlayback->guard(kDeck1)->isBuffering());
    EXPECT_EQ(0.0, m_play1.get());
    EXPECT_FALSE(m_playValues.contains(1.0));
    EXPECT_EQ(1, confirmations.size());

    // "Play anyway"
    m_pPlayback->guard(kDeck1)->confirmPlay();
    EXPECT_EQ(1.0, m_play1.get());
    EXPECT_EQ(1, confirmations.size());
}

TEST_F(CrateProgressiveLoadTest, LoadAndPlayAboveTheRulePlaysOnceLoaded) {
    QSignalSpy confirmations(
            m_pPlayback.get(), &crate::playback::ProgressivePlayback::confirmationNeeded);
    m_pCoordinator->requestLoad(track(), kDeck1, true, tags());
    ASSERT_TRUE(QTest::qWaitFor([this] { return download() != nullptr; }, kWaitMs));
    serveUpTo(11);
    ASSERT_TRUE(QTest::qWaitFor([this] { return !m_loads.isEmpty(); }, kWaitMs));
    EXPECT_FALSE(m_loads[0].play);
    EXPECT_EQ(0.0, m_play1.get());

    deckLoads(m_loads[0]);
    EXPECT_FALSE(m_pPlayback->guard(kDeck1)->isBuffering());
    EXPECT_EQ(1.0, m_play1.get());
    EXPECT_EQ(0, confirmations.size());

    // Only that load: the deck taking the track again later is not pressed
    m_play1.set(0.0);
    PlayerInfo::instance().setTrackInfo(kDeck1, TrackPointer());
    deckLoads(m_loads[0]);
    EXPECT_EQ(0.0, m_play1.get());
}

TEST_F(CrateProgressiveLoadTest, LoadWithoutPlayIsNotPressed) {
    m_pCoordinator->requestLoad(track(), kDeck1, false, tags());
    ASSERT_TRUE(QTest::qWaitFor([this] { return download() != nullptr; }, kWaitMs));
    serveUpTo(11);
    ASSERT_TRUE(QTest::qWaitFor([this] { return !m_loads.isEmpty(); }, kWaitMs));
    deckLoads(m_loads[0]);
    EXPECT_EQ(0.0, m_play1.get());
}

TEST_F(CrateProgressiveLoadTest, WholeLoadAndPlayIsUnchanged) {
    // Downloaded whole (preference off, as an MP3): the deck loads it
    // playing, as before
    makeCoordinator(false);
    m_pCoordinator->requestLoad(track(), kDeck1, true, tags());
    ASSERT_TRUE(serveUntil([this] { return !m_loads.isEmpty(); }, nullptr, 64 * 1024));
    EXPECT_TRUE(m_loads[0].play);
    deckLoads(m_loads[0]);
    // The engine plays it; the coordinator presses nothing
    EXPECT_EQ(0.0, m_play1.get());
}

TEST_F(CrateProgressiveLoadTest, PlayIsForTheTrackThatWasSent) {
    // A load and play the deck never takes: another track it gets is not
    // pressed
    m_pCoordinator->requestLoad(track(), kDeck1, true, tags());
    ASSERT_TRUE(QTest::qWaitFor([this] { return download() != nullptr; }, kWaitMs));
    serveUpTo(11);
    ASSERT_TRUE(QTest::qWaitFor([this] { return !m_loads.isEmpty(); }, kWaitMs));
    PlayerInfo::instance().setTrackInfo(
            kDeck1, Track::newDummy(m_dir.filePath(QStringLiteral("other.flac")), TrackId()));
    EXPECT_EQ(0.0, m_play1.get());
    // Nor the track itself, when it arrives after that
    deckLoads(m_loads[0]);
    EXPECT_EQ(0.0, m_play1.get());
}

} // namespace
