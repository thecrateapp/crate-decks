#include "crate/inference/modelstore.h"

#include <zlib.h>

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QRegularExpression>
#include <QSqlError>
#include <QSqlQuery>
#include <QTimer>
#include <QtConcurrentRun>
#include <array>
#include <optional>

#include "util/db/dbconnectionpooled.h"
#include "util/logger.h"

namespace crate {

namespace {

const mixxx::Logger kLogger("crate::ModelStore");

const QString kModelsDirectoryName = QStringLiteral("models");
const QString kPartSuffix = QStringLiteral(".part");
// Names and versions end up in file names: no separators, no leading dot.
const QRegularExpression kSafeName(QStringLiteral("^[a-z0-9][a-z0-9._-]{0,63}$"));
// Exact names of provider libraries have capitals ("DirectML.dll")
const QRegularExpression kSafeFileName(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9._-]{0,150}$"));
const QRegularExpression kSafeSuffix(QStringLiteral("^[a-z0-9]{1,8}$"));
const QRegularExpression kSha256(QStringLiteral("^[0-9a-f]{64}$"));
const QRegularExpression kContentRange(QStringLiteral("^bytes ([0-9]+)-([0-9]+)/([0-9]+|\\*)$"));
const QString kInflatingSuffix = QStringLiteral(".inflating");
constexpr int kTransferTimeoutMs = 30000;
constexpr qint64 kHashChunkBytes = 1024 * 1024;

/// Why the entry cannot be downloaded, or empty if it can.
QString validationError(const ModelManifestEntry& entry) {
    if (!kSafeName.match(entry.name).hasMatch()) {
        return QStringLiteral("Invalid model name");
    }
    if (!kSafeName.match(entry.version).hasMatch()) {
        return QStringLiteral("Invalid model version");
    }
    if (!entry.url.isValid() || entry.url.scheme() != QLatin1String("https") ||
            entry.url.host().isEmpty()) {
        return QStringLiteral("The model address is not HTTPS");
    }
    if (!kSha256.match(QString::fromLatin1(entry.sha256).toLower()).hasMatch()) {
        return QStringLiteral("Invalid model SHA-256");
    }
    if (entry.size <= 0) {
        return QStringLiteral("Invalid model size");
    }
    if (!entry.fileName.isEmpty() && !kSafeFileName.match(entry.fileName).hasMatch()) {
        return QStringLiteral("Invalid model file name");
    }
    if (entry.archiveMember &&
            (entry.archiveMember->dataOffset < 0 || entry.archiveMember->compressedSize <= 0)) {
        return QStringLiteral("Invalid place in the archive");
    }
    return QString();
}

/// The bytes that a download of the entry fetches: the compressed member
/// of an archive, or the whole file.
qint64 downloadSize(const ModelManifestEntry& entry) {
    return entry.archiveMember ? entry.archiveMember->compressedSize : entry.size;
}

/// `<name>-<version>` plus the suffix of the address, e.g.
/// "htdemucs-onnx-1.onnx". Only for a valid entry.
QString fileNameFor(const ModelManifestEntry& entry) {
    if (!entry.fileName.isEmpty()) {
        return entry.fileName;
    }
    const QString suffix = QFileInfo(entry.url.path()).suffix().toLower();
    QString fileName = entry.name + QLatin1Char('-') + entry.version;
    if (kSafeSuffix.match(suffix).hasMatch()) {
        fileName += QLatin1Char('.') + suffix;
    }
    return fileName;
}

/// The SHA-256 of the file in lowercase hexadecimal, or empty if it cannot
/// be read. Runs on a worker thread.
QByteArray sha256OfFile(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return QByteArray();
    }
    QCryptographicHash hash(QCryptographicHash::Sha256);
    while (!file.atEnd()) {
        const QByteArray chunk = file.read(kHashChunkBytes);
        if (chunk.isEmpty()) {
            return QByteArray();
        }
        hash.addData(chunk);
    }
    return hash.result().toHex();
}

/// A downloaded file, checked on a worker thread.
struct CheckedFile {
    /// The file to install: the download itself, or the member inflated
    /// from it.
    QString path;
    QByteArray sha256;
    qint64 size = 0;
    /// Why it could not be read or inflated.
    QString error;
};

CheckedFile checkDownload(const QString& partPath) {
    CheckedFile checked;
    checked.path = partPath;
    checked.sha256 = sha256OfFile(partPath);
    checked.size = QFileInfo(partPath).size();
    if (checked.sha256.isEmpty()) {
        checked.error = QStringLiteral("Cannot read %1").arg(partPath);
    }
    return checked;
}

/// Inflates the raw deflate stream in `partPath` to `outputPath`, hashing
/// what it writes, and stops beyond `maxSize` bytes. Runs on a worker
/// thread.
CheckedFile inflateDownload(const QString& partPath, const QString& outputPath, qint64 maxSize) {
    CheckedFile checked;
    checked.path = outputPath;
    QFile input(partPath);
    QFile output(outputPath);
    if (!input.open(QIODevice::ReadOnly) ||
            !output.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        checked.error = QStringLiteral("Cannot inflate %1").arg(partPath);
        return checked;
    }
    z_stream stream{};
    // Negative window bits: a raw deflate stream, as in a ZIP archive
    if (inflateInit2(&stream, -MAX_WBITS) != Z_OK) {
        checked.error = QStringLiteral("Cannot inflate %1").arg(partPath);
        return checked;
    }
    QCryptographicHash hash(QCryptographicHash::Sha256);
    std::array<char, 256 * 1024> buffer;
    int status = Z_OK;
    while (status != Z_STREAM_END && checked.error.isEmpty()) {
        QByteArray chunk = input.read(kHashChunkBytes);
        if (chunk.isEmpty()) {
            checked.error = QStringLiteral("The compressed file ends too soon");
            break;
        }
        stream.next_in = reinterpret_cast<Bytef*>(chunk.data());
        stream.avail_in = static_cast<uInt>(chunk.size());
        do {
            stream.next_out = reinterpret_cast<Bytef*>(buffer.data());
            stream.avail_out = static_cast<uInt>(buffer.size());
            status = inflate(&stream, Z_NO_FLUSH);
            if (status != Z_OK && status != Z_STREAM_END) {
                checked.error = QStringLiteral("The compressed file is damaged");
                break;
            }
            const qint64 produced = static_cast<qint64>(buffer.size() - stream.avail_out);
            checked.size += produced;
            if (checked.size > maxSize) {
                checked.error = QStringLiteral("The file is larger than the manifest says");
                break;
            }
            hash.addData(QByteArrayView(buffer.data(), produced));
            if (output.write(buffer.data(), produced) != produced) {
                checked.error = QStringLiteral("Cannot write %1").arg(outputPath);
                break;
            }
        } while (stream.avail_out == 0 && status != Z_STREAM_END);
    }
    inflateEnd(&stream);
    output.close();
    if (!checked.error.isEmpty()) {
        QFile::remove(outputPath);
        return checked;
    }
    checked.sha256 = hash.result().toHex();
    return checked;
}

struct InstalledModel {
    QString version;
    QString fileName;
    QByteArray sha256;
    qint64 bytes = 0;
};

std::optional<InstalledModel> loadInstalledModel(
        const QSqlDatabase& database, const QString& name) {
    QSqlQuery query(database);
    query.prepare(QStringLiteral(
            "SELECT version, file_name, sha256, bytes FROM crateserver_models WHERE name = :name"));
    query.bindValue(QStringLiteral(":name"), name);
    if (!query.exec()) {
        kLogger.warning() << "Cannot read the installed models:" << query.lastError().text();
        return std::nullopt;
    }
    if (!query.next()) {
        return std::nullopt;
    }
    InstalledModel model;
    model.version = query.value(0).toString();
    model.fileName = query.value(1).toString();
    model.sha256 = query.value(2).toString().toLatin1();
    model.bytes = query.value(3).toLongLong();
    return model;
}

bool saveInstalledModel(const QSqlDatabase& database,
        const ModelManifestEntry& entry,
        const QString& fileName) {
    QSqlQuery query(database);
    query.prepare(QStringLiteral(
            "INSERT OR REPLACE INTO crateserver_models "
            "(name, version, file_name, sha256, bytes, installed_at) "
            "VALUES (:name, :version, :file_name, :sha256, :bytes, :installed_at)"));
    query.bindValue(QStringLiteral(":name"), entry.name);
    query.bindValue(QStringLiteral(":version"), entry.version);
    query.bindValue(QStringLiteral(":file_name"), fileName);
    query.bindValue(QStringLiteral(":sha256"), QString::fromLatin1(entry.sha256).toLower());
    query.bindValue(QStringLiteral(":bytes"), entry.size);
    query.bindValue(QStringLiteral(":installed_at"),
            QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    if (!query.exec()) {
        kLogger.warning() << "Cannot record the model" << entry.name << ':'
                          << query.lastError().text();
        return false;
    }
    return true;
}

} // namespace

struct ModelStore::Download {
    /// Tells this download from a later one of the same model.
    quint64 id = 0;
    ModelManifestEntry entry;
    QString partPath;
    QFile file;
    QPointer<QNetworkReply> pReply;
    /// Bytes of the partial file before this transfer.
    qint64 offset = 0;
    qint64 received = 0;
    bool statusChecked = false;
    /// The answer is an HTTP error: its body is not the model.
    bool ignoreBody = false;
    /// The partial file is wrong and goes away with the failure.
    bool discardPart = false;
    QString error;
};

QList<ModelManifestEntry> ModelStore::builtInManifest() {
    // The htdemucs ONNX export of ST4.PR2, a release asset of Decks
    // with its attribution and the note on its training data
    // (htdemucs-onnx-1.NOTICE beside it)
    ModelManifestEntry htdemucs;
    htdemucs.name = kHtdemucsModel;
    htdemucs.version = QStringLiteral("1");
    htdemucs.url = QUrl(QStringLiteral(
            "https://github.com/thecrateapp/crate-decks/releases/download/"
            "models-htdemucs-onnx-1/htdemucs-onnx-1.onnx"));
    htdemucs.sha256 = QByteArrayLiteral(
            "808790c0f71069e6fa42572bc5b97752add35a49b4c40559098d92bc342d6a08");
    htdemucs.size = 174273757;
    QList<ModelManifestEntry> manifest{htdemucs};
#if defined(Q_OS_LINUX)
    // ONNX Runtime's CUDA provider library (MIT), from Microsoft's NuGet
    // package of the GPU build that matches the bundled ONNX Runtime
    // (1.31.1). Only when the system has CUDA 13 and cuDNN 9 (ST4.PR4).
    ModelManifestEntry cuda;
    cuda.name = kCudaProviderModel;
    cuda.version = QStringLiteral("1.31.1");
    cuda.url = QUrl(QStringLiteral(
            "https://api.nuget.org/v3-flatcontainer/microsoft.ml.onnxruntime.gpu.linux/"
            "1.31.1/microsoft.ml.onnxruntime.gpu.linux.1.31.1.nupkg"));
    cuda.fileName = QStringLiteral("libonnxruntime_providers_cuda.so");
    cuda.archiveMember = ModelArchiveMember{13098037, 231296218};
    cuda.sha256 = QByteArrayLiteral(
            "4aef328b5256ed7479ef268d5a2a157bbd64f691bdf78759a2b365f4348dd5d2");
    cuda.size = 284011000;
    manifest.append(cuda);
#elif defined(Q_OS_WIN)
    // DirectML.dll from Microsoft's NuGet package, the version that the
    // bundled ONNX Runtime DirectML build (1.24.4) depends on. Only after a
    // question (ST4.PR4).
    ModelManifestEntry directMl;
    directMl.name = kDirectMlModel;
    directMl.version = QStringLiteral("1.15.4");
    directMl.url = QUrl(QStringLiteral(
            "https://api.nuget.org/v3-flatcontainer/microsoft.ai.directml/"
            "1.15.4/microsoft.ai.directml.1.15.4.nupkg"));
    directMl.fileName = QStringLiteral("DirectML.dll");
    directMl.archiveMember = ModelArchiveMember{142873434, 9332741};
    directMl.sha256 = QByteArrayLiteral(
            "9c9e6d822561c6c41b90e6994b3e8857cf1d66dbfb1e0c4c799c7c89b4e92da1");
    directMl.size = 18527776;
    manifest.append(directMl);
#endif
    return manifest;
}

ModelStore::ModelStore(const QList<ModelManifestEntry>& manifest,
        const Dependencies& dependencies,
        QObject* parent)
        : QObject(parent),
          m_manifest(manifest),
          m_dependencies(dependencies) {
}

ModelStore::~ModelStore() {
    for (const auto& [name, pDownload] : m_downloads) {
        if (pDownload->pReply) {
            pDownload->pReply->disconnect(this);
            pDownload->pReply->abort();
            pDownload->pReply->deleteLater();
        }
    }
}

QString ModelStore::modelsDirectory() const {
    return QDir::cleanPath(QDir(m_dependencies.dataDirectory).filePath(kModelsDirectoryName));
}

QString ModelStore::installedPath(const QString& name) const {
    const ModelManifestEntry* pEntry = findEntry(name);
    if (!pEntry || !validationError(*pEntry).isEmpty()) {
        return QString();
    }
    const std::optional<InstalledModel> installed = loadInstalledModel(database(), name);
    const QString fileName = fileNameFor(*pEntry);
    // The stored file name is never trusted: it must be the one the manifest
    // gives.
    if (!installed || installed->version != pEntry->version ||
            installed->sha256 != pEntry->sha256.toLower() || installed->fileName != fileName ||
            installed->bytes != pEntry->size) {
        return QString();
    }
    const QString path = QDir(modelsDirectory()).filePath(fileName);
    // The hash was checked when it was installed; reading 170 MB again on
    // every start is too slow. The size still catches a truncated file.
    const QFileInfo info(path);
    if (!info.isFile() || info.isSymLink() || info.size() != pEntry->size) {
        return QString();
    }
    return path;
}

bool ModelStore::isDownloading(const QString& name) const {
    return m_downloads.find(name) != m_downloads.end();
}

void ModelStore::download(const QString& name) {
    if (isDownloading(name)) {
        return;
    }
    const ModelManifestEntry* pEntry = findEntry(name);
    if (!pEntry) {
        finish(name, QString(), QStringLiteral("Unknown model"));
        return;
    }
    const QString invalid = validationError(*pEntry);
    if (!invalid.isEmpty()) {
        finish(name, QString(), invalid);
        return;
    }
    const QString installed = installedPath(name);
    if (!installed.isEmpty()) {
        finish(name, installed, QString());
        return;
    }
    // Files go only to the models directory of the data directory, which
    // must not lead elsewhere through a link.
    const QString dataDirectory = QFileInfo(m_dependencies.dataDirectory).canonicalFilePath();
    if (m_dependencies.dataDirectory.isEmpty() || !QDir().mkpath(modelsDirectory()) ||
            dataDirectory.isEmpty() ||
            QFileInfo(modelsDirectory()).canonicalFilePath() !=
                    QDir(dataDirectory).filePath(kModelsDirectoryName)) {
        kLogger.warning() << "Refusing to store models in" << modelsDirectory();
        finish(name,
                QString(),
                QStringLiteral(
                        "The models directory is not in the data directory"));
        return;
    }

    auto pDownload = std::make_unique<Download>();
    pDownload->id = ++m_lastDownloadId;
    pDownload->entry = *pEntry;
    pDownload->partPath = QDir(modelsDirectory()).filePath(fileNameFor(*pEntry) + kPartSuffix);
    const QFileInfo part(pDownload->partPath);
    if (part.isSymLink() || (part.exists() && !part.isFile())) {
        QFile::remove(pDownload->partPath);
    }
    // Stat the part file again: the check above may have removed it
    const QFileInfo partLeft(pDownload->partPath);
    pDownload->offset = partLeft.exists() ? partLeft.size() : 0;
    if (pDownload->offset > downloadSize(*pEntry)) {
        pDownload->offset = 0;
    }
    pDownload->file.setFileName(pDownload->partPath);
    if (!pDownload->file.open(pDownload->offset > 0 ? QIODevice::WriteOnly | QIODevice::Append
                                                    : QIODevice::WriteOnly | QIODevice::Truncate)) {
        finish(name,
                QString(),
                QStringLiteral("Cannot write %1: %2")
                        .arg(pDownload->partPath, pDownload->file.errorString()));
        return;
    }
    Download* const pStarted = pDownload.get();
    m_downloads.emplace(name, std::move(pDownload));
    if (pStarted->offset == downloadSize(*pEntry)) {
        // Downloaded in an earlier run, not checked yet.
        pStarted->file.close();
        verify(pStarted);
        return;
    }

    QNetworkRequest request(pEntry->url);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
            QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setTransferTimeout(kTransferTimeoutMs);
    if (pEntry->archiveMember) {
        // Only the member's compressed bytes, from where the partial file
        // ends
        const qint64 first = pEntry->archiveMember->dataOffset + pStarted->offset;
        const qint64 last =
                pEntry->archiveMember->dataOffset + pEntry->archiveMember->compressedSize - 1;
        request.setRawHeader("Range",
                QByteArrayLiteral("bytes=") + QByteArray::number(first) + '-' +
                        QByteArray::number(last));
    } else if (pStarted->offset > 0) {
        request.setRawHeader("Range",
                QByteArrayLiteral("bytes=") + QByteArray::number(pStarted->offset) + '-');
    }
    kLogger.info() << "Downloading the model" << name << pEntry->version << "from"
                   << pEntry->url.toDisplayString() << "at byte" << pStarted->offset;
    pStarted->pReply = m_dependencies.pNetworkAccessManager->get(request);
    connect(pStarted->pReply.data(), &QNetworkReply::readyRead, this, [this, pStarted] {
        onReadyRead(pStarted);
    });
    connect(pStarted->pReply.data(), &QNetworkReply::finished, this, [this, pStarted] {
        onReplyFinished(pStarted);
    });
}

void ModelStore::cancel(const QString& name) {
    const auto it = m_downloads.find(name);
    if (it == m_downloads.end()) {
        return;
    }
    QNetworkReply* const pReply = it->second->pReply;
    if (pReply) {
        pReply->disconnect(this);
        pReply->abort();
        pReply->deleteLater();
    }
    finish(name, QString(), QStringLiteral("Cancelled"));
}

const ModelManifestEntry* ModelStore::findEntry(const QString& name) const {
    for (const ModelManifestEntry& entry : m_manifest) {
        if (entry.name == name) {
            return &entry;
        }
    }
    return nullptr;
}

void ModelStore::onReadyRead(Download* pDownload) {
    QNetworkReply* const pReply = pDownload->pReply;
    if (!pDownload->statusChecked) {
        pDownload->statusChecked = true;
        const int status = pReply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const std::optional<ModelArchiveMember>& member = pDownload->entry.archiveMember;
        if (status == 206) {
            const QRegularExpressionMatch range = kContentRange.match(
                    QString::fromLatin1(pReply->rawHeader("Content-Range")));
            // The total is the archive's, which the manifest does not pin
            const bool totalMatches = range.hasMatch() &&
                    (member || range.captured(3) == QLatin1String("*") ||
                            range.captured(3).toLongLong() == pDownload->entry.size);
            const qint64 firstExpected =
                    (member ? member->dataOffset : 0) + pDownload->offset;
            if (!range.hasMatch() || range.captured(1).toLongLong() != firstExpected ||
                    !totalMatches) {
                pDownload->error = QStringLiteral("The server sent another part of the file");
                pDownload->discardPart = true;
                pReply->abort();
                return;
            }
        } else if (status == 200 && member) {
            // The whole archive would come, hundreds of MB of it
            pDownload->error = QStringLiteral("The server does not send parts of the archive");
            pReply->abort();
            return;
        } else if (status == 200) {
            if (pDownload->offset > 0) {
                // The server ignored the Range: the whole file comes again.
                pDownload->file.resize(0);
                pDownload->offset = 0;
            }
        } else {
            pDownload->ignoreBody = true;
        }
    }
    const QByteArray data = pReply->readAll();
    if (pDownload->ignoreBody) {
        return;
    }
    if (pDownload->offset + pDownload->received + data.size() > downloadSize(pDownload->entry)) {
        pDownload->error = QStringLiteral("The file is larger than the manifest says");
        pDownload->discardPart = true;
        pReply->abort();
        return;
    }
    if (pDownload->file.write(data) != data.size()) {
        pDownload->error = QStringLiteral("Cannot write %1: %2")
                                   .arg(pDownload->partPath, pDownload->file.errorString());
        pReply->abort();
        return;
    }
    pDownload->received += data.size();
    emit downloadProgress(pDownload->entry.name,
            pDownload->offset + pDownload->received,
            downloadSize(pDownload->entry));
}

void ModelStore::onReplyFinished(Download* pDownload) {
    QNetworkReply* const pReply = pDownload->pReply;
    // Nothing more from this reply, even if it reports finished twice.
    pReply->disconnect(this);
    pReply->deleteLater();
    if (pReply->bytesAvailable() > 0 && pDownload->error.isEmpty()) {
        onReadyRead(pDownload);
    }
    pDownload->file.close();

    const int status = pReply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const qint64 bytes = pDownload->offset + pDownload->received;
    QString error = pDownload->error;
    if (error.isEmpty() && status == 416) {
        // The partial file does not fit the file on the server.
        pDownload->discardPart = true;
        error = QStringLiteral("The server refused to resume the download");
    } else if (error.isEmpty() && pReply->error() != QNetworkReply::NoError) {
        error = QStringLiteral("The download failed: %1").arg(pReply->errorString());
    } else if (error.isEmpty() && status != 200 && status != 206) {
        error = QStringLiteral("The download failed with HTTP %1").arg(status);
    } else if (error.isEmpty() && bytes != downloadSize(pDownload->entry)) {
        error = QStringLiteral("The download stopped at %1 of %2 bytes")
                        .arg(bytes)
                        .arg(downloadSize(pDownload->entry));
    }
    if (!error.isEmpty()) {
        if (pDownload->discardPart) {
            QFile::remove(pDownload->partPath);
        }
        // Otherwise the partial file stays for the next attempt to resume.
        finish(pDownload->entry.name, QString(), error);
        return;
    }
    verify(pDownload);
}

void ModelStore::verify(Download* pDownload) {
    const QString name = pDownload->entry.name;
    const quint64 id = pDownload->id;
    auto* const pWatcher = new QFutureWatcher<CheckedFile>(this);
    connect(pWatcher, &QFutureWatcherBase::finished, this, [this, pWatcher, name, id] {
        pWatcher->deleteLater();
        const CheckedFile checked = pWatcher->result();
        const auto it = m_downloads.find(name);
        if (it == m_downloads.end() || it->second->id != id) {
            // Cancelled while checking.
            if (checked.path.endsWith(kInflatingSuffix)) {
                QFile::remove(checked.path);
            }
            return;
        }
        const Download* const pChecked = it->second.get();
        if (!checked.error.isEmpty()) {
            // An archive member that does not inflate is a wrong download
            if (pChecked->entry.archiveMember) {
                QFile::remove(pChecked->partPath);
            }
            finish(name, QString(), checked.error);
            return;
        }
        if (checked.sha256 != pChecked->entry.sha256.toLower() ||
                checked.size != pChecked->entry.size) {
            kLogger.warning() << "The model" << name << "has" << checked.size
                              << "bytes and the SHA-256" << checked.sha256 << "and not"
                              << pChecked->entry.size << pChecked->entry.sha256;
            QFile::remove(pChecked->partPath);
            QFile::remove(checked.path);
            finish(name, QString(), QStringLiteral("The SHA-256 of the file does not match"));
            return;
        }
        install(pChecked->entry, checked.path, pChecked->partPath);
    });
    if (pDownload->entry.archiveMember) {
        const QString inflating = QDir(modelsDirectory())
                                          .filePath(fileNameFor(pDownload->entry) +
                                                  kInflatingSuffix);
        pWatcher->setFuture(QtConcurrent::run(
                &inflateDownload, pDownload->partPath, inflating, pDownload->entry.size));
    } else {
        pWatcher->setFuture(QtConcurrent::run(&checkDownload, pDownload->partPath));
    }
}

void ModelStore::install(const ModelManifestEntry& entry,
        const QString& checkedPath,
        const QString& partPath) {
    const QString fileName = fileNameFor(entry);
    const QString path = QDir(modelsDirectory()).filePath(fileName);
    if (QFileInfo::exists(path) || QFileInfo(path).isSymLink()) {
        QFile::remove(path);
    }
    if (checkedPath != partPath) {
        // The compressed download, once inflated
        QFile::remove(partPath);
    }
    if (!QFile::rename(checkedPath, path)) {
        finish(entry.name, QString(), QStringLiteral("Cannot move the model to %1").arg(path));
        return;
    }
    const std::optional<InstalledModel> previous = loadInstalledModel(database(), entry.name);
    if (!saveInstalledModel(database(), entry, fileName)) {
        finish(entry.name, QString(), QStringLiteral("Cannot record the model"));
        return;
    }
    if (previous && previous->fileName != fileName &&
            kSafeFileName.match(previous->fileName).hasMatch()) {
        // The version this one replaces.
        QFile::remove(QDir(modelsDirectory()).filePath(previous->fileName));
    }
    kLogger.info() << "Installed the model" << entry.name << entry.version << "at" << path;
    finish(entry.name, path, QString());
}

void ModelStore::finish(const QString& name, const QString& path, const QString& error) {
    const auto it = m_downloads.find(name);
    if (it != m_downloads.end()) {
        // The callers may still use the Download (and `name` may be its
        // entry's): it is deleted from the event loop.
        std::shared_ptr<Download> pFinished = std::move(it->second);
        m_downloads.erase(it);
        QTimer::singleShot(0, this, [pFinished]() mutable {
            pFinished.reset();
        });
    }
    if (!error.isEmpty()) {
        kLogger.warning() << "Model" << name << ':' << error;
    }
    QTimer::singleShot(0, this, [this, name, path, error] {
        emit downloadFinished(name, path, error);
    });
}

QSqlDatabase ModelStore::database() const {
    return mixxx::DbConnectionPooled(m_dependencies.pDbConnectionPool);
}

} // namespace crate

#include "moc_modelstore.cpp"
