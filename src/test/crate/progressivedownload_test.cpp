#include "crate/cache/progressivedownload.h"

#include <gtest/gtest.h>

#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QSet>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <atomic>
#include <chrono>
#include <memory>
#include <optional>
#include <thread>

#include "crate/cache/audiocache.h"
#include "crate/cache/rangemap.h"
#include "crate/client/crateclient.h"
#include "test/crate/fakecratenetwork.h"

// TEST_GAP: waitFor() on the thread that downloads does not wait; it is not
// tested, because it also logs a warning and a red test there would hang.
// TEST_GAP: where an open file cannot be renamed (Windows), parking leaves
// it at its final path until the next start; only Linux runs these tests.
// TEST_GAP: the main thread's 16 ms budget (design §9) is not measured
// here: file writes run on their own thread and the network is Qt's.

namespace {

using crate::Client;
using crate::ClientOptions;
using crate::Error;
using crate::cache::AudioCache;
using crate::cache::CacheTicket;
using crate::cache::CancelToken;
using crate::cache::Priority;
using crate::cache::ProgressiveDownload;
using crate::cache::RangeMap;
using crate::cache::StorageInfo;
using crate::cache::TrackHints;
using crate::cache::TrackState;
using crate::test::FakeNetworkAccessManager;
using crate::test::FakeReply;
using crate::test::FakeScheduler;
using crate::test::FakeTokenSource;
using WaitResult = ProgressiveDownload::WaitResult;

constexpr qint64 kGiB = AudioCache::kGiB;
const QString kServer = QStringLiteral("srv-1");
const QString kUid1 = QStringLiteral("0f6b3d9e-5a1c-4e2b-8d7f-1a2b3c4d5e61");
const QString kUid2 = QStringLiteral("1a2b3c4d-5a1c-4e2b-8d7f-1a2b3c4d5e62");
const QString kUid3 = QStringLiteral("2b3c4d5e-5a1c-4e2b-8d7f-1a2b3c4d5e63");
const QByteArray kEtag1 = QByteArrayLiteral("\"e1\"");
const QByteArray kEtag2 = QByteArrayLiteral("\"e2\"");
constexpr int kWaitMs = 5000;
/// The small file most tests download, with a head and a tail of 100.
constexpr qint64 kSize = 1000;
constexpr qint64 kSmallPart = 100;

/// `size` bytes that differ from those of another `seed`.
QByteArray contentOf(qint64 size, int seed = 1) {
    QByteArray content(static_cast<qsizetype>(size), Qt::Uninitialized);
    for (qsizetype i = 0; i < content.size(); ++i) {
        content[i] = static_cast<char>((i * 7 + seed * 13) % 251);
    }
    return content;
}

QByteArray bytesOf(const QString& path, qint64 offset, qint64 length) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || !file.seek(offset)) {
        return QByteArray();
    }
    return file.read(length);
}

/// Answers the stream requests as the Crate server does (Starlette's
/// FileResponse): a 206 with the range asked for, the whole file (200) when
/// If-Range does not match, 416 for a range past the end.
class StreamServer {
  public:
    explicit StreamServer(FakeNetworkAccessManager* pNetwork)
            : m_pNetwork(pNetwork) {
    }

    QByteArray content = contentOf(kSize);
    QByteArray etag = kEtag1;

    QByteArray rangeOf(int index) const {
        return m_pNetwork->sent.value(index).request.rawHeader("Range");
    }
    QByteArray ifRangeOf(int index) const {
        return m_pNetwork->sent.value(index).request.rawHeader("If-Range");
    }
    FakeReply* replyOf(int index) const {
        return m_pNetwork->sent.value(index).pReply.data();
    }

    /// Notes the aborts of the requests sent so far, which are deleted soon
    /// after: wasAborted() still tells.
    void watch() {
        for (int index = m_watched; index < m_pNetwork->sent.size(); ++index) {
            FakeReply* const pReply = replyOf(index);
            if (!pReply) {
                continue;
            }
            QObject::connect(pReply,
                    &QNetworkReply::errorOccurred,
                    pReply,
                    [this, index](QNetworkReply::NetworkError error) {
                        if (error == QNetworkReply::OperationCanceledError) {
                            m_aborted.insert(index);
                        }
                    });
        }
        m_watched = static_cast<int>(m_pNetwork->sent.size());
    }
    bool wasAborted(int index) const {
        const FakeReply* const pReply = replyOf(index);
        return m_aborted.contains(index) || (pReply && pReply->aborted());
    }

    /// The status and headers of the answer to request `index`.
    void answer(int index) {
        FakeReply* const pReply = replyOf(index);
        ASSERT_NE(nullptr, pReply);
        const qint64 size = content.size();
        FakeReply::Headers headers{{QByteArrayLiteral("ETag"), etag},
                {QByteArrayLiteral("Content-Type"), QByteArrayLiteral("audio/flac")},
                {QByteArrayLiteral("Accept-Ranges"), QByteArrayLiteral("bytes")}};
        const QByteArray range = rangeOf(index);
        const QByteArray ifRange = ifRangeOf(index);
        if (range.isEmpty() || (!ifRange.isEmpty() && ifRange != etag)) {
            headers.append({QByteArrayLiteral("Content-Length"), QByteArray::number(size)});
            pReply->respondHeaders(200, headers);
            m_answers.insert(index, Answer{0, size, 0});
            return;
        }
        ASSERT_TRUE(range.startsWith("bytes="));
        const QByteArray spec = range.mid(6);
        const qsizetype dash = spec.indexOf('-');
        qint64 start = 0;
        qint64 end = size;
        if (dash == 0) {
            start = std::max<qint64>(0, size - spec.mid(1).toLongLong());
        } else {
            start = spec.left(dash).toLongLong();
            const QByteArray last = spec.mid(dash + 1);
            if (!last.isEmpty()) {
                end = std::min(size, last.toLongLong() + 1);
            }
        }
        if (start >= size) {
            pReply->respond(416,
                    QByteArray(),
                    {{QByteArrayLiteral("Content-Range"),
                            QByteArrayLiteral("bytes */") + QByteArray::number(size)}});
            return;
        }
        headers.append({QByteArrayLiteral("Content-Range"),
                QByteArrayLiteral("bytes ") + QByteArray::number(start) + '-' +
                        QByteArray::number(end - 1) + '/' + QByteArray::number(size)});
        headers.append({QByteArrayLiteral("Content-Length"), QByteArray::number(end - start)});
        pReply->respondHeaders(206, headers);
        m_answers.insert(index, Answer{start, end, 0});
    }

    /// Sends `bytes` more of the body of request `index` (the rest of it if
    /// negative), and ends the body once all of it is sent.
    void send(int index, qint64 bytes = -1) {
        FakeReply* const pReply = replyOf(index);
        ASSERT_TRUE(m_answers.contains(index));
        Answer& answer = m_answers[index];
        const qint64 rest = answer.end - answer.start - answer.sent;
        const qint64 count = bytes < 0 ? rest : std::min(bytes, rest);
        if (count > 0) {
            pReply->sendBody(content.mid(answer.start + answer.sent, count));
            answer.sent += count;
        }
        if (answer.start + answer.sent >= answer.end) {
            pReply->finishBody();
        }
    }

    void serve(int index) {
        answer(index);
        send(index);
    }

  private:
    struct Answer {
        qint64 start = 0;
        qint64 end = 0;
        qint64 sent = 0;
    };

    FakeNetworkAccessManager* const m_pNetwork;
    QHash<int, Answer> m_answers;
    QSet<int> m_aborted;
    int m_watched = 0;
};

/// A reader thread blocked in waitFor().
class Waiter {
  public:
    Waiter(const ProgressiveDownload* pDownload,
            qint64 offset,
            qint64 length,
            const CancelToken& token = CancelToken())
            : m_token(token),
              m_thread([this, pDownload, offset, length] {
                  const WaitResult result = pDownload->waitFor(offset, length, m_token);
                  m_finishedAt = std::chrono::steady_clock::now();
                  m_result.store(static_cast<int>(result));
              }) {
    }
    ~Waiter() {
        m_token.cancel();
        m_thread.join();
    }
    Waiter(const Waiter&) = delete;
    Waiter& operator=(const Waiter&) = delete;

    bool done() const {
        return m_result.load() >= 0;
    }
    bool waitDone() const {
        return QTest::qWaitFor([this] { return done(); }, kWaitMs);
    }
    std::optional<WaitResult> result() const {
        const int result = m_result.load();
        if (result < 0) {
            return std::nullopt;
        }
        return static_cast<WaitResult>(result);
    }
    /// When waitFor() returned; once done().
    std::chrono::steady_clock::time_point finishedAt() const {
        return m_finishedAt;
    }
    const CancelToken& token() const {
        return m_token;
    }

  private:
    const CancelToken m_token;
    std::atomic<int> m_result{-1};
    std::chrono::steady_clock::time_point m_finishedAt;
    std::thread m_thread;
};

class FakeStorageInfo : public StorageInfo {
  public:
    qint64 free = 100 * kGiB;
    qint64 bytesAvailable(const QString&) const override {
        return free;
    }
};

class ProgressiveDownloadTest : public testing::Test {
  protected:
    void SetUp() override {
        ASSERT_TRUE(m_dir.isValid());
        ClientOptions options;
        options.deviceFingerprint = QStringLiteral("install-1");
        options.schedule = m_scheduler.function();
        options.random = [] { return 0.5; };
        m_pClient = std::make_unique<Client>(
                QUrl(QStringLiteral("https://crate.test/base")), &m_network, options);
        m_pClient->setTokenSource(&m_tokens);
    }

    QString finalPath(const QString& uid) const {
        return m_dir.filePath(
                kServer + QLatin1Char('/') + uid.left(2) + QLatin1Char('/') + uid +
                QStringLiteral(".flac"));
    }

    /// A download of kUid1 with a head and a tail of kSmallPart, unless the
    /// plan's sizes are asked for.
    std::unique_ptr<ProgressiveDownload> makeDownload(
            qint64 byteLength = kSize, bool planSizes = false) {
        ProgressiveDownload::Options options;
        options.path = finalPath(kUid1);
        options.streamPath = QStringLiteral("/api/tracks/by-entity/") + kUid1 +
                QStringLiteral("/stream");
        options.client = [this] { return m_pClient.get(); };
        options.byteLength = byteLength;
        if (!planSizes) {
            options.headBytes = kSmallPart;
            options.tailBytes = kSmallPart;
            options.nearBytes = 150;
        }
        options.persistIntervalMs = 20;
        return std::make_unique<ProgressiveDownload>(options);
    }

    std::unique_ptr<AudioCache> makeCache(qint64 limitBytes = 20 * kGiB) {
        AudioCache::Options options;
        options.directory = m_dir.path();
        options.clientFor = [this](const QString& serverId) {
            return serverId == kServer ? m_pClient.get() : nullptr;
        };
        options.limitBytes = limitBytes;
        options.pStorageInfo = m_pStorage;
        options.nowMs = [] { return qint64{1000}; };
        options.progressiveHeadBytes = kSmallPart;
        options.progressiveTailBytes = kSmallPart;
        options.progressiveNearBytes = 150;
        auto pCache = std::make_unique<AudioCache>(std::move(options));
        EXPECT_TRUE(QTest::qWaitFor([&] { return pCache->isLoaded(); }, kWaitMs));
        return pCache;
    }

    bool waitForRequests(int count) {
        const bool sent =
                QTest::qWaitFor([&] { return m_network.sent.size() >= count; }, kWaitMs);
        m_server.watch();
        return sent;
    }

    /// No request beyond `count` is sent in a while.
    bool staysAt(int count) {
        QTest::qWait(30);
        return m_network.sent.size() == count;
    }

    bool waitForDownloaded(const ProgressiveDownload& download, qint64 offset, qint64 length) {
        return QTest::qWaitFor([&] { return download.contains(offset, length); }, kWaitMs);
    }

    static TrackHints flacHints(qint64 byteLength) {
        TrackHints hints;
        hints.format = QStringLiteral("flac");
        hints.byteLength = byteLength;
        return hints;
    }

    /// The last request for the stream of `uid`; -1 if none.
    int lastRequestOf(const QString& uid) const {
        for (int index = static_cast<int>(m_network.sent.size()) - 1; index >= 0; --index) {
            if (m_network.sent[index].request.url().path().contains(uid)) {
                return index;
            }
        }
        return -1;
    }

    /// Waits for a request for the stream of `uid` after request `after`,
    /// and returns its index; -1 if none comes.
    int waitForRequestOf(const QString& uid, int after = -1) {
        int index = -1;
        const bool sent = QTest::qWaitFor(
                [&] {
                    index = lastRequestOf(uid);
                    return index > after;
                },
                kWaitMs);
        m_server.watch();
        return sent ? index : -1;
    }

    int openStreams() const {
        return static_cast<int>(m_network.openReplies().size());
    }

    bool waitForPartSize(const QString& uid, qint64 size) const {
        return QTest::qWaitFor(
                [&] {
                    return QFileInfo(finalPath(uid) + QStringLiteral(".part")).size() == size;
                },
                kWaitMs);
    }

    /// Two background downloads under way, which take both connections to
    /// the server: an offline set's of kUid2, with 150 bytes in its part
    /// file, then a prefetch of kUid3, with 0. Returns their requests.
    std::pair<int, int> startBackgroundDownloads(AudioCache* pCache,
            CacheTicket** ppOffline,
            CacheTicket** ppPrefetch) {
        *ppOffline = pCache->ensure(kServer, kUid2, Priority::OfflineSet, flacHints(kSize));
        const int offline = waitForRequestOf(kUid2);
        EXPECT_LE(0, offline);
        m_server.answer(offline);
        m_server.send(offline, 150);
        EXPECT_TRUE(waitForPartSize(kUid2, 150));
        *ppPrefetch = pCache->ensure(kServer, kUid3, Priority::Prefetch, flacHints(kSize));
        const int prefetch = waitForRequestOf(kUid3);
        EXPECT_LE(0, prefetch);
        m_server.answer(prefetch);
        EXPECT_TRUE(QTest::qWaitFor(
                [&] { return pCache->trackState(kServer, kUid3).bytesTotal == kSize; },
                kWaitMs));
        return {offline, prefetch};
    }

    /// A progressive download of kUid2 that no deck holds any more, only an
    /// offline set's ticket, with [0, 250) and its tail, and a prefetch of
    /// kUid3 (request 3): both connections are taken. The progressive
    /// download's body is request 2.
    void startBackgroundProgressiveDownload(AudioCache* pCache,
            CacheTicket** ppOffline,
            CacheTicket** ppPrefetch) {
        *ppOffline = pCache->ensure(kServer, kUid2, Priority::OfflineSet, flacHints(kSize));
        ASSERT_EQ(0, waitForRequestOf(kUid2));
        m_server.answer(0);
        m_server.send(0, 150);
        ASSERT_TRUE(waitForPartSize(kUid2, 150));
        std::shared_ptr<ProgressiveDownload> pDownload =
                pCache->ensureProgressive(kServer, kUid2, flacHints(kSize));
        ASSERT_NE(nullptr, pDownload);
        ASSERT_TRUE(waitForRequests(3));
        ASSERT_EQ(QByteArrayLiteral("bytes=900-999"), m_server.rangeOf(1));
        ASSERT_EQ(QByteArrayLiteral("bytes=150-899"), m_server.rangeOf(2));
        m_server.serve(1);
        m_server.answer(2);
        m_server.send(2, 100);
        ASSERT_TRUE(waitForDownloaded(*pDownload, 150, 100));
        // The deck lets go of it
        pDownload.reset();
        *ppPrefetch = pCache->ensure(kServer, kUid3, Priority::Prefetch, flacHints(kSize));
        ASSERT_EQ(3, waitForRequestOf(kUid3));
        m_server.answer(3);
    }

    QTemporaryDir m_dir;
    FakeNetworkAccessManager m_network;
    FakeScheduler m_scheduler;
    FakeTokenSource m_tokens;
    std::unique_ptr<Client> m_pClient;
    StreamServer m_server{&m_network};
    std::shared_ptr<FakeStorageInfo> m_pStorage = std::make_shared<FakeStorageInfo>();
};

TEST_F(ProgressiveDownloadTest, FetchesHeadThenTailThenSequential) {
    constexpr qint64 kMiB = 1024 * 1024;
    m_server.content = contentOf(3 * kMiB);
    const auto pDownload = makeDownload(3 * kMiB, true);
    QSignalSpy completed(pDownload.get(), &ProgressiveDownload::completed);

    pDownload->start();

    // The head (256 KiB) and the tail (1 MiB) at once, and no more: two
    // connections at most
    ASSERT_TRUE(waitForRequests(2));
    EXPECT_EQ(QByteArrayLiteral("bytes=0-262143"), m_server.rangeOf(0));
    EXPECT_EQ(QByteArrayLiteral("bytes=2097152-3145727"), m_server.rangeOf(1));
    const QNetworkRequest& request = m_network.sent[0].request;
    EXPECT_EQ(QStringLiteral("/base/api/tracks/by-entity/") + kUid1 + QStringLiteral("/stream"),
            request.url().path());
    EXPECT_FALSE(request.url().hasQuery());
    EXPECT_EQ(QByteArrayLiteral("Bearer access-1"), request.rawHeader("Authorization"));
    // Nothing to compare with yet
    EXPECT_TRUE(m_server.ifRangeOf(0).isEmpty());
    EXPECT_TRUE(staysAt(2));
    // The file is reserved at its whole size
    ASSERT_TRUE(QTest::qWaitFor(
            [&] { return QFileInfo(finalPath(kUid1)).size() == 3 * kMiB; }, kWaitMs));

    m_server.serve(0);

    // Then the rest, from the read head (0): right after the head
    ASSERT_TRUE(waitForRequests(3));
    EXPECT_EQ(QByteArrayLiteral("bytes=262144-2097151"), m_server.rangeOf(2));
    EXPECT_EQ(kEtag1, m_server.ifRangeOf(2));
    m_server.serve(1);
    m_server.serve(2);

    ASSERT_TRUE(QTest::qWaitFor([&] { return !completed.isEmpty(); }, kWaitMs));
    EXPECT_EQ(3, m_network.sent.size());
    EXPECT_EQ(ProgressiveDownload::State::Complete, pDownload->state());
    EXPECT_TRUE(pDownload->contains(0, 3 * kMiB));
    QFile file(finalPath(kUid1));
    ASSERT_TRUE(file.open(QIODevice::ReadOnly));
    EXPECT_TRUE(file.readAll() == m_server.content);
}

TEST_F(ProgressiveDownloadTest, FetchesTailWithSuffixRangeWhenSizeIsUnknown) {
    const auto pDownload = makeDownload(-1);
    QSignalSpy sizeKnown(pDownload.get(), &ProgressiveDownload::sizeKnown);
    QSignalSpy completed(pDownload.get(), &ProgressiveDownload::completed);

    pDownload->start();

    ASSERT_TRUE(waitForRequests(2));
    EXPECT_EQ(QByteArrayLiteral("bytes=0-99"), m_server.rangeOf(0));
    EXPECT_EQ(QByteArrayLiteral("bytes=-100"), m_server.rangeOf(1));
    EXPECT_EQ(-1, pDownload->byteLength());

    // The tail answers first: its Content-Range tells the size
    m_server.serve(1);
    ASSERT_TRUE(QTest::qWaitFor([&] { return !sizeKnown.isEmpty(); }, kWaitMs));
    EXPECT_EQ(kSize, sizeKnown.first().at(0).toLongLong());
    EXPECT_EQ(kSize, pDownload->byteLength());

    ASSERT_TRUE(waitForRequests(3));
    EXPECT_EQ(QByteArrayLiteral("bytes=100-899"), m_server.rangeOf(2));
    m_server.serve(0);
    m_server.serve(2);
    ASSERT_TRUE(QTest::qWaitFor([&] { return !completed.isEmpty(); }, kWaitMs));
    EXPECT_TRUE(bytesOf(finalPath(kUid1), 0, kSize) == m_server.content);
}

TEST_F(ProgressiveDownloadTest, PrioritizeJumpsToSeekOffset) {
    const auto pDownload = makeDownload();
    QSignalSpy completed(pDownload.get(), &ProgressiveDownload::completed);
    pDownload->start();
    ASSERT_TRUE(waitForRequests(2));
    m_server.serve(0);
    m_server.serve(1);
    ASSERT_TRUE(waitForRequests(3));
    ASSERT_EQ(QByteArrayLiteral("bytes=100-899"), m_server.rangeOf(2));
    m_server.answer(2);
    m_server.send(2, 50);
    ASSERT_TRUE(waitForDownloaded(*pDownload, 100, 50));

    // A seek far ahead of the sequential download
    pDownload->prioritize(600);

    ASSERT_TRUE(waitForRequests(4));
    EXPECT_EQ(QByteArrayLiteral("bytes=600-899"), m_server.rangeOf(3));
    EXPECT_EQ(kEtag1, m_server.ifRangeOf(3));
    // The sequential one stops where the seek's starts
    m_server.send(2, 450);
    ASSERT_TRUE(QTest::qWaitFor([&] { return m_server.wasAborted(2); }, kWaitMs));
    m_server.serve(3);

    ASSERT_TRUE(QTest::qWaitFor([&] { return !completed.isEmpty(); }, kWaitMs));
    EXPECT_EQ(4, m_network.sent.size());
    EXPECT_TRUE(bytesOf(finalPath(kUid1), 0, kSize) == m_server.content);
}

TEST_F(ProgressiveDownloadTest, WaitForBlocksUntilRangeArrives) {
    const auto pDownload = makeDownload();
    pDownload->start();
    ASSERT_TRUE(waitForRequests(2));
    m_server.serve(0);
    m_server.serve(1);
    ASSERT_TRUE(waitForRequests(3));

    Waiter waiter(pDownload.get(), 200, 100);
    QTest::qWait(50);
    EXPECT_FALSE(waiter.done());
    m_server.answer(2);
    m_server.send(2, 150);
    QTest::qWait(50);
    EXPECT_FALSE(waiter.done());
    m_server.send(2, 100);

    ASSERT_TRUE(waiter.waitDone());
    EXPECT_EQ(WaitResult::Ready, waiter.result());
    EXPECT_TRUE(bytesOf(finalPath(kUid1), 200, 100) == m_server.content.mid(200, 100));

    // A wait for a part nobody fetches yet asks for it
    Waiter far(pDownload.get(), 700, 10);
    ASSERT_TRUE(waitForRequests(4));
    EXPECT_EQ(QByteArrayLiteral("bytes=700-899"), m_server.rangeOf(3));
    m_server.serve(3);
    ASSERT_TRUE(far.waitDone());
    EXPECT_EQ(WaitResult::Ready, far.result());
}

TEST_F(ProgressiveDownloadTest, WaitForReturnsCancelledOnCancel) {
    using std::chrono::milliseconds;
    const auto pDownload = makeDownload();
    pDownload->start();
    ASSERT_TRUE(waitForRequests(2));

    {
        Waiter waiter(pDownload.get(), 500, 10);
        QTest::qWait(30);
        ASSERT_FALSE(waiter.done());
        const auto cancelledAt = std::chrono::steady_clock::now();
        waiter.token().cancel();
        ASSERT_TRUE(waiter.waitDone());
        EXPECT_EQ(WaitResult::Cancelled, waiter.result());
        EXPECT_LE(waiter.finishedAt() - cancelledAt, milliseconds(50));
    }

    // An abort flag that is only polled stops it as soon
    std::atomic<bool> aborted{false};
    Waiter polled(pDownload.get(), 500, 10, CancelToken([&aborted] { return aborted.load(); }));
    QTest::qWait(30);
    ASSERT_FALSE(polled.done());
    const auto abortedAt = std::chrono::steady_clock::now();
    aborted = true;
    ASSERT_TRUE(polled.waitDone());
    EXPECT_EQ(WaitResult::Cancelled, polled.result());
    EXPECT_LE(polled.finishedAt() - abortedAt, milliseconds(50));
    // The download goes on
    EXPECT_EQ(ProgressiveDownload::State::Active, pDownload->state());
}

TEST_F(ProgressiveDownloadTest, WaitForFailsWhenDownloadFails) {
    const auto pDownload = makeDownload();
    QSignalSpy failed(pDownload.get(), &ProgressiveDownload::failed);
    pDownload->start();
    ASSERT_TRUE(waitForRequests(2));
    Waiter waiter(pDownload.get(), 500, 10);
    QTest::qWait(30);
    ASSERT_FALSE(waiter.done());

    m_server.replyOf(0)->respond(404, QByteArrayLiteral("{\"detail\":\"Track not found\"}"));

    ASSERT_TRUE(waiter.waitDone());
    EXPECT_EQ(WaitResult::Failed, waiter.result());
    ASSERT_EQ(1, failed.size());
    EXPECT_EQ(ProgressiveDownload::State::Failed, pDownload->state());
    ASSERT_TRUE(pDownload->error().has_value());
    EXPECT_EQ(404, pDownload->error()->httpStatus);
    // The other request stops, and a later wait fails at once
    EXPECT_TRUE(m_server.wasAborted(1));
    Waiter later(pDownload.get(), 0, 10);
    ASSERT_TRUE(later.waitDone());
    EXPECT_EQ(WaitResult::Failed, later.result());
}

TEST_F(ProgressiveDownloadTest, NeverReturnsPartialData) {
    const auto pDownload = makeDownload();
    pDownload->start();
    ASSERT_TRUE(waitForRequests(2));
    m_server.serve(0);
    m_server.serve(1);
    ASSERT_TRUE(waitForRequests(3));

    // [100, 400): all of it or nothing
    Waiter waiter(pDownload.get(), 100, 300);
    m_server.answer(2);
    m_server.send(2, 290);
    ASSERT_TRUE(waitForDownloaded(*pDownload, 100, 290));
    QTest::qWait(50);
    EXPECT_FALSE(waiter.done());
    EXPECT_FALSE(pDownload->contains(100, 300));
    m_server.send(2, 10);

    ASSERT_TRUE(waiter.waitDone());
    EXPECT_EQ(WaitResult::Ready, waiter.result());
    // Once it returns, the bytes are in the file for a reader of its own
    EXPECT_TRUE(bytesOf(finalPath(kUid1), 100, 300) == m_server.content.mid(100, 300));
}

TEST_F(ProgressiveDownloadTest, ResumesFromPersistedRanges) {
    ProgressiveDownload::Resume resume;
    {
        const auto pDownload = makeDownload();
        QSignalSpy rangesChanged(pDownload.get(), &ProgressiveDownload::rangesChanged);
        pDownload->start();
        ASSERT_TRUE(waitForRequests(2));
        m_server.serve(0);
        m_server.serve(1);
        ASSERT_TRUE(waitForRequests(3));
        m_server.answer(2);
        m_server.send(2, 200);
        ASSERT_TRUE(waitForDownloaded(*pDownload, 0, 300));
        // Kept every so often while it downloads...
        ASSERT_TRUE(QTest::qWaitFor([&] { return !rangesChanged.isEmpty(); }, kWaitMs));
        rangesChanged.clear();

        // ...and when it pauses
        pDownload->pause();
        EXPECT_EQ(1, rangesChanged.size());
        EXPECT_TRUE(m_server.wasAborted(2));
        resume = pDownload->resumeState();
    }
    EXPECT_EQ(QString::fromLatin1(kEtag1), resume.etag);
    EXPECT_EQ(kSize, resume.byteLength);
    EXPECT_EQ(QStringLiteral("0-300,900-1000"), resume.ranges.toString());

    const auto pDownload = makeDownload();
    QSignalSpy completed(pDownload.get(), &ProgressiveDownload::completed);
    pDownload->start(resume);

    // Only what is missing, if it is still the same file
    ASSERT_TRUE(waitForRequests(4));
    EXPECT_EQ(QByteArrayLiteral("bytes=300-899"), m_server.rangeOf(3));
    EXPECT_EQ(kEtag1, m_server.ifRangeOf(3));
    EXPECT_TRUE(pDownload->contains(0, 300));
    EXPECT_TRUE(staysAt(4));
    m_server.serve(3);
    ASSERT_TRUE(QTest::qWaitFor([&] { return !completed.isEmpty(); }, kWaitMs));
    EXPECT_TRUE(bytesOf(finalPath(kUid1), 0, kSize) == m_server.content);
}

TEST_F(ProgressiveDownloadTest, RestartsWhenEtagChanges) {
    ProgressiveDownload::Resume resume;
    {
        const auto pDownload = makeDownload();
        pDownload->start();
        ASSERT_TRUE(waitForRequests(2));
        m_server.serve(0);
        m_server.serve(1);
        ASSERT_TRUE(waitForDownloaded(*pDownload, 0, kSmallPart));
        ASSERT_TRUE(waitForDownloaded(*pDownload, kSize - kSmallPart, kSmallPart));
        pDownload->pause();
        resume = pDownload->resumeState();
    }
    const int sentBefore = static_cast<int>(m_network.sent.size());
    // The file changes on the server
    m_server.content = contentOf(kSize, 2);
    m_server.etag = kEtag2;

    const auto pDownload = makeDownload();
    QSignalSpy restarted(pDownload.get(), &ProgressiveDownload::restarted);
    QSignalSpy completed(pDownload.get(), &ProgressiveDownload::completed);
    pDownload->start(resume);
    ASSERT_TRUE(waitForRequests(sentBefore + 1));
    EXPECT_EQ(kEtag1, m_server.ifRangeOf(sentBefore));
    EXPECT_TRUE(pDownload->contains(0, kSmallPart));

    // If-Range does not match: the whole new file comes
    m_server.answer(sentBefore);
    ASSERT_TRUE(QTest::qWaitFor([&] { return !restarted.isEmpty(); }, kWaitMs));
    EXPECT_FALSE(pDownload->contains(0, 1));
    EXPECT_FALSE(pDownload->contains(kSize - 1, 1));
    EXPECT_EQ(QString::fromLatin1(kEtag2), pDownload->etag());
    m_server.send(sentBefore);

    ASSERT_TRUE(QTest::qWaitFor([&] { return !completed.isEmpty(); }, kWaitMs));
    EXPECT_TRUE(bytesOf(finalPath(kUid1), 0, kSize) == m_server.content);
}

TEST_F(ProgressiveDownloadTest, CompletedDownloadBecomesReadyCacheEntry) {
    {
        const auto pCache = makeCache();
        const std::shared_ptr<ProgressiveDownload> pDownload =
                pCache->ensureProgressive(kServer, kUid1, flacHints(kSize));
        ASSERT_NE(nullptr, pDownload);
        EXPECT_EQ(finalPath(kUid1), pDownload->path());
        ASSERT_TRUE(waitForRequests(2));
        EXPECT_EQ(TrackState::Kind::Downloading, pCache->trackState(kServer, kUid1).kind);
        EXPECT_FALSE(pCache->cachedPath(kServer, kUid1).has_value());

        // A full download of the same track is the same download
        CacheTicket* const pTicket = pCache->ensure(kServer, kUid1, Priority::Prefetch);
        QSignalSpy ready(pTicket, &CacheTicket::ready);
        EXPECT_EQ(pDownload, pCache->ensureProgressive(kServer, kUid1, flacHints(kSize)));
        EXPECT_TRUE(staysAt(2));
        m_server.serve(0);
        m_server.serve(1);
        ASSERT_TRUE(waitForRequests(3));
        m_server.serve(2);

        ASSERT_TRUE(QTest::qWaitFor([&] { return !ready.isEmpty(); }, kWaitMs));
        EXPECT_EQ(finalPath(kUid1), ready.first().at(0).toString());
        EXPECT_EQ(ProgressiveDownload::State::Complete, pDownload->state());
        EXPECT_EQ(std::optional<QString>(finalPath(kUid1)), pCache->cachedPath(kServer, kUid1));
        EXPECT_EQ(TrackState::Kind::Ready, pCache->trackState(kServer, kUid1).kind);
        EXPECT_EQ(kSize, pCache->usage().readyBytes);
        EXPECT_EQ(0, pCache->usage().activeDownloads);
        EXPECT_FALSE(QFileInfo::exists(finalPath(kUid1) + QStringLiteral(".part")));
        EXPECT_TRUE(bytesOf(finalPath(kUid1), 0, kSize) == m_server.content);
        // Cached now: a file, not a download
        EXPECT_EQ(nullptr, pCache->ensureProgressive(kServer, kUid1, flacHints(kSize)));
    }

    // Like any complete download, also after a restart
    const auto pCache = makeCache();
    EXPECT_EQ(std::optional<QString>(finalPath(kUid1)), pCache->cachedPath(kServer, kUid1));
    EXPECT_EQ(kSize, pCache->usage().readyBytes);
}

TEST_F(ProgressiveDownloadTest, TakesOverADownloadUnderWay) {
    const auto pCache = makeCache();
    CacheTicket* const pTicket = pCache->ensure(
            kServer, kUid1, Priority::Prefetch, flacHints(kSize));
    QSignalSpy ready(pTicket, &CacheTicket::ready);
    ASSERT_TRUE(waitForRequests(1));
    EXPECT_TRUE(m_server.rangeOf(0).isEmpty());
    m_server.answer(0);
    m_server.send(0, 150);
    ASSERT_TRUE(QTest::qWaitFor(
            [&] {
                return QFileInfo(finalPath(kUid1) + QStringLiteral(".part")).size() == 150;
            },
            kWaitMs));

    const std::shared_ptr<ProgressiveDownload> pDownload =
            pCache->ensureProgressive(kServer, kUid1, flacHints(kSize));

    // The same download goes on, progressive, with what it has
    ASSERT_NE(nullptr, pDownload);
    EXPECT_TRUE(m_server.wasAborted(0));
    ASSERT_TRUE(waitForRequests(3));
    EXPECT_EQ(QByteArrayLiteral("bytes=900-999"), m_server.rangeOf(1));
    EXPECT_EQ(QByteArrayLiteral("bytes=150-899"), m_server.rangeOf(2));
    EXPECT_EQ(kEtag1, m_server.ifRangeOf(1));
    EXPECT_TRUE(pDownload->contains(0, 150));
    EXPECT_FALSE(QFileInfo::exists(finalPath(kUid1) + QStringLiteral(".part")));
    m_server.serve(1);
    m_server.serve(2);

    ASSERT_TRUE(QTest::qWaitFor([&] { return !ready.isEmpty(); }, kWaitMs));
    EXPECT_TRUE(bytesOf(finalPath(kUid1), 0, kSize) == m_server.content);
}

// Resuming through the cache: the ranges are kept in crateserver_cache and
// the file of a download nobody holds goes back to its part file.
TEST_F(ProgressiveDownloadTest, ResumesFromPersistedRangesAfterRestart) {
    {
        const auto pCache = makeCache();
        std::shared_ptr<ProgressiveDownload> pDownload =
                pCache->ensureProgressive(kServer, kUid1, flacHints(kSize));
        ASSERT_NE(nullptr, pDownload);
        ASSERT_TRUE(waitForRequests(2));
        m_server.serve(0);
        m_server.serve(1);
        ASSERT_TRUE(waitForRequests(3));
        m_server.answer(2);
        m_server.send(2, 200);
        ASSERT_TRUE(waitForDownloaded(*pDownload, 0, 300));
        ASSERT_TRUE(waitForDownloaded(*pDownload, kSize - kSmallPart, kSmallPart));

        // The last handle goes: the download stops, its file is parked
        pDownload.reset();
        ASSERT_TRUE(QTest::qWaitFor(
                [&] {
                    return QFileInfo::exists(finalPath(kUid1) + QStringLiteral(".part")) &&
                            !QFileInfo::exists(finalPath(kUid1));
                },
                kWaitMs));
        EXPECT_TRUE(m_server.wasAborted(2));
        EXPECT_EQ(0, pCache->usage().activeDownloads);
        EXPECT_FALSE(pCache->cachedPath(kServer, kUid1).has_value());
    }

    const auto pCache = makeCache();
    const std::shared_ptr<ProgressiveDownload> pDownload =
            pCache->ensureProgressive(kServer, kUid1, flacHints(kSize));
    ASSERT_NE(nullptr, pDownload);
    QSignalSpy completed(pDownload.get(), &ProgressiveDownload::completed);
    ASSERT_TRUE(waitForRequests(4));
    EXPECT_EQ(QByteArrayLiteral("bytes=300-899"), m_server.rangeOf(3));
    EXPECT_EQ(kEtag1, m_server.ifRangeOf(3));
    EXPECT_TRUE(pDownload->contains(0, 300));
    EXPECT_TRUE(QFileInfo::exists(finalPath(kUid1)));
    EXPECT_FALSE(QFileInfo::exists(finalPath(kUid1) + QStringLiteral(".part")));
    m_server.serve(3);
    ASSERT_TRUE(QTest::qWaitFor([&] { return !completed.isEmpty(); }, kWaitMs));
    EXPECT_TRUE(bytesOf(finalPath(kUid1), 0, kSize) == m_server.content);
    ASSERT_TRUE(QTest::qWaitFor([&] { return pCache->cachedPath(kServer, kUid1).has_value(); },
            kWaitMs));
}

// The 2 GiB floor holds for a progressive download too: what it still has
// to write must fit (design §9).
TEST_F(ProgressiveDownloadTest, KeepsTwoGiBFree) {
    m_pStorage->free = 2 * kGiB + kSize - 1;
    const auto pCache = makeCache();
    const std::shared_ptr<ProgressiveDownload> pDownload =
            pCache->ensureProgressive(kServer, kUid1, flacHints(kSize));
    ASSERT_NE(nullptr, pDownload);
    CacheTicket* const pTicket = pCache->ensure(kServer, kUid1, Priority::Deck);
    const auto pFailure = std::make_shared<std::optional<Error>>();
    QObject::connect(pTicket, &CacheTicket::failed, pTicket, [pFailure](const Error& error) {
        *pFailure = error;
    });

    ASSERT_TRUE(QTest::qWaitFor([&] { return pFailure->has_value(); }, kWaitMs));
    EXPECT_EQ(Error::Kind::Storage, (*pFailure)->kind);
    EXPECT_EQ(ProgressiveDownload::State::Failed, pDownload->state());
    EXPECT_TRUE(staysAt(0));
    // Nothing of it is left on the disk
    ASSERT_TRUE(QTest::qWaitFor(
            [&] {
                return !QFileInfo::exists(finalPath(kUid1)) &&
                        !QFileInfo::exists(finalPath(kUid1) + QStringLiteral(".part"));
            },
            kWaitMs));
}

TEST_F(ProgressiveDownloadTest, NeverEvictsAnInFlightProgressiveFile) {
    const auto pCache = makeCache(1500);
    const std::shared_ptr<ProgressiveDownload> pDownload =
            pCache->ensureProgressive(kServer, kUid1, flacHints(kSize));
    ASSERT_NE(nullptr, pDownload);
    ASSERT_TRUE(waitForRequests(2));
    m_server.serve(0);
    ASSERT_TRUE(waitForDownloaded(*pDownload, 0, kSmallPart));
    // The tail too: the progressive download's second connection is free
    // then, for the other track
    m_server.serve(1);
    ASSERT_TRUE(waitForDownloaded(*pDownload, kSize - kSmallPart, kSmallPart));

    // Another track over the limit, a lower limit and "Clear cache"
    CacheTicket* const pOther = pCache->ensure(
            kServer, kUid2, Priority::Prefetch, flacHints(kSize));
    QSignalSpy otherReady(pOther, &CacheTicket::ready);
    int otherIndex = -1;
    ASSERT_TRUE(QTest::qWaitFor(
            [&] {
                for (int i = 0; i < m_network.sent.size(); ++i) {
                    if (m_network.sent[i].request.url().path().contains(kUid2)) {
                        otherIndex = i;
                        return true;
                    }
                }
                return false;
            },
            kWaitMs));
    m_server.replyOf(otherIndex)
            ->respond(200,
                    contentOf(kSize, 3),
                    {{QByteArrayLiteral("Content-Length"), QByteArrayLiteral("1000")},
                            {QByteArrayLiteral("ETag"), kEtag2},
                            {QByteArrayLiteral("Content-Type"), QByteArrayLiteral("audio/flac")}});
    ASSERT_TRUE(QTest::qWaitFor([&] { return !otherReady.isEmpty(); }, kWaitMs));
    pCache->setLimitBytes(0);
    pCache->clear();
    EXPECT_FALSE(pCache->remove(kServer, kUid1));

    QTest::qWait(30);
    EXPECT_TRUE(QFileInfo::exists(finalPath(kUid1)));
    EXPECT_EQ(ProgressiveDownload::State::Active, pDownload->state());
    EXPECT_TRUE(pDownload->contains(0, kSmallPart));
}

// Plan F4b, decision 4a: the cap of a server counts stream connections, so
// that the server never sees more than two of ours at once.
TEST_F(ProgressiveDownloadTest, NeverOpensMoreThanTwoStreamsPerServer) {
    const auto pCache = makeCache();
    CacheTicket* const pAutoDj =
            pCache->ensure(kServer, kUid2, Priority::AutoDj, flacHints(kSize));
    QSignalSpy autoDjReady(pAutoDj, &CacheTicket::ready);
    const int autoDj = waitForRequestOf(kUid2);
    ASSERT_EQ(0, autoDj);
    m_server.answer(autoDj);
    m_server.send(autoDj, 100);

    // One connection is left: the head, and the tail only after it
    const std::shared_ptr<ProgressiveDownload> pDownload =
            pCache->ensureProgressive(kServer, kUid1, flacHints(kSize));
    ASSERT_NE(nullptr, pDownload);
    QSignalSpy completed(pDownload.get(), &ProgressiveDownload::completed);
    ASSERT_TRUE(waitForRequests(2));
    EXPECT_EQ(QByteArrayLiteral("bytes=0-99"), m_server.rangeOf(1));
    EXPECT_TRUE(staysAt(2));
    // A third track waits for a connection
    CacheTicket* const pOffline =
            pCache->ensure(kServer, kUid3, Priority::OfflineSet, flacHints(kSize));
    QSignalSpy offlineReady(pOffline, &CacheTicket::ready);
    EXPECT_TRUE(staysAt(2));
    EXPECT_EQ(TrackState::Kind::Queued, pCache->trackState(kServer, kUid3).kind);

    m_server.serve(1);
    ASSERT_TRUE(waitForRequests(3));
    EXPECT_EQ(QByteArrayLiteral("bytes=900-999"), m_server.rangeOf(2));
    EXPECT_TRUE(staysAt(3));
    m_server.serve(2);
    ASSERT_TRUE(waitForRequests(4));
    EXPECT_EQ(QByteArrayLiteral("bytes=100-899"), m_server.rangeOf(3));
    EXPECT_TRUE(staysAt(4));
    EXPECT_EQ(2, openStreams());

    // Auto DJ's download ends: its connection goes to the third track
    m_server.send(autoDj);
    ASSERT_TRUE(QTest::qWaitFor([&] { return !autoDjReady.isEmpty(); }, kWaitMs));
    const int offline = waitForRequestOf(kUid3);
    ASSERT_EQ(4, offline);
    EXPECT_TRUE(staysAt(5));
    m_server.serve(3);
    m_server.serve(offline);

    ASSERT_TRUE(QTest::qWaitFor([&] { return !completed.isEmpty(); }, kWaitMs));
    ASSERT_TRUE(QTest::qWaitFor([&] { return !offlineReady.isEmpty(); }, kWaitMs));
    EXPECT_TRUE(bytesOf(finalPath(kUid1), 0, kSize) == m_server.content);
    EXPECT_EQ(5, m_network.sent.size());
    EXPECT_EQ(2, m_network.maxOpenReplies);
}

// Plan F4b, decision 4a: with no connection free, a seek moves the only one
// a progressive download has; with one free, it takes a second.
TEST_F(ProgressiveDownloadTest, PrioritizeReusesTheOnlyConnectionWhenNoSlotIsFree) {
    const auto pCache = makeCache();
    CacheTicket* const pAutoDj =
            pCache->ensure(kServer, kUid2, Priority::AutoDj, flacHints(kSize));
    QSignalSpy autoDjReady(pAutoDj, &CacheTicket::ready);
    const int autoDj = waitForRequestOf(kUid2);
    ASSERT_EQ(0, autoDj);
    m_server.answer(autoDj);

    const std::shared_ptr<ProgressiveDownload> pDownload =
            pCache->ensureProgressive(kServer, kUid1, flacHints(kSize));
    ASSERT_NE(nullptr, pDownload);
    QSignalSpy completed(pDownload.get(), &ProgressiveDownload::completed);
    ASSERT_TRUE(waitForRequests(2));
    m_server.serve(1);
    ASSERT_TRUE(waitForRequests(3));
    m_server.serve(2);
    ASSERT_TRUE(waitForRequests(4));
    ASSERT_EQ(QByteArrayLiteral("bytes=100-899"), m_server.rangeOf(3));
    m_server.answer(3);
    m_server.send(3, 50);
    ASSERT_TRUE(waitForDownloaded(*pDownload, 100, 50));

    pDownload->prioritize(600);

    // The request is cut and opened again at the seek
    ASSERT_TRUE(waitForRequests(5));
    EXPECT_TRUE(m_server.wasAborted(3));
    EXPECT_EQ(QByteArrayLiteral("bytes=600-899"), m_server.rangeOf(4));
    EXPECT_EQ(kEtag1, m_server.ifRangeOf(4));
    EXPECT_TRUE(staysAt(5));
    EXPECT_EQ(2, openStreams());

    // Auto DJ's connection frees: the part before the seek gets it, and
    // the seek's goes on
    m_server.serve(autoDj);
    ASSERT_TRUE(QTest::qWaitFor([&] { return !autoDjReady.isEmpty(); }, kWaitMs));
    ASSERT_TRUE(waitForRequests(6));
    EXPECT_EQ(QByteArrayLiteral("bytes=150-599"), m_server.rangeOf(5));
    EXPECT_FALSE(m_server.wasAborted(4));
    m_server.serve(4);
    m_server.serve(5);

    ASSERT_TRUE(QTest::qWaitFor([&] { return !completed.isEmpty(); }, kWaitMs));
    EXPECT_TRUE(bytesOf(finalPath(kUid1), 0, kSize) == m_server.content);
    EXPECT_EQ(6, m_network.sent.size());
    EXPECT_EQ(2, m_network.maxOpenReplies);
}

// Plan F4b, decision 4b: a progressive download serves a deck, so with no
// connection free it pauses a background download, the lowest first.
TEST_F(ProgressiveDownloadTest, ProgressivePausesAnOfflineSetDownload) {
    const auto pCache = makeCache();
    CacheTicket* pOffline = nullptr;
    CacheTicket* pPrefetch = nullptr;
    const auto [offline, prefetch] = startBackgroundDownloads(pCache.get(), &pOffline, &pPrefetch);
    ASSERT_FALSE(HasFailure());
    QSignalSpy offlineFailed(pOffline, &CacheTicket::failed);
    QSignalSpy prefetchFailed(pPrefetch, &CacheTicket::failed);

    const std::shared_ptr<ProgressiveDownload> pDownload =
            pCache->ensureProgressive(kServer, kUid1, flacHints(kSize));
    ASSERT_NE(nullptr, pDownload);

    const int head = waitForRequestOf(kUid1);
    ASSERT_EQ(2, head);
    EXPECT_EQ(QByteArrayLiteral("bytes=0-99"), m_server.rangeOf(head));
    EXPECT_TRUE(m_server.wasAborted(offline));
    EXPECT_FALSE(m_server.wasAborted(prefetch));
    EXPECT_TRUE(staysAt(3));
    EXPECT_EQ(2, openStreams());
    // Paused, not cancelled: it waits for its turn and keeps its part file
    QTest::qWait(30);
    EXPECT_TRUE(offlineFailed.isEmpty());
    EXPECT_TRUE(prefetchFailed.isEmpty());
    EXPECT_EQ(TrackState::Kind::Queued, pCache->trackState(kServer, kUid2).kind);
    EXPECT_EQ(TrackState::Kind::Downloading, pCache->trackState(kServer, kUid3).kind);
    EXPECT_EQ(150, QFileInfo(finalPath(kUid2) + QStringLiteral(".part")).size());
    EXPECT_EQ(2, pCache->usage().activeDownloads);
    EXPECT_EQ(1, pCache->usage().queuedDownloads);
}

TEST_F(ProgressiveDownloadTest, PausedDownloadResumesFromItsRange) {
    const auto pCache = makeCache();
    CacheTicket* pOffline = nullptr;
    CacheTicket* pPrefetch = nullptr;
    const auto [offline, prefetch] = startBackgroundDownloads(pCache.get(), &pOffline, &pPrefetch);
    ASSERT_FALSE(HasFailure());
    QSignalSpy offlineReady(pOffline, &CacheTicket::ready);
    QSignalSpy prefetchReady(pPrefetch, &CacheTicket::ready);
    const std::shared_ptr<ProgressiveDownload> pDownload =
            pCache->ensureProgressive(kServer, kUid1, flacHints(kSize));
    ASSERT_NE(nullptr, pDownload);
    QSignalSpy completed(pDownload.get(), &ProgressiveDownload::completed);

    // The deck's download goes through its one connection
    int request = waitForRequestOf(kUid1);
    ASSERT_EQ(2, request);
    m_server.serve(request);
    request = waitForRequestOf(kUid1, request);
    ASSERT_EQ(3, request);
    m_server.serve(request);
    request = waitForRequestOf(kUid1, request);
    ASSERT_EQ(4, request);
    m_server.serve(request);
    ASSERT_TRUE(QTest::qWaitFor([&] { return !completed.isEmpty(); }, kWaitMs));

    // Then the paused download goes on where it was
    const int resumed = waitForRequestOf(kUid2, offline);
    ASSERT_EQ(5, resumed);
    EXPECT_EQ(QByteArrayLiteral("bytes=150-"), m_server.rangeOf(resumed));
    EXPECT_EQ(kEtag1, m_server.ifRangeOf(resumed));
    m_server.serve(resumed);
    m_server.send(prefetch);

    ASSERT_TRUE(QTest::qWaitFor([&] { return !offlineReady.isEmpty(); }, kWaitMs));
    ASSERT_TRUE(QTest::qWaitFor([&] { return !prefetchReady.isEmpty(); }, kWaitMs));
    EXPECT_TRUE(bytesOf(finalPath(kUid2), 0, kSize) == m_server.content);
    EXPECT_TRUE(bytesOf(finalPath(kUid3), 0, kSize) == m_server.content);
    EXPECT_EQ(6, m_network.sent.size());
    EXPECT_EQ(2, m_network.maxOpenReplies);
}

TEST_F(ProgressiveDownloadTest, ProgressiveNeverPausesAutoDjOrDeck) {
    const auto pCache = makeCache();
    CacheTicket* const pAutoDj =
            pCache->ensure(kServer, kUid2, Priority::AutoDj, flacHints(kSize));
    QSignalSpy autoDjReady(pAutoDj, &CacheTicket::ready);
    const int autoDj = waitForRequestOf(kUid2);
    ASSERT_LE(0, autoDj);
    m_server.answer(autoDj);
    CacheTicket* const pDeck = pCache->ensure(kServer, kUid3, Priority::Deck, flacHints(kSize));
    QSignalSpy deckReady(pDeck, &CacheTicket::ready);
    const int deck = waitForRequestOf(kUid3);
    ASSERT_LE(0, deck);
    m_server.answer(deck);

    const std::shared_ptr<ProgressiveDownload> pDownload =
            pCache->ensureProgressive(kServer, kUid1, flacHints(kSize));
    ASSERT_NE(nullptr, pDownload);

    // It waits for its turn
    EXPECT_TRUE(staysAt(2));
    EXPECT_FALSE(m_server.wasAborted(autoDj));
    EXPECT_FALSE(m_server.wasAborted(deck));
    EXPECT_EQ(TrackState::Kind::Queued, pCache->trackState(kServer, kUid1).kind);

    m_server.send(autoDj);
    ASSERT_TRUE(QTest::qWaitFor([&] { return !autoDjReady.isEmpty(); }, kWaitMs));
    const int head = waitForRequestOf(kUid1);
    ASSERT_EQ(2, head);
    EXPECT_EQ(QByteArrayLiteral("bytes=0-99"), m_server.rangeOf(head));
    EXPECT_FALSE(m_server.wasAborted(deck));
    m_server.send(deck);
    ASSERT_TRUE(QTest::qWaitFor([&] { return !deckReady.isEmpty(); }, kWaitMs));
    EXPECT_EQ(2, m_network.maxOpenReplies);
}

// What a paused download still has to write stays taken (#26): the 2 GiB
// floor holds once it resumes.
TEST_F(ProgressiveDownloadTest, PausedDownloadKeepsItsReservation) {
    // Room for the offline set's 850 bytes to come, the prefetch's 1000 and
    // the deck's 1000, less one byte
    m_pStorage->free = 2 * kGiB + 850 + kSize + kSize - 1;
    const auto pCache = makeCache();
    CacheTicket* pOffline = nullptr;
    CacheTicket* pPrefetch = nullptr;
    const auto [offline, prefetch] = startBackgroundDownloads(pCache.get(), &pOffline, &pPrefetch);
    ASSERT_FALSE(HasFailure());
    QSignalSpy offlineFailed(pOffline, &CacheTicket::failed);

    const std::shared_ptr<ProgressiveDownload> pDownload =
            pCache->ensureProgressive(kServer, kUid1, flacHints(kSize));
    ASSERT_NE(nullptr, pDownload);

    ASSERT_TRUE(QTest::qWaitFor(
            [&] { return pDownload->state() == ProgressiveDownload::State::Failed; }, kWaitMs));
    ASSERT_TRUE(pDownload->error().has_value());
    EXPECT_EQ(Error::Kind::Storage, pDownload->error()->kind);
    EXPECT_TRUE(m_server.wasAborted(offline));
    // The paused download is not the one that pays: it goes on
    const int resumed = waitForRequestOf(kUid2, offline);
    ASSERT_LT(offline, resumed);
    EXPECT_EQ(QByteArrayLiteral("bytes=150-"), m_server.rangeOf(resumed));
    EXPECT_TRUE(offlineFailed.isEmpty());
    EXPECT_EQ(2, m_network.maxOpenReplies);
}

// A progressive download that only an offline set waits for is a
// background download too: paused, it keeps its ranges and its file.
TEST_F(ProgressiveDownloadTest, PausedProgressiveDownloadGoesOnWhereItWas) {
    const auto pCache = makeCache();
    CacheTicket* pOffline = nullptr;
    CacheTicket* pPrefetch = nullptr;
    startBackgroundProgressiveDownload(pCache.get(), &pOffline, &pPrefetch);
    ASSERT_FALSE(HasFailure());
    QSignalSpy offlineReady(pOffline, &CacheTicket::ready);
    QSignalSpy offlineFailed(pOffline, &CacheTicket::failed);
    QSignalSpy prefetchReady(pPrefetch, &CacheTicket::ready);

    const std::shared_ptr<ProgressiveDownload> pDownload =
            pCache->ensureProgressive(kServer, kUid1, flacHints(kSize));
    ASSERT_NE(nullptr, pDownload);
    QSignalSpy completed(pDownload.get(), &ProgressiveDownload::completed);

    int request = waitForRequestOf(kUid1);
    ASSERT_EQ(4, request);
    EXPECT_TRUE(m_server.wasAborted(2));
    EXPECT_FALSE(m_server.wasAborted(3));
    EXPECT_EQ(TrackState::Kind::Queued, pCache->trackState(kServer, kUid2).kind);
    // Its file stays where its ticket waits for it
    EXPECT_TRUE(QFileInfo::exists(finalPath(kUid2)));
    m_server.serve(request);
    request = waitForRequestOf(kUid1, request);
    ASSERT_EQ(5, request);
    m_server.serve(request);
    request = waitForRequestOf(kUid1, request);
    ASSERT_EQ(6, request);
    m_server.serve(request);
    ASSERT_TRUE(QTest::qWaitFor([&] { return !completed.isEmpty(); }, kWaitMs));

    // Then only what it is missing
    const int resumed = waitForRequestOf(kUid2, 2);
    ASSERT_EQ(7, resumed);
    EXPECT_EQ(QByteArrayLiteral("bytes=250-899"), m_server.rangeOf(resumed));
    EXPECT_EQ(kEtag1, m_server.ifRangeOf(resumed));
    m_server.serve(resumed);
    m_server.send(3);

    ASSERT_TRUE(QTest::qWaitFor([&] { return !offlineReady.isEmpty(); }, kWaitMs));
    ASSERT_TRUE(QTest::qWaitFor([&] { return !prefetchReady.isEmpty(); }, kWaitMs));
    EXPECT_TRUE(offlineFailed.isEmpty());
    EXPECT_TRUE(bytesOf(finalPath(kUid2), 0, kSize) == m_server.content);
    EXPECT_EQ(8, m_network.sent.size());
    EXPECT_EQ(2, m_network.maxOpenReplies);
}

TEST_F(ProgressiveDownloadTest, PausedProgressiveDownloadIsParkedWhenNobodyWaits) {
    const auto pCache = makeCache();
    CacheTicket* pOffline = nullptr;
    CacheTicket* pPrefetch = nullptr;
    startBackgroundProgressiveDownload(pCache.get(), &pOffline, &pPrefetch);
    ASSERT_FALSE(HasFailure());
    const std::shared_ptr<ProgressiveDownload> pDownload =
            pCache->ensureProgressive(kServer, kUid1, flacHints(kSize));
    ASSERT_NE(nullptr, pDownload);
    ASSERT_EQ(4, waitForRequestOf(kUid1));
    ASSERT_TRUE(m_server.wasAborted(2));

    pOffline->cancel();

    // Like any download nobody waits for: its incomplete file goes back to
    // its part file
    ASSERT_TRUE(QTest::qWaitFor(
            [&] {
                return !QFileInfo::exists(finalPath(kUid2)) &&
                        QFileInfo::exists(finalPath(kUid2) + QStringLiteral(".part"));
            },
            kWaitMs));
    EXPECT_EQ(TrackState::Kind::None, pCache->trackState(kServer, kUid2).kind);
    EXPECT_TRUE(staysAt(5));
}

// Diego, 2026-11-29: a full download for a deck pauses background
// downloads too, like a progressive one.
TEST_F(ProgressiveDownloadTest, FullDeckDownloadPausesAPrefetchDownload) {
    const auto pCache = makeCache();
    CacheTicket* const pAutoDj =
            pCache->ensure(kServer, kUid2, Priority::AutoDj, flacHints(kSize));
    QSignalSpy autoDjReady(pAutoDj, &CacheTicket::ready);
    const int autoDj = waitForRequestOf(kUid2);
    ASSERT_EQ(0, autoDj);
    m_server.answer(autoDj);
    CacheTicket* const pPrefetch =
            pCache->ensure(kServer, kUid3, Priority::Prefetch, flacHints(kSize));
    QSignalSpy prefetchReady(pPrefetch, &CacheTicket::ready);
    QSignalSpy prefetchFailed(pPrefetch, &CacheTicket::failed);
    const int prefetch = waitForRequestOf(kUid3);
    ASSERT_EQ(1, prefetch);
    m_server.answer(prefetch);
    m_server.send(prefetch, 150);
    ASSERT_TRUE(waitForPartSize(kUid3, 150));

    CacheTicket* const pDeck = pCache->ensure(kServer, kUid1, Priority::Deck, flacHints(kSize));
    QSignalSpy deckReady(pDeck, &CacheTicket::ready);

    const int deck = waitForRequestOf(kUid1);
    ASSERT_EQ(2, deck);
    EXPECT_TRUE(m_server.rangeOf(deck).isEmpty());
    EXPECT_TRUE(m_server.wasAborted(prefetch));
    EXPECT_FALSE(m_server.wasAborted(autoDj));
    EXPECT_TRUE(staysAt(3));
    EXPECT_EQ(TrackState::Kind::Queued, pCache->trackState(kServer, kUid3).kind);
    EXPECT_EQ(150, QFileInfo(finalPath(kUid3) + QStringLiteral(".part")).size());

    m_server.serve(deck);
    ASSERT_TRUE(QTest::qWaitFor([&] { return !deckReady.isEmpty(); }, kWaitMs));
    // The prefetch goes on where it was
    const int resumed = waitForRequestOf(kUid3, prefetch);
    ASSERT_EQ(3, resumed);
    EXPECT_EQ(QByteArrayLiteral("bytes=150-"), m_server.rangeOf(resumed));
    EXPECT_EQ(kEtag1, m_server.ifRangeOf(resumed));
    m_server.serve(resumed);
    m_server.send(autoDj);

    ASSERT_TRUE(QTest::qWaitFor([&] { return !prefetchReady.isEmpty(); }, kWaitMs));
    ASSERT_TRUE(QTest::qWaitFor([&] { return !autoDjReady.isEmpty(); }, kWaitMs));
    EXPECT_TRUE(prefetchFailed.isEmpty());
    EXPECT_TRUE(bytesOf(finalPath(kUid3), 0, kSize) == m_server.content);
    EXPECT_EQ(2, m_network.maxOpenReplies);
}

TEST_F(ProgressiveDownloadTest, FullDeckDownloadNeverPausesAutoDj) {
    const auto pCache = makeCache();
    CacheTicket* const pAutoDj =
            pCache->ensure(kServer, kUid2, Priority::AutoDj, flacHints(kSize));
    QSignalSpy autoDjReady(pAutoDj, &CacheTicket::ready);
    const int autoDj = waitForRequestOf(kUid2);
    ASSERT_EQ(0, autoDj);
    m_server.answer(autoDj);
    CacheTicket* const pFirstDeck =
            pCache->ensure(kServer, kUid3, Priority::Deck, flacHints(kSize));
    QSignalSpy firstDeckReady(pFirstDeck, &CacheTicket::ready);
    const int firstDeck = waitForRequestOf(kUid3);
    ASSERT_EQ(1, firstDeck);
    m_server.answer(firstDeck);

    CacheTicket* const pDeck = pCache->ensure(kServer, kUid1, Priority::Deck, flacHints(kSize));
    QSignalSpy deckReady(pDeck, &CacheTicket::ready);

    // It waits for its turn
    EXPECT_TRUE(staysAt(2));
    EXPECT_FALSE(m_server.wasAborted(autoDj));
    EXPECT_FALSE(m_server.wasAborted(firstDeck));
    EXPECT_EQ(TrackState::Kind::Queued, pCache->trackState(kServer, kUid1).kind);

    m_server.send(autoDj);
    ASSERT_TRUE(QTest::qWaitFor([&] { return !autoDjReady.isEmpty(); }, kWaitMs));
    const int deck = waitForRequestOf(kUid1);
    ASSERT_EQ(2, deck);
    EXPECT_FALSE(m_server.wasAborted(firstDeck));
    m_server.serve(deck);
    m_server.send(firstDeck);
    ASSERT_TRUE(QTest::qWaitFor([&] { return !deckReady.isEmpty(); }, kWaitMs));
    ASSERT_TRUE(QTest::qWaitFor([&] { return !firstDeckReady.isEmpty(); }, kWaitMs));
    EXPECT_EQ(2, m_network.maxOpenReplies);
}

} // namespace
