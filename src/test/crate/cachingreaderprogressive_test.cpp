#include <gtest/gtest.h>

#include <QTest>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <iostream>
#include <memory>
#include <vector>

#include "crate/cache/progressivedownload.h"
#include "crate/cache/progressiveregistry.h"
#include "engine/cachingreader/cachingreader.h"
#include "engine/engineworkerscheduler.h"
#include "sources/soundsourceffmpeg.h"
#include "test/crate/progressivetestfixture.h"
#include "test/mixxxtest.h"
#include "test/soundsourceproviderregistration.h"
#include "track/track.h"

// A deck's CachingReader over a track that is still downloading (F4b.PR2):
// the engine side runs on the test's thread, which also runs the download,
// and the reader's worker on its own thread, as in the application.
// TEST_GAP: the abort flag that CoreServices::finalize() raises at quit is
// one call (crate::cache::abortReaders()); SoundSourceCrateProgressiveTest
// tests what it does, but not the call, which needs the whole application.
// TEST_GAP: the analyzer thread's flag (AnalyzerThread::doRun()) is the
// same ReaderAbortScope over isStopping(); an analyzer is not started here.

namespace {

using crate::cache::ProgressiveDownload;
using crate::cache::ProgressiveRegistry;
using crate::test::ProgressiveTestServer;
using Clock = std::chrono::steady_clock;

constexpr qint64 kKiB = 1024;
constexpr qint64 kHead = 64 * kKiB;
constexpr qint64 kTail = 64 * kKiB;
/// The frames of one engine callback.
constexpr SINT kCallbackFrames = 1024;
/// What one engine callback may take with a deck's reader at most: it
/// never waits for the worker.
constexpr auto kCallbackBudget = std::chrono::milliseconds(5);
/// The budget of design §9 for a deck that lets go of a waiting read.
constexpr auto kWakeBudget = std::chrono::milliseconds(200);
constexpr int kWaitMs = ProgressiveTestServer::kWaitMs;

/// A deck's reader and what its engine buffer does with it in each audio
/// callback: hints and reads at the play position.
class Deck {
  public:
    Deck(const QString& group, UserSettingsPointer pConfig, EngineWorkerScheduler* pScheduler)
            : m_pScheduler(pScheduler),
              m_reader(group, std::move(pConfig), mixxx::audio::ChannelCount::stereo()),
              m_buffer(kCallbackFrames * 2) {
        m_reader.setScheduler(pScheduler);
        // On the worker's thread, as EngineBuffer gets them
        QObject::connect(
                &m_reader,
                &CachingReader::trackLoaded,
                &m_reader,
                [this](TrackPointer,
                        mixxx::audio::SampleRate,
                        mixxx::audio::ChannelCount,
                        mixxx::audio::FramePos frames) {
                    m_frames = static_cast<SINT>(frames.value());
                    m_loaded = true;
                },
                Qt::DirectConnection);
        QObject::connect(
                &m_reader,
                &CachingReader::trackLoadFailed,
                &m_reader,
                [this](const TrackPointer&, const QString&) { m_failed = true; },
                Qt::DirectConnection);
    }

    CachingReader& reader() {
        return m_reader;
    }

    void load(const QString& path) {
        m_loaded = false;
        m_failed = false;
        m_reader.newTrack(Track::newTemporary(path));
        m_pScheduler->runWorkers();
    }
    void eject() {
        m_loaded = false;
        m_reader.newTrack(TrackPointer());
        m_pScheduler->runWorkers();
    }
    /// Runs callbacks until the track is loaded.
    bool waitLoaded() {
        return QTest::qWaitFor(
                       [this] {
                           callback(0);
                           return m_loaded.load() || m_failed.load();
                       },
                       kWaitMs) &&
                m_loaded.load();
    }
    SINT frames() const {
        return m_frames.load();
    }

    /// One audio callback at `frame`: what the reader gives, and how long
    /// it took.
    CachingReader::ReadResult callback(SINT frame) {
        const auto started = Clock::now();
        m_reader.process();
        CachingReader::ReadResult result = CachingReader::ReadResult::UNAVAILABLE;
        if (m_loaded.load()) {
            HintVector hints;
            hints.append(Hint{frame, kCallbackFrames, Hint::Type::CurrentPosition});
            m_reader.hintAndMaybeWake(hints);
            result = m_reader.read(frame * 2,
                    kCallbackFrames * 2,
                    false,
                    m_buffer.data(),
                    mixxx::audio::ChannelCount::stereo());
        }
        m_slowest = std::max(m_slowest, Clock::now() - started);
        m_pScheduler->runWorkers();
        return result;
    }
    /// The longest callback so far.
    Clock::duration slowest() const {
        return m_slowest;
    }

  private:
    EngineWorkerScheduler* const m_pScheduler;
    CachingReader m_reader;
    std::vector<CSAMPLE> m_buffer;
    std::atomic<bool> m_loaded{false};
    std::atomic<bool> m_failed{false};
    std::atomic<SINT> m_frames{0};
    Clock::duration m_slowest{};
};

class CachingReaderProgressiveTest : public MixxxTest, public SoundSourceProviderRegistration {
  protected:
    void SetUp() override {
        // A test before may have quit an application (CoreServices)
        crate::cache::resetReadersAbortedForTest();
        m_scheduler.start(QThread::HighPriority);
    }
    void TearDown() override {
        ProgressiveRegistry::instance().remove(m_path);
        crate::cache::resetReadersAbortedForTest();
    }

    /// A FLAC whose head and tail are there, registered as the
    /// application's provider finds it.
    std::shared_ptr<ProgressiveDownload> startFlac() {
        const QString source = getTestFile(u".flac");
        auto pDownload = m_crate.start(source, QStringLiteral("deck.flac"), kHead, kTail);
        m_path = m_crate.targetPath(QStringLiteral("deck.flac"));
        ProgressiveRegistry::instance().add(m_path, pDownload);
        EXPECT_TRUE(m_crate.serveHeadAndTail(*pDownload, kHead, kTail));
        return pDownload;
    }

    /// Plays `deck` from `frame` until its reader waits for the download:
    /// the reads there stay unavailable.
    void playIntoTheGap(Deck* pDeck, SINT frame) {
        for (int i = 0; i < 50; ++i) {
            EXPECT_EQ(CachingReader::ReadResult::UNAVAILABLE, pDeck->callback(frame));
            QTest::qWait(2);
        }
    }

    ProgressiveTestServer m_crate;
    // Before the decks, which it must outlive
    EngineWorkerScheduler m_scheduler;
    QString m_path;
};

TEST_F(CachingReaderProgressiveTest, EngineGetsCacheMissNotBlock) {
    const auto pDownload = startFlac();
    Deck deck(QStringLiteral("[Channel1]"), config(), &m_scheduler);
    deck.load(m_path);
    ASSERT_TRUE(deck.waitLoaded());
    const SINT frame = deck.frames() * 3 / 4;

    playIntoTheGap(&deck, frame);
    EXPECT_LT(deck.slowest(), kCallbackBudget);

    // The bytes arrive: the same reads are there
    ASSERT_TRUE(m_crate.pumpUntil(
            [&] { return deck.callback(frame) == CachingReader::ReadResult::AVAILABLE; },
            32 * kKiB));
    std::cout << "Slowest engine callback: "
              << std::chrono::duration_cast<std::chrono::microseconds>(deck.slowest()).count()
              << " us" << std::endl;
    EXPECT_LT(deck.slowest(), kCallbackBudget);
}

TEST_F(CachingReaderProgressiveTest, OtherDeckUnaffectedWhileOneWaits) {
    const auto pDownload = startFlac();
    Deck waiting(QStringLiteral("[Channel1]"), config(), &m_scheduler);
    waiting.load(m_path);
    ASSERT_TRUE(waiting.waitLoaded());
    const SINT gap = waiting.frames() * 3 / 4;
    playIntoTheGap(&waiting, gap);

    // A whole file on the other deck loads and plays meanwhile
    Deck other(QStringLiteral("[Channel2]"), config(), &m_scheduler);
    other.load(getTestFile(u".flac"));
    ASSERT_TRUE(other.waitLoaded());
    EXPECT_TRUE(QTest::qWaitFor(
            [&] {
                waiting.callback(gap);
                return other.callback(other.frames() / 2) == CachingReader::ReadResult::AVAILABLE;
            },
            kWaitMs));
    EXPECT_EQ(CachingReader::ReadResult::UNAVAILABLE, waiting.callback(gap));
    EXPECT_LT(waiting.slowest(), kCallbackBudget);
    EXPECT_LT(other.slowest(), kCallbackBudget);
}

TEST_F(CachingReaderProgressiveTest, EjectDuringWaitFreesDeck) {
    const auto pDownload = startFlac();
    const long unread = pDownload.use_count();
    Deck deck(QStringLiteral("[Channel1]"), config(), &m_scheduler);
    deck.load(m_path);
    ASSERT_TRUE(deck.waitLoaded());
    playIntoTheGap(&deck, deck.frames() * 3 / 4);
    // The deck's source holds the download while it reads it
    ASSERT_GT(pDownload.use_count(), unread);

    const auto ejectedAt = Clock::now();
    deck.eject();
    ASSERT_TRUE(QTest::qWaitFor(
            [&] {
                deck.callback(0);
                return pDownload.use_count() == unread;
            },
            kWaitMs));
    const auto freed = std::chrono::duration_cast<std::chrono::milliseconds>(
            Clock::now() - ejectedAt);
    std::cout << "Eject freed the deck " << freed.count() << " ms after it" << std::endl;
    EXPECT_LE(freed, kWakeBudget);

    // The deck takes another track
    deck.load(getTestFile(u".flac"));
    EXPECT_TRUE(deck.waitLoaded());
}

TEST_F(CachingReaderProgressiveTest, AnotherTrackDuringWaitLoadsAtOnce) {
    const auto pDownload = startFlac();
    const long unread = pDownload.use_count();
    Deck deck(QStringLiteral("[Channel1]"), config(), &m_scheduler);
    deck.load(m_path);
    ASSERT_TRUE(deck.waitLoaded());
    playIntoTheGap(&deck, deck.frames() * 3 / 4);

    const auto loadedAt = Clock::now();
    deck.load(getTestFile(u".flac"));
    ASSERT_TRUE(deck.waitLoaded());
    const auto took =
            std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - loadedAt);
    std::cout << "Another track loaded " << took.count() << " ms after it was asked for"
              << std::endl;
    EXPECT_LE(took, kWakeBudget);
    EXPECT_EQ(unread, pDownload.use_count());
}

TEST_F(CachingReaderProgressiveTest, QuitDuringWaitReturnsWithinBudget) {
    const auto pDownload = startFlac();
    const long unread = pDownload.use_count();
    auto pDeck = std::make_unique<Deck>(QStringLiteral("[Channel1]"), config(), &m_scheduler);
    pDeck->load(m_path);
    ASSERT_TRUE(pDeck->waitLoaded());
    playIntoTheGap(pDeck.get(), pDeck->frames() * 3 / 4);

    // ~CachingReader(): CachingReaderWorker::quitWait()
    const auto quitAt = Clock::now();
    pDeck.reset();
    const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - quitAt);
    std::cout << "Quit stopped the waiting reader in " << took.count() << " ms" << std::endl;
    EXPECT_LE(took, kWakeBudget);
    EXPECT_EQ(unread, pDownload.use_count());
}

} // namespace
