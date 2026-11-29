#pragma once

#include <gtest/gtest.h>

#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <thread>
#include <vector>

#include "crate/cache/progressivedownload.h"
#include "crate/cache/progressiveregistry.h"
#include "crate/client/crateclient.h"
#include "sources/soundsourceffmpeg.h"
#include "test/crate/fakecratenetwork.h"
#include "test/crate/fakestreamserver.h"
#include "util/samplebuffer.h"

namespace crate::test {

/// Frames per read of readFrames(), as a deck's reader asks for them.
constexpr SINT kProgressiveReadFrames = 4096;

/// Decodes `range` of `pSource` in reads of kProgressiveReadFrames, as long
/// as reads give something. Counts in `pShortReads` the reads that gave
/// fewer frames than asked for.
inline std::vector<CSAMPLE> readFrames(
        mixxx::AudioSource* pSource, mixxx::IndexRange range, int* pShortReads = nullptr) {
    std::vector<CSAMPLE> samples;
    const SINT channels = pSource->getSignalInfo().getChannelCount();
    mixxx::SampleBuffer buffer(kProgressiveReadFrames * channels);
    SINT frame = range.start();
    while (frame < range.end()) {
        const auto chunk = mixxx::IndexRange::forward(
                frame, std::min(kProgressiveReadFrames, range.end() - frame));
        const mixxx::ReadableSampleFrames read =
                pSource->readSampleFrames(mixxx::WritableSampleFrames(chunk,
                        mixxx::SampleBuffer::WritableSlice(
                                buffer.data(), chunk.length() * channels)));
        const auto readRange = read.frameIndexRange();
        if (readRange.length() < chunk.length() && pShortReads) {
            ++*pShortReads;
        }
        if (readRange.empty()) {
            break;
        }
        samples.insert(samples.end(),
                read.readableData(),
                read.readableData() + readRange.length() * channels);
        frame = readRange.end();
    }
    return samples;
}

/// What FFmpeg decodes of the whole file at `path` in `range` (all of it
/// by default): what a progressive read must give.
inline std::vector<CSAMPLE> decodeWholeFile(
        const QString& path, const std::optional<mixxx::IndexRange>& range = std::nullopt) {
    mixxx::SoundSourceFFmpeg source(QUrl::fromLocalFile(path));
    if (source.open(mixxx::AudioSource::OpenMode::Strict) !=
            mixxx::AudioSource::OpenResult::Succeeded) {
        ADD_FAILURE() << "FFmpeg cannot open " << path.toStdString();
        return {};
    }
    return readFrames(&source, range.value_or(source.frameIndexRange()));
}

/// Progressive downloads of local files, from a simulated Crate server
/// whose answers the test sends at the pace it wants (StreamServer::pump()).
/// The downloads run on the calling thread (the main thread), like
/// AudioCache's, and write into a temporary directory.
class ProgressiveTestServer {
  public:
    static constexpr qint64 kKiB = 1024;
    static constexpr int kWaitMs = 10000;

    ProgressiveTestServer() {
        ClientOptions options;
        options.deviceFingerprint = QStringLiteral("install-1");
        options.schedule = m_scheduler.function();
        options.random = [] { return 0.5; };
        m_pClient = std::make_unique<Client>(
                QUrl(QStringLiteral("https://crate.test/base")), &m_network, options);
        m_pClient->setTokenSource(&m_tokens);
    }
    ~ProgressiveTestServer() {
        // Before the network and the client they use
        m_downloads.clear();
    }
    ProgressiveTestServer(const ProgressiveTestServer&) = delete;
    ProgressiveTestServer& operator=(const ProgressiveTestServer&) = delete;

    StreamServer& server() {
        return m_server;
    }
    FakeNetworkAccessManager& network() {
        return m_network;
    }

    /// Where a download of a file named `name` writes.
    QString targetPath(const QString& name) const {
        return m_dir.filePath(name);
    }

    /// Starts the download of `sourcePath`, served as the file `name` of the
    /// temporary directory, with a head and a tail of the given sizes.
    std::shared_ptr<cache::ProgressiveDownload> start(const QString& sourcePath,
            const QString& name,
            qint64 headBytes,
            qint64 tailBytes) {
        QFile source(sourcePath);
        if (!source.open(QIODevice::ReadOnly)) {
            ADD_FAILURE() << "Cannot read " << sourcePath.toStdString();
            return nullptr;
        }
        m_server.content = source.readAll();
        cache::ProgressiveDownload::Options options;
        options.path = targetPath(name);
        options.streamPath = QStringLiteral("/api/tracks/by-entity/") + QFileInfo(name).baseName() +
                QStringLiteral("/stream");
        options.client = [this] { return m_pClient.get(); };
        options.byteLength = m_server.content.size();
        options.headBytes = headBytes;
        options.tailBytes = tailBytes;
        options.nearBytes = 64 * kKiB;
        options.persistIntervalMs = 50;
        auto pDownload = std::make_shared<cache::ProgressiveDownload>(options);
        m_downloads.push_back(pDownload);
        pDownload->start();
        return pDownload;
    }

    /// Sends the head and the tail of the file whole, and nothing else.
    bool serveHeadAndTail(const cache::ProgressiveDownload& download,
            qint64 headBytes,
            qint64 tailBytes) {
        const qint64 size = m_server.content.size();
        const auto isHeadOrTail = [headBytes, tailBytes, size](qint64 start, qint64 end) {
            return (start == 0 && end <= headBytes) || (end == size && start >= size - tailBytes);
        };
        return QTest::qWaitFor(
                [&] {
                    m_server.pump(-1, isHeadOrTail);
                    return download.contains(0, std::min(headBytes, size)) &&
                            download.contains(size - std::min(tailBytes, size),
                                    std::min(tailBytes, size));
                },
                kWaitMs);
    }

    /// Sends only the head of the file.
    bool serveHead(const cache::ProgressiveDownload& download, qint64 headBytes) {
        const auto isHead = [headBytes](qint64 start, qint64 end) {
            return start == 0 && end <= headBytes;
        };
        return QTest::qWaitFor(
                [&] {
                    m_server.pump(-1, isHead);
                    return download.contains(0, headBytes);
                },
                kWaitMs);
    }

    /// Sends `bytesPerTick` of every open request every `tickMs` until
    /// `done` says so, for at most `timeoutMs`.
    bool pumpUntil(const std::function<bool()>& done,
            qint64 bytesPerTick,
            int tickMs = 2,
            int timeoutMs = kWaitMs) {
        const auto deadline =
                std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
        while (!done()) {
            if (std::chrono::steady_clock::now() > deadline) {
                return false;
            }
            m_server.watch();
            m_server.pump(bytesPerTick);
            QTest::qWait(tickMs);
        }
        return true;
    }

  private:
    QTemporaryDir m_dir;
    FakeNetworkAccessManager m_network;
    FakeScheduler m_scheduler;
    FakeTokenSource m_tokens;
    std::unique_ptr<Client> m_pClient;
    StreamServer m_server{&m_network, QByteArray(), QByteArrayLiteral("\"e1\"")};
    std::vector<std::shared_ptr<cache::ProgressiveDownload>> m_downloads;
};

/// A thread that reads progressive files, with an abort flag of its own
/// (crate::cache::ReaderAbortScope) that abort() raises.
class ReaderThread {
  public:
    explicit ReaderThread(std::function<void()> work)
            : m_thread([this, work = std::move(work)] {
                  const cache::ReaderAbortScope scope([this] { return m_aborted.load(); });
                  work();
                  m_doneAt = std::chrono::steady_clock::now();
                  m_done = true;
              }) {
    }
    ~ReaderThread() {
        abort();
        m_thread.join();
    }
    ReaderThread(const ReaderThread&) = delete;
    ReaderThread& operator=(const ReaderThread&) = delete;

    void abort() {
        m_aborted = true;
    }
    bool isDone() const {
        return m_done.load();
    }
    /// Runs the event loop until the work is done, for at most `ms`.
    bool waitDone(int ms = ProgressiveTestServer::kWaitMs) const {
        return QTest::qWaitFor([this] { return isDone(); }, ms);
    }
    /// When the work ended; once isDone().
    std::chrono::steady_clock::time_point doneAt() const {
        return m_doneAt;
    }

  private:
    std::atomic<bool> m_aborted{false};
    std::atomic<bool> m_done{false};
    std::chrono::steady_clock::time_point m_doneAt;
    std::thread m_thread;
};

} // namespace crate::test
