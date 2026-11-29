#include "crate/sources/soundsourcecrateprogressive.h"

#include <gtest/gtest.h>

#include <QMutex>
#include <QMutexLocker>
#include <QTest>
#include <QUrl>
#include <atomic>
#include <chrono>
#include <iostream>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

#include "crate/cache/progressivedownload.h"
#include "crate/cache/progressiveregistry.h"
#include "sources/soundsourceproxy.h"
#include "test/crate/progressivetestfixture.h"
#include "test/mixxxtest.h"
#include "test/soundsourceproviderregistration.h"
#include "track/track.h"

// TEST_GAP: MP3 is not read while it downloads (F0 Q17: the FFmpeg source
// cannot decode MP3 with FFmpeg 9, whole files included); only that the
// provider does not claim it is tested.
// The playback rules over the reads (10 s ahead, 1.2x, BUFFERING) are in
// progressiveguard_test.cpp.

namespace {

using crate::cache::ProgressiveDownload;
using crate::cache::ProgressiveRegistry;
using crate::sources::SoundSourceCrateProgressive;
using crate::sources::SoundSourceProviderCrateProgressive;
using crate::test::decodeWholeFile;
using crate::test::ProgressiveTestServer;
using crate::test::ReaderThread;
using crate::test::readFrames;
using OpenMode = mixxx::AudioSource::OpenMode;
using OpenResult = mixxx::AudioSource::OpenResult;

constexpr qint64 kKiB = 1024;
/// What opens each format with the download stopped (F0 Q17): a FLAC with
/// its cover in the first 64 KiB, the others in the first 16 KiB.
constexpr qint64 kFlacHead = 64 * kKiB;
constexpr qint64 kHead = 16 * kKiB;
constexpr qint64 kTail = 64 * kKiB;
/// The budget of design §9 for a deck that lets go of a waiting read.
constexpr auto kWakeBudget = std::chrono::milliseconds(200);
/// Long enough to tell a read that waits from one that is just slow.
constexpr int kStillWaitingMs = 300;

struct Format {
    const char* suffix;
    const char* name;
    qint64 head;
};

const Format kFlac{".flac", "track.flac", kFlacHead};
const Format kAac{"-ffmpeg-aac.m4a", "track.m4a", kHead};
const Format kAlac{"-itunes-12.7.0-alac.m4a", "track.m4a", kHead};
const Format kOpus{".opus", "track.opus", kHead};

class SoundSourceCrateProgressiveTest : public MixxxTest, public SoundSourceProviderRegistration {
  protected:
    void SetUp() override {
        // A test before may have quit an application (CoreServices)
        crate::cache::resetReadersAbortedForTest();
    }
    void TearDown() override {
        crate::cache::resetReadersAbortedForTest();
    }

    QString sourceOf(const Format& format) const {
        return getTestFile(QString::fromUtf8(format.suffix));
    }

    /// Starts the download of a test file and registers it.
    std::shared_ptr<ProgressiveDownload> start(const Format& format) {
        auto pDownload = m_crate.start(sourceOf(format),
                QString::fromUtf8(format.name),
                format.head,
                kTail);
        m_registry.add(m_crate.targetPath(QString::fromUtf8(format.name)), pDownload);
        return pDownload;
    }

    QUrl urlOf(const Format& format) const {
        return QUrl::fromLocalFile(m_crate.targetPath(QString::fromUtf8(format.name)));
    }

    ProgressiveTestServer m_crate;
    ProgressiveRegistry m_registry;
};

/// Opens a progressive file on its own thread, as a deck's reader does,
/// and reads `range` of it (all of it by default) once `read` is set.
class ProgressiveReader {
  public:
    ProgressiveReader(const QUrl& url,
            const ProgressiveRegistry* pRegistry,
            const std::optional<mixxx::IndexRange>& range = std::nullopt)
            : m_thread([this, url, pRegistry, range] {
                  SoundSourceCrateProgressive source(url, pRegistry);
                  const OpenResult result = source.open(OpenMode::Strict);
                  if (result == OpenResult::Succeeded) {
                      frameIndexRange = source.frameIndexRange();
                  }
                  openResult = static_cast<int>(result);
                  if (result != OpenResult::Succeeded) {
                      return;
                  }
                  samples = readFrames(&source, range.value_or(frameIndexRange), &shortReads);
                  rangeAfterReading = source.frameIndexRange();
              }) {
    }

    bool waitOpened() const {
        return QTest::qWaitFor([this] { return openResult.load() >= 0; },
                ProgressiveTestServer::kWaitMs);
    }
    bool opened() const {
        return openResult.load() == static_cast<int>(OpenResult::Succeeded);
    }

    std::atomic<int> openResult{-1};
    mixxx::IndexRange frameIndexRange;
    mixxx::IndexRange rangeAfterReading;
    std::vector<CSAMPLE> samples;
    int shortReads = 0;
    ReaderThread m_thread;
};

TEST_F(SoundSourceCrateProgressiveTest, AbortsForNonProgressivePaths) {
    const QString wholeFile = sourceOf(kFlac);
    std::atomic<int> unregistered{-1};
    QString providerOfWholeFile;
    {
        ReaderThread reader([&] {
            SoundSourceCrateProgressive source(QUrl::fromLocalFile(wholeFile), &m_registry);
            unregistered = static_cast<int>(source.open(OpenMode::Strict));
            // The application's providers: this one first, then the one
            // that reads the whole file
            SoundSourceProxy proxy(Track::newTemporary(wholeFile));
            if (proxy.openAudioSource()) {
                providerOfWholeFile = proxy.getProvider()->getDisplayName();
            }
        });
        ASSERT_TRUE(reader.waitDone());
    }
    EXPECT_EQ(static_cast<int>(OpenResult::Aborted), unregistered.load());
    const auto registrations =
            SoundSourceProxy::allProviderRegistrationsForUrl(QUrl::fromLocalFile(wholeFile));
    ASSERT_FALSE(registrations.isEmpty());
    EXPECT_EQ(SoundSourceProviderCrateProgressive::kDisplayName,
            registrations.first().getProvider()->getDisplayName());
    EXPECT_FALSE(providerOfWholeFile.isEmpty());
    EXPECT_NE(SoundSourceProviderCrateProgressive::kDisplayName, providerOfWholeFile);

    // Registered, but on the main thread, where the download runs
    const auto pDownload = start(kFlac);
    ASSERT_TRUE(m_crate.serveHeadAndTail(*pDownload, kFlacHead, kTail));
    SoundSourceCrateProgressive onMainThread(urlOf(kFlac), &m_registry);
    EXPECT_EQ(OpenResult::Aborted, onMainThread.open(OpenMode::Strict));
}

// The plan's OpensFlacMp3WithHeadOnly: MP3 downloads whole (F0 Q17), so the
// provider does not claim it, and only FLAC is opened with its head.
TEST_F(SoundSourceCrateProgressiveTest, OpensFlacWithHeadOnly) {
    const auto pDownload = start(kFlac);
    ASSERT_TRUE(m_crate.serveHead(*pDownload, kFlacHead));

    ProgressiveReader reader(urlOf(kFlac), &m_registry, mixxx::IndexRange());
    ASSERT_TRUE(reader.waitOpened());

    EXPECT_TRUE(reader.opened());
    mixxx::SoundSourceFFmpeg whole(QUrl::fromLocalFile(sourceOf(kFlac)));
    ASSERT_EQ(OpenResult::Succeeded, whole.open(OpenMode::Strict));
    EXPECT_EQ(whole.frameIndexRange(), reader.frameIndexRange);
    EXPECT_FALSE(pDownload->contains(pDownload->byteLength() - kTail, kTail));
    EXPECT_FALSE(SoundSourceProviderCrateProgressive().getSupportedFileTypes().contains(
            QStringLiteral("mp3")));
}

TEST_F(SoundSourceCrateProgressiveTest, OpensM4aOpusWithHeadAndTail) {
    for (const Format& format : {kAac, kAlac, kOpus}) {
        SCOPED_TRACE(format.suffix);
        ProgressiveTestServer crate;
        ProgressiveRegistry registry;
        const QString name = QString::fromUtf8(format.name);
        const auto pDownload = crate.start(sourceOf(format), name, format.head, kTail);
        registry.add(crate.targetPath(name), pDownload);
        ASSERT_TRUE(crate.serveHeadAndTail(*pDownload, format.head, kTail));

        ProgressiveReader reader(
                QUrl::fromLocalFile(crate.targetPath(name)), &registry, mixxx::IndexRange());
        ASSERT_TRUE(reader.waitOpened());

        EXPECT_TRUE(reader.opened());
        mixxx::SoundSourceFFmpeg whole(QUrl::fromLocalFile(sourceOf(format)));
        ASSERT_EQ(OpenResult::Succeeded, whole.open(OpenMode::Strict));
        EXPECT_EQ(whole.frameIndexRange(), reader.frameIndexRange);
        EXPECT_FALSE(pDownload->contains(
                format.head, pDownload->byteLength() - format.head - kTail));
    }
}

TEST_F(SoundSourceCrateProgressiveTest, ReadsBlockUntilDownloaded) {
    const auto pDownload = start(kFlac);
    ASSERT_TRUE(m_crate.serveHeadAndTail(*pDownload, kFlacHead, kTail));
    ProgressiveReader reader(urlOf(kFlac), &m_registry);
    ASSERT_TRUE(reader.waitOpened());
    ASSERT_TRUE(reader.opened());

    QTest::qWait(kStillWaitingMs);
    EXPECT_FALSE(reader.m_thread.isDone());

    ASSERT_TRUE(m_crate.pumpUntil([&] { return reader.m_thread.isDone(); }, 32 * kKiB));
    EXPECT_EQ(0, reader.shortReads);
    EXPECT_TRUE(decodeWholeFile(sourceOf(kFlac)) == reader.samples);
}

TEST_F(SoundSourceCrateProgressiveTest, SeekBeyondDownloadedPrioritizesRange) {
    const auto pDownload = start(kAac);
    ASSERT_TRUE(m_crate.serveHeadAndTail(*pDownload, kHead, kTail));
    const qint64 size = pDownload->byteLength();
    mixxx::SoundSourceFFmpeg whole(QUrl::fromLocalFile(sourceOf(kAac)));
    ASSERT_EQ(OpenResult::Succeeded, whole.open(OpenMode::Strict));
    // Three quarters into the track, well past what is there
    const SINT start = whole.frameIndexRange().start() + whole.frameIndexRange().length() * 3 / 4;
    const auto range = mixxx::IndexRange::forward(start, 4 * crate::test::kProgressiveReadFrames);
    whole.close();

    ProgressiveReader reader(urlOf(kAac), &m_registry, range);
    ASSERT_TRUE(reader.waitOpened());
    ASSERT_TRUE(reader.opened());

    // A request of its own for the part it waits for
    auto& network = m_crate.network();
    const bool requested = QTest::qWaitFor(
            [&] {
                for (int index = 0; index < network.sent.size(); ++index) {
                    const qint64 first = m_crate.server().requestedRangeOf(index).first;
                    if (first > size / 2 && first < size - kTail) {
                        return true;
                    }
                }
                return false;
            },
            ProgressiveTestServer::kWaitMs);
    EXPECT_TRUE(requested);
    EXPECT_FALSE(reader.m_thread.isDone());

    ASSERT_TRUE(m_crate.pumpUntil([&] { return reader.m_thread.isDone(); }, 32 * kKiB));
    EXPECT_EQ(0, reader.shortReads);
    EXPECT_TRUE(decodeWholeFile(sourceOf(kAac), range) == reader.samples);
}

TEST_F(SoundSourceCrateProgressiveTest, CloseWhileWaitingReturnsWithinBudget) {
    const auto pDownload = start(kFlac);
    ASSERT_TRUE(m_crate.serveHeadAndTail(*pDownload, kFlacHead, kTail));
    ProgressiveReader reader(urlOf(kFlac), &m_registry);
    ASSERT_TRUE(reader.waitOpened());
    ASSERT_TRUE(reader.opened());
    QTest::qWait(kStillWaitingMs);
    ASSERT_FALSE(reader.m_thread.isDone());

    // Eject, another track: the reader's abort flag
    const auto abortedAt = std::chrono::steady_clock::now();
    reader.m_thread.abort();
    ASSERT_TRUE(reader.m_thread.waitDone());

    const auto wake = std::chrono::duration_cast<std::chrono::milliseconds>(
            reader.m_thread.doneAt() - abortedAt);
    std::cout << "A waiting read woke " << wake.count() << " ms after its abort flag"
              << std::endl;
    EXPECT_LE(wake, kWakeBudget);
    EXPECT_LT(reader.samples.size(), decodeWholeFile(sourceOf(kFlac)).size());
}

TEST_F(SoundSourceCrateProgressiveTest, ShutdownFlagWakesEveryWaitingReader) {
    const auto pDownload = start(kFlac);
    ASSERT_TRUE(m_crate.serveHeadAndTail(*pDownload, kFlacHead, kTail));
    ProgressiveReader first(urlOf(kFlac), &m_registry);
    ProgressiveReader second(urlOf(kFlac), &m_registry);
    ASSERT_TRUE(first.waitOpened() && second.waitOpened());
    ASSERT_TRUE(first.opened() && second.opened());
    QTest::qWait(kStillWaitingMs);
    ASSERT_FALSE(first.m_thread.isDone() || second.m_thread.isDone());

    // Quit (CoreServices::finalize())
    const auto abortedAt = std::chrono::steady_clock::now();
    crate::cache::abortReaders();
    ASSERT_TRUE(first.m_thread.waitDone() && second.m_thread.waitDone());

    const auto wake = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::max(first.m_thread.doneAt(), second.m_thread.doneAt()) - abortedAt);
    std::cout << "Waiting reads woke " << wake.count() << " ms after quit" << std::endl;
    EXPECT_LE(wake, kWakeBudget);
}

TEST_F(SoundSourceCrateProgressiveTest, NoShortReads) {
    const auto pDownload = start(kFlac);
    ASSERT_TRUE(m_crate.serveHeadAndTail(*pDownload, kFlacHead, kTail));
    ProgressiveReader reader(urlOf(kFlac), &m_registry);
    ASSERT_TRUE(reader.waitOpened());
    ASSERT_TRUE(reader.opened());

    // Slower than the reader: it waits again and again
    ASSERT_TRUE(m_crate.pumpUntil([&] { return reader.m_thread.isDone(); }, 4 * kKiB, 1));
    EXPECT_EQ(0, reader.shortReads);
    EXPECT_EQ(reader.frameIndexRange, reader.rangeAfterReading);
    EXPECT_EQ(decodeWholeFile(sourceOf(kFlac)).size(), reader.samples.size());
}

TEST_F(SoundSourceCrateProgressiveTest, DecodedSamplesEqualFullFileDecode) {
    for (const Format& format : {kFlac, kAac, kAlac, kOpus}) {
        SCOPED_TRACE(format.suffix);
        ProgressiveTestServer crate;
        ProgressiveRegistry registry;
        const QString name = QString::fromUtf8(format.name);
        const auto pDownload = crate.start(sourceOf(format), name, format.head, kTail);
        registry.add(crate.targetPath(name), pDownload);
        ASSERT_TRUE(crate.serveHeadAndTail(*pDownload, format.head, kTail));
        ProgressiveReader reader(QUrl::fromLocalFile(crate.targetPath(name)), &registry);
        ASSERT_TRUE(reader.waitOpened());
        ASSERT_TRUE(reader.opened());

        ASSERT_TRUE(crate.pumpUntil([&] { return reader.m_thread.isDone(); }, 16 * kKiB));

        const std::vector<CSAMPLE> expected = decodeWholeFile(sourceOf(format));
        ASSERT_FALSE(expected.empty());
        EXPECT_EQ(0, reader.shortReads);
        EXPECT_EQ(expected.size(), reader.samples.size());
        EXPECT_TRUE(expected == reader.samples);
    }
}

// PR1: after restarted() what was decoded came from the old file, so the
// source stops and the track is opened again.
TEST_F(SoundSourceCrateProgressiveTest, RestartedDownloadIsOpenedAgain) {
    const auto pDownload = start(kAac);
    ASSERT_TRUE(m_crate.serveHeadAndTail(*pDownload, kHead, kTail));
    auto pStale = std::make_unique<ProgressiveReader>(urlOf(kAac), &m_registry);
    ASSERT_TRUE(pStale->waitOpened());
    ASSERT_TRUE(pStale->opened());
    const std::vector<CSAMPLE> oldFile = decodeWholeFile(sourceOf(kAac));

    // The file changes on the server: the next answer brings the new one
    QFile alac(sourceOf(kAlac));
    ASSERT_TRUE(alac.open(QIODevice::ReadOnly));
    m_crate.server().content = alac.readAll();
    m_crate.server().etag = QByteArrayLiteral("\"e2\"");
    const quint64 generation = pDownload->generation();
    ASSERT_TRUE(m_crate.pumpUntil(
            [&] { return pStale->m_thread.isDone() && pDownload->generation() != generation; },
            8 * kKiB));

    EXPECT_GE(pStale->shortReads, 1);
    EXPECT_LT(pStale->samples.size(), oldFile.size());
    EXPECT_TRUE(std::equal(pStale->samples.begin(), pStale->samples.end(), oldFile.begin()));
    ASSERT_NE(ProgressiveDownload::State::Complete, pDownload->state());

    // Opened again: the new file
    ProgressiveReader reopened(urlOf(kAac), &m_registry);
    ASSERT_TRUE(m_crate.pumpUntil([&] { return reopened.m_thread.isDone(); }, 16 * kKiB));
    ASSERT_TRUE(reopened.opened());
    EXPECT_EQ(0, reopened.shortReads);
    EXPECT_TRUE(decodeWholeFile(sourceOf(kAlac)) == reopened.samples);
}

/// The messages logged while it lives, with their level.
class MessageRecorder {
  public:
    MessageRecorder() {
        s_pRecorder = this;
        m_previous = qInstallMessageHandler(&MessageRecorder::handle);
    }
    ~MessageRecorder() {
        qInstallMessageHandler(m_previous);
        s_pRecorder = nullptr;
    }
    MessageRecorder(const MessageRecorder&) = delete;
    MessageRecorder& operator=(const MessageRecorder&) = delete;

    /// The messages of `type` that contain `text`.
    int count(QtMsgType type, const QString& text) const {
        const QMutexLocker locker(&m_mutex);
        int found = 0;
        for (const auto& [messageType, message] : m_messages) {
            if (messageType == type && message.contains(text)) {
                ++found;
            }
        }
        return found;
    }

  private:
    static void handle(QtMsgType type, const QMessageLogContext& context, const QString& message) {
        Q_UNUSED(context);
        if (MessageRecorder* const pRecorder = s_pRecorder) {
            const QMutexLocker locker(&pRecorder->m_mutex);
            pRecorder->m_messages.emplace_back(type, message);
        }
    }

    static inline MessageRecorder* s_pRecorder = nullptr;
    QtMessageHandler m_previous = nullptr;
    mutable QMutex m_mutex;
    std::vector<std::pair<QtMsgType, QString>> m_messages;
};

/// Opens `path` as the application does, through SoundSourceProxy and its
/// providers; the name of the provider that opened it, or empty.
QString openWithProxy(const QString& path) {
    SoundSourceProxy proxy(Track::newTemporary(path));
    if (!proxy.openAudioSource()) {
        return QString();
    }
    return proxy.getProvider()->getDisplayName();
}

/// Decision 1 of F4b.PR3: a file registered as a progressive download is
/// never handed to the next provider, which would read zeros where no bytes
/// have arrived. Decision 6: a thread without an abort flag (stem jobs,
/// exports) never opens it either.
TEST_F(SoundSourceCrateProgressiveTest, NoOtherProviderOpensAFileUnderWay) {
    ProgressiveRegistry& registry = ProgressiveRegistry::instance();
    const auto pDownload = m_crate.start(
            sourceOf(kFlac), QStringLiteral("track.flac"), kFlacHead, kTail);
    const QString path = m_crate.targetPath(QStringLiteral("track.flac"));
    registry.add(path, pDownload);
    ASSERT_TRUE(m_crate.serveHeadAndTail(*pDownload, kFlacHead, kTail));

    // The main thread, where the download runs
    EXPECT_EQ(QString(), openWithProxy(path));

    // A thread without an abort flag of its own
    std::atomic<bool> done{false};
    QString withoutFlag = QStringLiteral("not run");
    std::thread stemJob([&] {
        withoutFlag = openWithProxy(path);
        done = true;
    });
    EXPECT_TRUE(QTest::qWaitFor([&] { return done.load(); }, ProgressiveTestServer::kWaitMs));
    stemJob.join();
    EXPECT_EQ(QString(), withoutFlag);

    // A deck's reader: its own provider
    QString onReader;
    {
        ReaderThread reader([&] {
            onReader = openWithProxy(path);
        });
        ASSERT_TRUE(reader.waitDone());
    }
    EXPECT_EQ(SoundSourceProviderCrateProgressive::kDisplayName, onReader);

    // Complete: every decoder reads it
    ASSERT_TRUE(m_crate.pumpUntil(
            [&] { return pDownload->state() == ProgressiveDownload::State::Complete; },
            256 * kKiB));
    EXPECT_FALSE(openWithProxy(path).isEmpty());
    registry.remove(path, pDownload.get());
}

/// Decision 2 of F4b.PR3: the progressive provider passes every FLAC, M4A
/// and Opus that is not downloading to the next one, so its Aborted is
/// logged at debug level, not as a warning.
TEST_F(SoundSourceCrateProgressiveTest, AbortedIsNotAWarning) {
    const QString wholeFile = sourceOf(kFlac);
    QString provider;
    MessageRecorder messages;
    {
        ReaderThread reader([&] {
            provider = openWithProxy(wholeFile);
        });
        ASSERT_TRUE(reader.waitDone());
    }
    EXPECT_FALSE(provider.isEmpty());
    EXPECT_NE(SoundSourceProviderCrateProgressive::kDisplayName, provider);
    EXPECT_EQ(0, messages.count(QtWarningMsg, SoundSourceProviderCrateProgressive::kDisplayName));
}

} // namespace
