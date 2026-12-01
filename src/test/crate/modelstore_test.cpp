#include "crate/inference/modelstore.h"

#include <gtest/gtest.h>

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QSet>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <memory>

#include "crate/db/crateserverschema.h"
#include "test/crate/fakecratenetwork.h"
#include "test/mixxxdbtest.h"

namespace {

using crate::ModelManifestEntry;
using crate::ModelStore;
using crate::test::FakeNetworkAccessManager;
using crate::test::FakeReply;

const QByteArray kModel = QByteArrayLiteral(
        "ONNX graph bytes of a tiny model, long enough to be split in two.");

ModelManifestEntry entryFor(const QByteArray& content,
        const QString& version = QStringLiteral("1")) {
    ModelManifestEntry entry;
    entry.name = QStringLiteral("tiny-model");
    entry.version = version;
    entry.url = QUrl(QStringLiteral("https://models.crate.test/tiny-model-1.onnx"));
    entry.sha256 = QCryptographicHash::hash(content, QCryptographicHash::Sha256).toHex();
    entry.size = content.size();
    return entry;
}

/// A ZIP-like archive (a NuGet package) with `member` deflated at
/// `dataOffset`, and its manifest entry (ST4.PR4).
struct Archive {
    QByteArray bytes;
    ModelManifestEntry entry;
};

Archive archiveWith(const QByteArray& member, qint64 dataOffset = 1000) {
    // qCompress() is zlib: a 4-byte length, a 2-byte header, the raw deflate
    // stream and a 4-byte checksum. A ZIP member is the raw stream.
    const QByteArray deflated = qCompress(member, 9).mid(6).chopped(4);
    Archive archive;
    archive.bytes = QByteArray(dataOffset, 'z') + deflated + QByteArray(500, 'c');
    archive.entry.name = QStringLiteral("directml");
    archive.entry.version = QStringLiteral("1.15.4");
    archive.entry.url = QUrl(QStringLiteral(
            "https://nuget.crate.test/microsoft.ai.directml.nupkg"));
    archive.entry.fileName = QStringLiteral("DirectML.dll");
    archive.entry.sha256 = QCryptographicHash::hash(member, QCryptographicHash::Sha256).toHex();
    archive.entry.size = member.size();
    archive.entry.archiveMember = crate::ModelArchiveMember{dataOffset, deflated.size()};
    return archive;
}

/// The 206 answer of `archive` to a request for its bytes [first, last].
FakeReply::Headers contentRange(const Archive& archive, qint64 first, qint64 last) {
    return {{"Content-Range",
            QByteArray("bytes ") + QByteArray::number(first) + '-' + QByteArray::number(last) +
                    '/' + QByteArray::number(archive.bytes.size())}};
}

QByteArray readFile(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

class ModelStoreTest : public MixxxDbTest {
  protected:
    ModelStoreTest()
            : MixxxDbTest(true) {
    }

    void SetUp() override {
        ASSERT_TRUE(m_root.isValid());
        ASSERT_TRUE(QDir(m_root.path()).mkpath(QStringLiteral("data")));
        ASSERT_TRUE(crate::db::createCrateServerSchema(dbConnection()));
    }

    QString dataDirectory() const {
        return QDir(m_root.path()).filePath(QStringLiteral("data"));
    }

    std::unique_ptr<ModelStore> makeStore(const QList<ModelManifestEntry>& manifest) {
        ModelStore::Dependencies dependencies;
        dependencies.pDbConnectionPool = dbConnectionPooler();
        dependencies.pNetworkAccessManager = &m_network;
        dependencies.dataDirectory = dataDirectory();
        return std::make_unique<ModelStore>(manifest, dependencies);
    }

    /// Waits for downloadFinished() and returns its arguments: name, path and
    /// error.
    static QList<QVariant> waitForFinished(QSignalSpy* pSpy) {
        if (pSpy->isEmpty()) {
            pSpy->wait(5000);
        }
        if (pSpy->isEmpty()) {
            ADD_FAILURE() << "downloadFinished() was not emitted";
            return {QString(), QString(), QStringLiteral("timeout")};
        }
        return pSpy->takeFirst();
    }

    QTemporaryDir m_root;
    FakeNetworkAccessManager m_network;
};

TEST_F(ModelStoreTest, DownloadsChecksAndKeepsAModel) {
    const ModelManifestEntry entry = entryFor(kModel);
    auto pStore = makeStore({entry});
    QSignalSpy finished(pStore.get(), &ModelStore::downloadFinished);
    EXPECT_TRUE(pStore->installedPath(entry.name).isEmpty());

    pStore->download(entry.name);
    ASSERT_EQ(1, m_network.sent.size());
    EXPECT_EQ(entry.url, m_network.last().request.url());
    EXPECT_FALSE(m_network.last().request.hasRawHeader("Range"));
    m_network.last().pReply->respond(200, kModel);

    const QList<QVariant> result = waitForFinished(&finished);
    EXPECT_EQ(entry.name, result[0].toString());
    EXPECT_TRUE(result[2].toString().isEmpty()) << result[2].toString().toStdString();
    const QString path = result[1].toString();
    EXPECT_TRUE(path.startsWith(pStore->modelsDirectory() + QLatin1Char('/')));
    EXPECT_EQ(kModel, readFile(path));
    EXPECT_EQ(path, pStore->installedPath(entry.name));

    // A restart finds it without the network; a new version needs a download.
    EXPECT_EQ(path, makeStore({entry})->installedPath(entry.name));
    EXPECT_TRUE(makeStore({entryFor(kModel + "v2", QStringLiteral("2"))})
                    ->installedPath(entry.name)
                    .isEmpty());
    EXPECT_EQ(1, m_network.sent.size());
}

TEST_F(ModelStoreTest, RejectsAFileWhoseHashDiffers) {
    const ModelManifestEntry entry = entryFor(kModel);
    auto pStore = makeStore({entry});
    QSignalSpy finished(pStore.get(), &ModelStore::downloadFinished);
    QByteArray tampered = kModel;
    tampered[0] = 'X';

    pStore->download(entry.name);
    m_network.last().pReply->respond(200, tampered);

    const QList<QVariant> result = waitForFinished(&finished);
    EXPECT_TRUE(result[1].toString().isEmpty());
    EXPECT_TRUE(result[2].toString().contains(QStringLiteral("SHA-256")))
            << result[2].toString().toStdString();
    EXPECT_TRUE(pStore->installedPath(entry.name).isEmpty());
    // Nothing is kept: the next attempt starts from the first byte.
    EXPECT_TRUE(QDir(pStore->modelsDirectory()).isEmpty());
}

TEST_F(ModelStoreTest, ResumesAPartialDownload) {
    const ModelManifestEntry entry = entryFor(kModel);
    auto pStore = makeStore({entry});
    QSignalSpy finished(pStore.get(), &ModelStore::downloadFinished);
    const qint64 half = kModel.size() / 2;

    // The transfer breaks after the first half.
    pStore->download(entry.name);
    m_network.last().pReply->respondTruncated(
            200, kModel.left(half), QNetworkReply::RemoteHostClosedError);
    QList<QVariant> result = waitForFinished(&finished);
    EXPECT_FALSE(result[2].toString().isEmpty());
    EXPECT_TRUE(pStore->installedPath(entry.name).isEmpty());

    // The next attempt asks for the rest only.
    pStore->download(entry.name);
    ASSERT_EQ(2, m_network.sent.size());
    EXPECT_EQ(QByteArray("bytes=") + QByteArray::number(half) + '-',
            m_network.last().request.rawHeader("Range"));
    m_network.last().pReply->respond(206,
            kModel.mid(half),
            {{"Content-Range",
                    QByteArray("bytes ") + QByteArray::number(half) + '-' +
                            QByteArray::number(kModel.size() - 1) + '/' +
                            QByteArray::number(kModel.size())}});

    result = waitForFinished(&finished);
    EXPECT_TRUE(result[2].toString().isEmpty()) << result[2].toString().toStdString();
    EXPECT_EQ(kModel, readFile(result[1].toString()));
    EXPECT_EQ(result[1].toString(), pStore->installedPath(entry.name));
}

// ST4.PR4: GPU provider libraries come from inside Microsoft's NuGet
// packages: only the compressed bytes of the one file, inflated and checked.
TEST_F(ModelStoreTest, InstallsAFileFromInsideAnArchive) {
    const QByteArray library = QByteArray("MZ a DirectML library ").repeated(200);
    const Archive archive = archiveWith(library);
    const ModelManifestEntry& entry = archive.entry;
    const qint64 first = entry.archiveMember->dataOffset;
    const qint64 last = first + entry.archiveMember->compressedSize - 1;
    auto pStore = makeStore({entry});
    QSignalSpy finished(pStore.get(), &ModelStore::downloadFinished);

    pStore->download(entry.name);

    ASSERT_EQ(1, m_network.sent.size());
    EXPECT_EQ(QByteArray("bytes=") + QByteArray::number(first) + '-' + QByteArray::number(last),
            m_network.last().request.rawHeader("Range"));
    m_network.last().pReply->respond(206,
            archive.bytes.mid(first, last - first + 1),
            contentRange(archive, first, last));
    const QList<QVariant> result = waitForFinished(&finished);
    EXPECT_TRUE(result[2].toString().isEmpty()) << result[2].toString().toStdString();
    // Under the exact name its loader looks for
    EXPECT_EQ(QDir(pStore->modelsDirectory()).filePath(QStringLiteral("DirectML.dll")),
            result[1].toString());
    EXPECT_EQ(library, readFile(result[1].toString()));
    EXPECT_EQ(result[1].toString(), pStore->installedPath(entry.name));
    // Only the file stays
    EXPECT_EQ(QStringList{QStringLiteral("DirectML.dll")},
            QDir(pStore->modelsDirectory()).entryList(QDir::Files));
}

TEST_F(ModelStoreTest, RejectsAnArchiveMemberWhoseHashDiffers) {
    Archive archive = archiveWith(QByteArray("MZ a DirectML library ").repeated(200));
    archive.entry.sha256 = QByteArray(64, 'a');
    const ModelManifestEntry& entry = archive.entry;
    const qint64 first = entry.archiveMember->dataOffset;
    const qint64 last = first + entry.archiveMember->compressedSize - 1;
    auto pStore = makeStore({entry});
    QSignalSpy finished(pStore.get(), &ModelStore::downloadFinished);

    pStore->download(entry.name);
    m_network.last().pReply->respond(206,
            archive.bytes.mid(first, last - first + 1),
            contentRange(archive, first, last));

    const QList<QVariant> result = waitForFinished(&finished);
    EXPECT_FALSE(result[2].toString().isEmpty());
    EXPECT_TRUE(pStore->installedPath(entry.name).isEmpty());
    EXPECT_TRUE(QDir(pStore->modelsDirectory()).entryList(QDir::Files).isEmpty());
}

TEST_F(ModelStoreTest, ResumesAnArchiveMember) {
    const QByteArray library = QByteArray("MZ a DirectML library ").repeated(200);
    const Archive archive = archiveWith(library);
    const ModelManifestEntry& entry = archive.entry;
    const qint64 first = entry.archiveMember->dataOffset;
    const qint64 last = first + entry.archiveMember->compressedSize - 1;
    const qint64 half = entry.archiveMember->compressedSize / 2;
    auto pStore = makeStore({entry});
    QSignalSpy finished(pStore.get(), &ModelStore::downloadFinished);

    // The transfer breaks after half of the member
    pStore->download(entry.name);
    m_network.last().pReply->respondHeaders(206, contentRange(archive, first, last));
    m_network.last().pReply->sendBody(archive.bytes.mid(first, half));
    m_network.last().pReply->breakOff();
    const QList<QVariant> broken = waitForFinished(&finished);
    EXPECT_FALSE(broken[2].toString().isEmpty());

    pStore->download(entry.name);
    EXPECT_EQ(QByteArray("bytes=") + QByteArray::number(first + half) + '-' +
                    QByteArray::number(last),
            m_network.last().request.rawHeader("Range"));
    m_network.last().pReply->respond(206,
            archive.bytes.mid(first + half, last - first - half + 1),
            contentRange(archive, first + half, last));

    const QList<QVariant> result = waitForFinished(&finished);
    EXPECT_TRUE(result[2].toString().isEmpty()) << result[2].toString().toStdString();
    EXPECT_EQ(library, readFile(result[1].toString()));
}

TEST_F(ModelStoreTest, RefusesTheWholeArchiveForAMember) {
    const Archive archive = archiveWith(QByteArray("MZ a DirectML library ").repeated(200));
    auto pStore = makeStore({archive.entry});
    QSignalSpy finished(pStore.get(), &ModelStore::downloadFinished);

    // The server ignores the Range: hundreds of MB of the package would come
    pStore->download(archive.entry.name);
    m_network.last().pReply->respond(200, archive.bytes);

    const QList<QVariant> result = waitForFinished(&finished);
    EXPECT_FALSE(result[2].toString().isEmpty());
    EXPECT_TRUE(pStore->installedPath(archive.entry.name).isEmpty());
}

TEST_F(ModelStoreTest, StartsOverWhenTheServerIgnoresTheRange) {
    const ModelManifestEntry entry = entryFor(kModel);
    auto pStore = makeStore({entry});
    QSignalSpy finished(pStore.get(), &ModelStore::downloadFinished);
    pStore->download(entry.name);
    m_network.last().pReply->respondTruncated(
            200, QByteArrayLiteral("stale bytes"), QNetworkReply::RemoteHostClosedError);
    waitForFinished(&finished);

    pStore->download(entry.name);
    EXPECT_TRUE(m_network.last().request.hasRawHeader("Range"));
    m_network.last().pReply->respond(200, kModel);

    const QList<QVariant> result = waitForFinished(&finished);
    EXPECT_TRUE(result[2].toString().isEmpty()) << result[2].toString().toStdString();
    EXPECT_EQ(kModel, readFile(result[1].toString()));
}

TEST_F(ModelStoreTest, StopsAFileLargerThanTheManifestSays) {
    const ModelManifestEntry entry = entryFor(kModel);
    auto pStore = makeStore({entry});
    QSignalSpy finished(pStore.get(), &ModelStore::downloadFinished);

    pStore->download(entry.name);
    m_network.last().pReply->respond(200, kModel + kModel);

    const QList<QVariant> result = waitForFinished(&finished);
    EXPECT_FALSE(result[2].toString().isEmpty());
    EXPECT_TRUE(pStore->installedPath(entry.name).isEmpty());
    EXPECT_TRUE(QDir(pStore->modelsDirectory()).isEmpty());
}

TEST_F(ModelStoreTest, NeverStoresOutsideTheDataDirectory) {
    QList<ModelManifestEntry> manifest;
    const QList<std::pair<QString, QString>> escapes = {
            {QStringLiteral("../escaped"), QStringLiteral("1")},
            {QStringLiteral("nested/escaped"), QStringLiteral("1")},
            {m_root.filePath(QStringLiteral("escaped")), QStringLiteral("1")},
            {QStringLiteral("escaped"), QStringLiteral("../../1")},
            {QStringLiteral(".."), QStringLiteral("1")},
    };
    for (const auto& [name, version] : escapes) {
        ModelManifestEntry entry = entryFor(kModel);
        entry.name = name;
        entry.version = version;
        manifest.append(entry);
    }
    // Only HTTPS, and a hash that is a SHA-256.
    ModelManifestEntry plainHttp = entryFor(kModel);
    plainHttp.name = QStringLiteral("plain-http");
    plainHttp.url = QUrl(QStringLiteral("http://models.crate.test/tiny-model-1.onnx"));
    manifest.append(plainHttp);
    ModelManifestEntry badHash = entryFor(kModel);
    badHash.name = QStringLiteral("bad-hash");
    badHash.sha256 = "../../etc";
    manifest.append(badHash);
    auto pStore = makeStore(manifest);
    QSignalSpy finished(pStore.get(), &ModelStore::downloadFinished);

    for (const ModelManifestEntry& entry : std::as_const(manifest)) {
        pStore->download(entry.name);
        const QList<QVariant> result = waitForFinished(&finished);
        EXPECT_EQ(entry.name, result[0].toString());
        EXPECT_FALSE(result[2].toString().isEmpty()) << entry.name.toStdString();
        EXPECT_TRUE(pStore->installedPath(entry.name).isEmpty());
    }

    EXPECT_TRUE(m_network.sent.isEmpty());
    EXPECT_EQ(QStringList({QStringLiteral("data")}),
            QDir(m_root.path()).entryList(QDir::AllEntries | QDir::NoDotAndDotDot));
}

#ifndef Q_OS_WIN
TEST_F(ModelStoreTest, NeverFollowsAModelsLinkOutOfTheDataDirectory) {
    QTemporaryDir outside;
    ASSERT_TRUE(outside.isValid());
    ASSERT_TRUE(QFile::link(outside.path(),
            QDir(dataDirectory()).filePath(QStringLiteral("models"))));
    const ModelManifestEntry entry = entryFor(kModel);
    auto pStore = makeStore({entry});
    QSignalSpy finished(pStore.get(), &ModelStore::downloadFinished);

    pStore->download(entry.name);

    const QList<QVariant> result = waitForFinished(&finished);
    EXPECT_FALSE(result[2].toString().isEmpty());
    EXPECT_TRUE(m_network.sent.isEmpty());
    EXPECT_TRUE(QDir(outside.path()).isEmpty());
}
#endif

TEST_F(ModelStoreTest, KeepsThePartialFileWhenCancelled) {
    const ModelManifestEntry entry = entryFor(kModel);
    auto pStore = makeStore({entry});
    QSignalSpy finished(pStore.get(), &ModelStore::downloadFinished);
    pStore->download(entry.name);
    EXPECT_TRUE(pStore->isDownloading(entry.name));

    pStore->cancel(entry.name);

    EXPECT_FALSE(pStore->isDownloading(entry.name));
    EXPECT_TRUE(m_network.last().pReply->aborted());
    const QList<QVariant> result = waitForFinished(&finished);
    EXPECT_FALSE(result[2].toString().isEmpty());
}

} // namespace

// The separation model of Smart Mix Stems: the htdemucs ONNX export of
// ST4.PR2, published as the release `models-htdemucs-onnx-1` of Crate
// Decks, pinned by its address, SHA-256 and size.
TEST_F(ModelStoreTest, BuiltInManifestPinsTheHtdemucsRelease) {
    const QList<ModelManifestEntry> manifest = ModelStore::builtInManifest();
    ASSERT_FALSE(manifest.isEmpty());
    const ModelManifestEntry& entry = manifest.first();
    EXPECT_EQ(QStringLiteral("htdemucs-onnx"), entry.name);
    EXPECT_EQ(QStringLiteral("1"), entry.version);
    EXPECT_EQ(QUrl(QStringLiteral("https://github.com/thecrateapp/crate-decks/releases/download/"
                                  "models-htdemucs-onnx-1/htdemucs-onnx-1.onnx")),
            entry.url);
    EXPECT_EQ(QByteArrayLiteral(
                      "808790c0f71069e6fa42572bc5b97752add35a49b4c40559098d92bc342d6a08"),
            entry.sha256);
    EXPECT_EQ(174273757, entry.size);
    EXPECT_EQ(crate::kHtdemucsModel, entry.name);
}

// ST4.PR4: the GPU provider libraries that the packages download, never
// bundle, from Microsoft's NuGet packages.
TEST_F(ModelStoreTest, BuiltInManifestPinsTheGpuProviderLibraries) {
    const QList<ModelManifestEntry> manifest = ModelStore::builtInManifest();
    QStringList names;
    for (const ModelManifestEntry& entry : manifest) {
        names.append(entry.name);
        if (entry.name == crate::kHtdemucsModel) {
            continue;
        }
        ASSERT_TRUE(entry.archiveMember.has_value()) << entry.name.toStdString();
        EXPECT_EQ(QStringLiteral("api.nuget.org"), entry.url.host());
        EXPECT_GT(entry.archiveMember->compressedSize, 0);
    }
#if defined(Q_OS_LINUX)
    EXPECT_TRUE(names.contains(crate::kCudaProviderModel));
#elif defined(Q_OS_WIN)
    EXPECT_TRUE(names.contains(crate::kDirectMlModel));
#endif
    EXPECT_EQ(QSet<QString>(names.begin(), names.end()).size(), names.size());
}
