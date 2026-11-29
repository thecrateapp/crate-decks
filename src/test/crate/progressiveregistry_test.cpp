#include "crate/cache/progressiveregistry.h"

#include <gtest/gtest.h>

#include <QDir>
#include <atomic>
#include <memory>
#include <thread>

#include "crate/cache/progressivedownload.h"

namespace {

using crate::cache::isReaderAborted;
using crate::cache::ProgressiveDownload;
using crate::cache::ProgressiveRegistry;
using crate::cache::ReaderAbortScope;

std::shared_ptr<ProgressiveDownload> makeDownload(const QString& path) {
    ProgressiveDownload::Options options;
    options.path = path;
    options.byteLength = 1000;
    return std::make_shared<ProgressiveDownload>(options);
}

class ProgressiveRegistryTest : public testing::Test {
  protected:
    void SetUp() override {
        // A test before may have quit an application (CoreServices)
        crate::cache::resetReadersAbortedForTest();
    }
    void TearDown() override {
        crate::cache::resetReadersAbortedForTest();
    }

    const QString m_path = QDir::temp().filePath(QStringLiteral("srv/0f/track.flac"));
};

TEST_F(ProgressiveRegistryTest, FindsTheDownloadOfAPathInAnyForm) {
    ProgressiveRegistry registry;
    const auto pDownload = makeDownload(m_path);
    registry.add(m_path, pDownload);

    EXPECT_EQ(pDownload, registry.find(m_path));
    EXPECT_EQ(pDownload,
            registry.find(QDir::temp().filePath(QStringLiteral("srv/./0f/../0f/track.flac"))));
    EXPECT_EQ(nullptr, registry.find(QDir::temp().filePath(QStringLiteral("srv/0f/other.flac"))));
    EXPECT_TRUE(registry.isDownloading(m_path));
}

TEST_F(ProgressiveRegistryTest, NeverKeepsADownloadAlive) {
    ProgressiveRegistry registry;
    auto pDownload = makeDownload(m_path);
    registry.add(m_path, pDownload);
    const std::weak_ptr<ProgressiveDownload> weak = pDownload;

    pDownload.reset();

    EXPECT_TRUE(weak.expired());
    EXPECT_EQ(nullptr, registry.find(m_path));
    EXPECT_FALSE(registry.isDownloading(m_path));
}

TEST_F(ProgressiveRegistryTest, RemovesOnlyTheDownloadItIsAskedTo) {
    ProgressiveRegistry registry;
    const auto pFirst = makeDownload(m_path);
    const auto pSecond = makeDownload(m_path);
    registry.add(m_path, pFirst);
    registry.add(m_path, pSecond);

    registry.remove(m_path, pFirst.get());
    EXPECT_EQ(pSecond, registry.find(m_path));

    registry.remove(m_path);
    EXPECT_EQ(nullptr, registry.find(m_path));
}

TEST_F(ProgressiveRegistryTest, AReaderAbortScopeStopsOnlyTheReadsOfItsThread) {
    std::atomic<bool> stop{false};
    std::atomic<int> inScope{-1};
    std::atomic<int> otherThread{-1};
    std::atomic<bool> release{false};
    std::thread reader([&] {
        const ReaderAbortScope scope([&] { return stop.load(); });
        while (!release.load()) {
            inScope = isReaderAborted() ? 1 : 0;
            std::this_thread::yield();
        }
    });
    std::thread other([&] {
        while (!release.load()) {
            otherThread = isReaderAborted() ? 1 : 0;
            std::this_thread::yield();
        }
    });
    while (inScope.load() != 0 || otherThread.load() != 0) {
        std::this_thread::yield();
    }

    stop = true;
    while (inScope.load() != 1) {
        std::this_thread::yield();
    }
    EXPECT_EQ(0, otherThread.load());
    EXPECT_FALSE(isReaderAborted());

    release = true;
    reader.join();
    other.join();
}

TEST_F(ProgressiveRegistryTest, AbortReadersStopsTheReadsOfEveryThread) {
    EXPECT_FALSE(isReaderAborted());
    std::atomic<bool> aborted{false};

    crate::cache::abortReaders();
    std::thread([&] { aborted = isReaderAborted(); }).join();

    EXPECT_TRUE(aborted.load());
    EXPECT_TRUE(isReaderAborted());
}

TEST_F(ProgressiveRegistryTest, ScopesNestAndRestoreTheOuterFlag) {
    const ReaderAbortScope outer([] { return true; });
    {
        const ReaderAbortScope inner([] { return false; });
        EXPECT_FALSE(isReaderAborted());
    }
    EXPECT_TRUE(isReaderAborted());
}

} // namespace
