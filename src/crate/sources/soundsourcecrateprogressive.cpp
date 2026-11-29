#include "crate/sources/soundsourcecrateprogressive.h"

extern "C" {
#include <libavformat/avformat.h>
#include <libavformat/avio.h>
#include <libavutil/error.h>
#include <libavutil/mem.h>
}

#include <QCoreApplication>
#include <QThread>
#include <algorithm>
#include <cstdio>

#include "crate/cache/progressiveregistry.h"
#include "crate/cache/rangemap.h"
#include "util/logger.h"

namespace crate::sources {

namespace {

const mixxx::Logger kLogger("crate::sources::SoundSourceCrateProgressive");

/// FFmpeg's own buffer for a file (IO_BUFFER_SIZE).
constexpr int kIoBufferSize = 32 * 1024;

bool isMainThread() {
    const QCoreApplication* const pApp = QCoreApplication::instance();
    return pApp && QThread::currentThread() == pApp->thread();
}

} // namespace

SoundSourceCrateProgressive::SoundSourceCrateProgressive(
        const QUrl& url, const cache::ProgressiveRegistry* pRegistry)
        : mixxx::SoundSourceFFmpeg(url),
          m_pRegistry(pRegistry ? pRegistry : &cache::ProgressiveRegistry::instance()),
          // Asked on the thread that waits: its abort flag, or quit
          m_cancel([] { return cache::isReaderAborted(); }) {
}

SoundSourceCrateProgressive::~SoundSourceCrateProgressive() {
    // The base destructor only runs the base close(), which would leave
    // the AVIOContext behind
    close();
}

void SoundSourceCrateProgressive::close() {
    // The demuxer first: avformat_close_input() leaves a custom AVIOContext
    // alone
    mixxx::SoundSourceFFmpeg::close();
    freeIoContext();
    if (m_file.isOpen()) {
        m_file.close();
    }
    // The download may stop once nobody reads it
    m_pDownload.reset();
}

mixxx::SoundSource::OpenResult SoundSourceCrateProgressive::tryOpen(
        OpenMode mode, const OpenParams& params) {
    if (isMainThread()) {
        // The download runs there: a read would never get its bytes
        return OpenResult::Aborted;
    }
    if (!cache::hasReaderAbortScope()) {
        // Stem jobs and exports take whole files only (plan F4b.PR3,
        // decision 6): a thread that nobody can tell to stop waiting never
        // reads a file still downloading
        return OpenResult::Aborted;
    }
    std::shared_ptr<cache::ProgressiveDownload> pDownload =
            m_pRegistry->find(getLocalFileName());
    if (!pDownload || pDownload->state() == cache::ProgressiveDownload::State::Complete) {
        // Not downloading: the usual decoders read the whole file
        return OpenResult::Aborted;
    }
    m_pDownload = std::move(pDownload);
    m_generation = m_pDownload->generation();
    m_size = m_pDownload->byteLength();
    m_stale = false;
    if (m_size < 0) {
        kLogger.warning() << "The size of the file is not known yet:" << getLocalFileName();
        return OpenResult::Aborted;
    }
    return mixxx::SoundSourceFFmpeg::tryOpen(mode, params);
}

AVFormatContext* SoundSourceCrateProgressive::openInputContext() {
    freeIoContext();
    m_position = 0;
    m_file.setFileName(getLocalFileName());
    if (!m_file.open(QIODevice::ReadOnly | QIODevice::Unbuffered)) {
        kLogger.warning() << "Cannot open" << m_file.fileName() << m_file.errorString();
        return nullptr;
    }
    auto* const pBuffer = static_cast<unsigned char*>(av_malloc(kIoBufferSize));
    if (!pBuffer) {
        return nullptr;
    }
    m_pIoContext = avio_alloc_context(
            pBuffer, kIoBufferSize, 0, this, &readPacket, nullptr, &seekPacket);
    if (!m_pIoContext) {
        av_free(pBuffer);
        return nullptr;
    }
    AVFormatContext* pContext = avformat_alloc_context();
    if (!pContext) {
        freeIoContext();
        return nullptr;
    }
    pContext->pb = m_pIoContext;
    pContext->flags |= AVFMT_FLAG_CUSTOM_IO;
    const QByteArray url = getLocalFileName().toUtf8();
    const int result = avformat_open_input(&pContext, url.constData(), nullptr, nullptr);
    if (result != 0) {
        // It frees the context on failure, but not a custom AVIOContext
        kLogger.warning() << "avformat_open_input() failed for" << m_file.fileName()
                          << formatErrorString(result);
        freeIoContext();
        return nullptr;
    }
    return pContext;
}

int SoundSourceCrateProgressive::readPacket(void* pOpaque, uint8_t* pBuffer, int size) {
    return static_cast<SoundSourceCrateProgressive*>(pOpaque)->read(pBuffer, size);
}

int64_t SoundSourceCrateProgressive::seekPacket(void* pOpaque, int64_t offset, int whence) {
    return static_cast<SoundSourceCrateProgressive*>(pOpaque)->seek(offset, whence);
}

bool SoundSourceCrateProgressive::isStale() {
    if (!m_stale && m_pDownload->generation() != m_generation) {
        kLogger.warning() << "The file changed on the server while it was read; it has to be "
                             "opened again:"
                          << m_file.fileName();
        m_stale = true;
    }
    return m_stale;
}

int SoundSourceCrateProgressive::read(uint8_t* pBuffer, int size) {
    if (!m_pDownload || size <= 0) {
        return AVERROR(EINVAL);
    }
    if (m_position >= m_size) {
        return AVERROR_EOF;
    }
    if (isStale()) {
        return AVERROR_EXIT;
    }
    // Waits for the next byte, then reads all that is there from it: never
    // a short read of the track, and no wait for more than FFmpeg needs
    switch (m_pDownload->waitFor(m_position, 1, m_cancel)) {
    case cache::ProgressiveDownload::WaitResult::Ready:
        break;
    case cache::ProgressiveDownload::WaitResult::Cancelled:
        return AVERROR_EXIT;
    case cache::ProgressiveDownload::WaitResult::Failed:
        kLogger.warning() << "The download failed while it was read:" << m_file.fileName();
        return AVERROR(EIO);
    }
    if (isStale()) {
        return AVERROR_EXIT;
    }
    const std::optional<cache::ByteRange> gap =
            m_pDownload->downloadedRanges().firstGapAfter(m_position, m_size);
    const qint64 available = (gap ? gap->start : m_size) - m_position;
    const qint64 count = std::min<qint64>({size, available, m_size - m_position});
    if (count <= 0 || !m_file.seek(m_position)) {
        return AVERROR(EIO);
    }
    const qint64 read = m_file.read(reinterpret_cast<char*>(pBuffer), count);
    if (read <= 0) {
        kLogger.warning() << "Cannot read" << m_file.fileName() << m_file.errorString();
        return AVERROR(EIO);
    }
    // A restart may have rewritten the bytes while they were read
    if (isStale()) {
        return AVERROR_EXIT;
    }
    m_position += read;
    return static_cast<int>(read);
}

int64_t SoundSourceCrateProgressive::seek(int64_t offset, int whence) {
    qint64 position = 0;
    switch (whence & ~AVSEEK_FORCE) {
    case AVSEEK_SIZE:
        // The size of the whole file, which FFmpeg needs for the duration
        return m_size;
    case SEEK_SET:
        position = offset;
        break;
    case SEEK_CUR:
        position = m_position + offset;
        break;
    case SEEK_END:
        position = m_size + offset;
        break;
    default:
        return AVERROR(EINVAL);
    }
    if (position < 0 || position > m_size) {
        return AVERROR(EINVAL);
    }
    // Never waits: the next read does
    m_position = position;
    return position;
}

void SoundSourceCrateProgressive::freeIoContext() {
    if (m_pIoContext) {
        av_freep(&m_pIoContext->buffer);
        avio_context_free(&m_pIoContext);
    }
}

const QString SoundSourceProviderCrateProgressive::kDisplayName =
        QStringLiteral("Crate progressive download");

SoundSourceProviderCrateProgressive::SoundSourceProviderCrateProgressive(
        const cache::ProgressiveRegistry* pRegistry)
        : m_pRegistry(pRegistry ? pRegistry : &cache::ProgressiveRegistry::instance()) {
}

QStringList SoundSourceProviderCrateProgressive::getSupportedFileTypes() const {
    // FLAC, AAC and ALAC (M4A) and Opus read right while they download; MP3
    // does not with FFmpeg 9 and downloads whole (F0 Q17)
    return {QStringLiteral("flac"), QStringLiteral("m4a"), QStringLiteral("opus")};
}

mixxx::SoundSourceProviderPriority SoundSourceProviderCrateProgressive::getPriorityHint(
        const QString& supportedFileType) const {
    Q_UNUSED(supportedFileType)
    // Before every other decoder, which would read the file as if it were
    // whole; it hands them every file it does not read
    return mixxx::SoundSourceProviderPriority::Highest;
}

mixxx::SoundSourcePointer SoundSourceProviderCrateProgressive::newSoundSource(const QUrl& url) {
    return std::make_shared<SoundSourceCrateProgressive>(url, m_pRegistry);
}

} // namespace crate::sources
