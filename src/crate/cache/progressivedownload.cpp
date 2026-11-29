#include "crate/cache/progressivedownload.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMutex>
#include <QMutexLocker>
#include <QThread>
#include <QThreadPool>
#include <QWaitCondition>
#include <algorithm>
#include <atomic>
#include <deque>
#include <utility>

#include "crate/client/crateclient.h"
#include "util/assert.h"
#include "util/logger.h"

namespace crate::cache {

namespace {

const mixxx::Logger kLogger("crate::cache::ProgressiveDownload");

/// How often a wait looks at a polled abort flag (CancelToken's
/// `isAborted`), well within the 50 ms a cancel may take.
constexpr int kPollMs = 10;
/// How often a wait with nothing to poll wakes up anyway, to log that it is
/// still waiting; it never returns because of it.
constexpr int kDiagnosticMs = 5000;

std::optional<qint64> parseLength(const QByteArray& value) {
    bool ok = false;
    const qint64 length = value.trimmed().toLongLong(&ok);
    if (!ok || length < 0) {
        return std::nullopt;
    }
    return length;
}

struct ContentRange {
    qint64 first = 0;
    qint64 last = 0;
    /// -1 if the server does not say ("*").
    qint64 total = -1;
};

/// "bytes <first>-<last>/<total>"
std::optional<ContentRange> parseContentRange(const QByteArray& value) {
    const QByteArray trimmed = value.trimmed();
    if (!trimmed.startsWith("bytes ")) {
        return std::nullopt;
    }
    const QByteArray spec = trimmed.mid(6);
    const qsizetype dash = spec.indexOf('-');
    const qsizetype slash = spec.indexOf('/');
    if (dash <= 0 || slash <= dash) {
        return std::nullopt;
    }
    const std::optional<qint64> first = parseLength(spec.left(dash));
    const std::optional<qint64> last = parseLength(spec.mid(dash + 1, slash - dash - 1));
    if (!first || !last || *last < *first) {
        return std::nullopt;
    }
    ContentRange range{*first, *last, -1};
    const QByteArray total = spec.mid(slash + 1);
    if (total != "*") {
        const std::optional<qint64> length = parseLength(total);
        if (!length || *length <= *last) {
            return std::nullopt;
        }
        range.total = *length;
    }
    return range;
}

} // namespace

struct CancelToken::State {
    std::atomic<bool> cancelled{false};
    std::function<bool()> isAborted;
    QMutex mutex;
    std::vector<std::pair<quint64, std::function<void()>>> wakers;
    quint64 nextWaker = 1;

    quint64 addWaker(std::function<void()> waker) {
        const QMutexLocker locker(&mutex);
        const quint64 id = nextWaker++;
        wakers.emplace_back(id, std::move(waker));
        return id;
    }
    void removeWaker(quint64 id) {
        const QMutexLocker locker(&mutex);
        std::erase_if(wakers, [id](const auto& waker) { return waker.first == id; });
    }
};

CancelToken::CancelToken()
        : m_pState(std::make_shared<State>()) {
}

CancelToken::CancelToken(std::function<bool()> isAborted)
        : CancelToken() {
    m_pState->isAborted = std::move(isAborted);
}

void CancelToken::cancel() const {
    m_pState->cancelled = true;
    const QMutexLocker locker(&m_pState->mutex);
    for (const auto& [id, waker] : m_pState->wakers) {
        waker();
    }
}

bool CancelToken::isCancelled() const {
    return m_pState->cancelled || (m_pState->isAborted && m_pState->isAborted());
}

/// What the writer thread and the readers share with the download. Its
/// mutex guards everything but the writer's own part.
struct ProgressiveDownload::Shared {
    mutable QMutex mutex;
    mutable QWaitCondition condition;
    /// The parts in the file.
    RangeMap written;
    qint64 byteLength = -1;
    QString etag;
    State state = State::Idle;
    std::optional<Error> error;
    /// Bumped when the download restarts: writes of the old file that end
    /// after that are not counted.
    quint64 generation = 0;

    /// The download, for the writer's answers; null once it is gone. Its
    /// own mutex, so that the destructor never waits for a reader.
    QMutex ownerMutex;
    ProgressiveDownload* pOwner = nullptr;

    /// The writer: tasks run one at a time, in order, on the global pool.
    QMutex queueMutex;
    std::deque<std::function<void(Shared&)>> queue;
    bool draining = false;
    /// The writer's only.
    std::unique_ptr<QFile> pFile;
    QString path;

    static void post(const std::shared_ptr<Shared>& pShared, std::function<void(Shared&)> task) {
        const QMutexLocker locker(&pShared->queueMutex);
        pShared->queue.push_back(std::move(task));
        if (pShared->draining) {
            return;
        }
        pShared->draining = true;
        QThreadPool::globalInstance()->start([pShared] { drain(pShared); });
    }

    static void drain(const std::shared_ptr<Shared>& pShared) {
        for (;;) {
            std::function<void(Shared&)> task;
            {
                const QMutexLocker locker(&pShared->queueMutex);
                if (pShared->queue.empty()) {
                    pShared->draining = false;
                    return;
                }
                task = std::move(pShared->queue.front());
                pShared->queue.pop_front();
            }
            task(*pShared);
        }
    }

    /// Runs `call` on the download's thread, if the download is still there.
    void toOwner(std::function<void(ProgressiveDownload*)> call) {
        const QMutexLocker locker(&ownerMutex);
        ProgressiveDownload* const pDownload = pOwner;
        if (!pDownload) {
            return;
        }
        // Posted while the destructor waits for the mutex: ~QObject drops
        // it if the download goes first
        QMetaObject::invokeMethod(
                pDownload,
                [pDownload, call = std::move(call)] { call(pDownload); },
                Qt::QueuedConnection);
    }

    /// The writer's: the file, open for writing without truncating it.
    QFile* file(QString* pError) {
        if (pFile && pFile->isOpen()) {
            return pFile.get();
        }
        QDir().mkpath(QFileInfo(path).absolutePath());
        pFile = std::make_unique<QFile>(path);
        // Unbuffered: what is written is at once there for the readers'
        // own handles
        if (!pFile->open(QIODevice::ReadWrite | QIODevice::Unbuffered)) {
            *pError = pFile->errorString();
            pFile.reset();
            return nullptr;
        }
        return pFile.get();
    }
};

struct ProgressiveDownload::Connection {
    QPointer<Reply> pReply;
    Purpose purpose = Purpose::Body;
    /// A suffix range ("bytes=-N"): its start is known once it answers.
    bool suffix = false;
    qint64 suffixBytes = 0;
    /// The part it fetches, [start, end); the server's answer may change it.
    qint64 start = 0;
    qint64 end = 0;
    /// Where its next bytes go; -1 until it answers.
    qint64 next = -1;
    qint64 received = 0;
    /// A whole file instead of a range: the server ignores ranges, so this
    /// one goes on to the end, whatever is there already.
    bool whole = false;
};

ProgressiveDownload::ProgressiveDownload(Options options, QObject* parent)
        : QObject(parent),
          m_options(std::move(options)),
          m_pShared(std::make_shared<Shared>()) {
    m_options.maxConnections = std::max(1, m_options.maxConnections);
    m_options.maxAttempts = std::max(1, m_options.maxAttempts);
    m_options.headBytes = std::max<qint64>(1, m_options.headBytes);
    m_options.tailBytes = std::max<qint64>(1, m_options.tailBytes);
    m_connectionLimit = m_options.acquireConnection ? 1 : m_options.maxConnections;
    m_pShared->pOwner = this;
    m_pShared->path = m_options.path;
    m_pShared->byteLength = m_options.byteLength >= 0 ? m_options.byteLength : -1;
    m_persistTimer.setInterval(std::max(1, m_options.persistIntervalMs));
    connect(&m_persistTimer, &QTimer::timeout, this, [this] {
        if (m_unpersisted) {
            m_unpersisted = false;
            emit rangesChanged();
        }
    });
}

ProgressiveDownload::~ProgressiveDownload() {
    {
        const QMutexLocker locker(&m_pShared->ownerMutex);
        m_pShared->pOwner = nullptr;
    }
    dropAll();
    {
        // Readers still waiting give up: nothing will come any more
        const QMutexLocker locker(&m_pShared->mutex);
        if (m_pShared->state != State::Complete && m_pShared->state != State::Failed) {
            m_pShared->state = State::Failed;
            m_pShared->error = Error::cancelled();
        }
        m_pShared->condition.wakeAll();
    }
    // The file closes on the writer, after the writes before it
    Shared::post(m_pShared, [](Shared& shared) { shared.pFile.reset(); });
}

bool ProgressiveDownload::isOwnerThread() const {
    return QThread::currentThread() == thread();
}

void ProgressiveDownload::start(const Resume& resume) {
    DEBUG_ASSERT(isOwnerThread());
    State current = State::Idle;
    {
        const QMutexLocker locker(&m_pShared->mutex);
        current = m_pShared->state;
        if (current != State::Idle && current != State::Paused) {
            return;
        }
        if (current == State::Idle) {
            // A size that is not the one of the parts kept: another file
            const bool sameSize = m_options.byteLength < 0 || resume.byteLength < 0 ||
                    m_options.byteLength == resume.byteLength;
            if (!resume.etag.isEmpty() && !resume.ranges.isEmpty() && sameSize) {
                m_pShared->etag = resume.etag;
                m_pShared->written = resume.ranges;
                if (resume.byteLength >= 0) {
                    m_pShared->byteLength = resume.byteLength;
                }
                m_received = resume.ranges;
            }
        }
        m_pShared->state = State::Active;
    }
    m_persistTimer.start();
    if (current == State::Idle) {
        const qint64 size = byteLength();
        if (size >= 0) {
            // Told first: the cache may have no room for it
            emit sizeKnown(size);
            if (state() != State::Active) {
                return;
            }
            const bool fresh = m_received.isEmpty();
            Shared::post(m_pShared, [size, fresh](Shared& shared) {
                QString error;
                QFile* const pFile = shared.file(&error);
                if (!pFile) {
                    return;
                }
                if (fresh) {
                    // Bytes of an older file are never read: no part of it is
                    // in the map. Truncated all the same, so that none of
                    // it is ever mistaken for this one
                    pFile->resize(0);
                }
                pFile->resize(size);
            });
        }
    }
    schedule();
}

void ProgressiveDownload::pause() {
    DEBUG_ASSERT(isOwnerThread());
    {
        const QMutexLocker locker(&m_pShared->mutex);
        if (m_pShared->state != State::Active) {
            return;
        }
        m_pShared->state = State::Paused;
    }
    dropAll();
    if (m_options.acquireConnection) {
        // Whoever grants the connections takes them back with the pause
        m_connectionLimit = 1;
    }
    m_persistTimer.stop();
    m_unpersisted = false;
    emit rangesChanged();
}

void ProgressiveDownload::fail(const Error& error) {
    DEBUG_ASSERT(isOwnerThread());
    finishFailed(error);
}

void ProgressiveDownload::prioritize(qint64 offset) {
    if (!isOwnerThread()) {
        QMetaObject::invokeMethod(
                this, [this, offset] { prioritize(offset); }, Qt::QueuedConnection);
        return;
    }
    const qint64 size = byteLength();
    m_readHead = std::max<qint64>(0, size >= 0 ? std::min(offset, size) : offset);
    if (state() != State::Active || size < 0 || m_received.contains(m_readHead, 1)) {
        schedule();
        return;
    }
    // Served if a connection gets there soon
    for (const ConnectionPtr& pConnection : m_connections) {
        const qint64 from = pConnection->next >= 0 ? pConnection->next : pConnection->start;
        if (from <= m_readHead && m_readHead < pConnection->end &&
                m_readHead - from < m_options.nearBytes) {
            return;
        }
    }
    // A connection that would get there only late stops before it, and
    // the read head gets one of its own
    for (const ConnectionPtr& pConnection : m_connections) {
        const qint64 from = pConnection->next >= 0 ? pConnection->next : pConnection->start;
        if (!pConnection->whole && from <= m_readHead && m_readHead < pConnection->end) {
            pConnection->end = m_readHead;
        }
    }
    // One more connection if there is one to spare; else the seek takes
    // the farthest one
    if (!mayOpenConnection()) {
        if (const ConnectionPtr pVictim = connectionToReplace(m_readHead)) {
            drop(pVictim);
        }
    }
    schedule();
}

void ProgressiveDownload::setConnectionLimit(int limit) {
    DEBUG_ASSERT(isOwnerThread());
    m_connectionLimit = std::clamp(limit, 1, m_options.maxConnections);
    while (static_cast<int>(m_connections.size()) > m_connectionLimit) {
        // The body connection farthest from the read head, else the one
        // opened last: what it leaves is fetched again
        ConnectionPtr pShed = connectionToReplace(m_readHead);
        if (!pShed) {
            pShed = m_connections.back();
        }
        drop(pShed);
    }
    schedule();
}

void ProgressiveDownload::offerConnection() {
    DEBUG_ASSERT(isOwnerThread());
    schedule();
}

bool ProgressiveDownload::mayOpenConnection() {
    if (static_cast<int>(m_connections.size()) < m_connectionLimit) {
        return true;
    }
    if (!m_options.acquireConnection || m_connectionLimit >= m_options.maxConnections ||
            !m_options.acquireConnection()) {
        return false;
    }
    ++m_connectionLimit;
    return true;
}

ProgressiveDownload::WaitResult ProgressiveDownload::waitFor(
        qint64 offset, qint64 length, const CancelToken& token) const {
    if (isOwnerThread()) {
        // The bytes come on this thread: waiting here would never end
        if (contains(offset, length)) {
            return WaitResult::Ready;
        }
        kLogger.warning() << "waitFor() on the thread that downloads; not waiting";
        return WaitResult::Failed;
    }
    const std::shared_ptr<Shared> pShared = m_pShared;
    const quint64 waker = token.m_pState->addWaker([pShared] {
        const QMutexLocker locker(&pShared->mutex);
        pShared->condition.wakeAll();
    });
    const int sliceMs = token.m_pState->isAborted ? kPollMs : kDiagnosticMs;
    WaitResult result = WaitResult::Failed;
    {
        QMutexLocker locker(&pShared->mutex);
        bool prioritized = false;
        int waitedMs = 0;
        for (;;) {
            if (pShared->written.contains(offset, length)) {
                result = WaitResult::Ready;
                break;
            }
            if (pShared->state == State::Failed || offset < 0 ||
                    (pShared->byteLength >= 0 && offset + length > pShared->byteLength)) {
                result = WaitResult::Failed;
                break;
            }
            if (token.isCancelled()) {
                result = WaitResult::Cancelled;
                break;
            }
            if (!prioritized) {
                prioritized = true;
                auto* const pThis = const_cast<ProgressiveDownload*>(this);
                QMetaObject::invokeMethod(
                        pThis,
                        [pThis, offset] { pThis->prioritize(offset); },
                        Qt::QueuedConnection);
            }
            pShared->condition.wait(&pShared->mutex, sliceMs);
            waitedMs += sliceMs;
            if (waitedMs >= kDiagnosticMs) {
                waitedMs = 0;
                kLogger.info() << "Still waiting for" << length << "bytes at" << offset << "of"
                               << m_options.path;
            }
        }
    }
    token.m_pState->removeWaker(waker);
    return result;
}

bool ProgressiveDownload::contains(qint64 offset, qint64 length) const {
    const QMutexLocker locker(&m_pShared->mutex);
    return m_pShared->written.contains(offset, length);
}

RangeMap ProgressiveDownload::downloadedRanges() const {
    const QMutexLocker locker(&m_pShared->mutex);
    return m_pShared->written;
}

qint64 ProgressiveDownload::byteLength() const {
    const QMutexLocker locker(&m_pShared->mutex);
    return m_pShared->byteLength;
}

QString ProgressiveDownload::etag() const {
    const QMutexLocker locker(&m_pShared->mutex);
    return m_pShared->etag;
}

quint64 ProgressiveDownload::generation() const {
    const QMutexLocker locker(&m_pShared->mutex);
    return m_pShared->generation;
}

ProgressiveDownload::State ProgressiveDownload::state() const {
    const QMutexLocker locker(&m_pShared->mutex);
    return m_pShared->state;
}

std::optional<Error> ProgressiveDownload::error() const {
    const QMutexLocker locker(&m_pShared->mutex);
    return m_pShared->error;
}

ProgressiveDownload::Resume ProgressiveDownload::resumeState() const {
    const QMutexLocker locker(&m_pShared->mutex);
    return Resume{m_pShared->etag, m_pShared->byteLength, m_pShared->written};
}

RangeMap ProgressiveDownload::claimed() const {
    RangeMap claimed = m_received;
    const qint64 size = byteLength();
    for (const ConnectionPtr& pConnection : m_connections) {
        if (pConnection->suffix && pConnection->next < 0) {
            if (size >= 0) {
                claimed.add(std::max<qint64>(0, size - pConnection->suffixBytes), size);
            }
            continue;
        }
        const qint64 from = pConnection->next >= 0 ? pConnection->next : pConnection->start;
        claimed.add(from, pConnection->end);
    }
    return claimed;
}

std::optional<std::pair<ByteRange, ProgressiveDownload::Purpose>>
ProgressiveDownload::nextPart() const {
    const qint64 size = byteLength();
    const auto has = [this](Purpose purpose) {
        return std::any_of(m_connections.cbegin(),
                m_connections.cend(),
                [purpose](const ConnectionPtr& pConnection) {
                    return pConnection->purpose == purpose;
                });
    };
    if (size < 0) {
        // Until an answer tells the size: the head, and the tail as a
        // suffix range
        if (!has(Purpose::Head) && m_received.isEmpty()) {
            return std::pair{ByteRange{0, m_options.headBytes}, Purpose::Head};
        }
        if (!has(Purpose::Tail)) {
            return std::pair{ByteRange{-1, m_options.tailBytes}, Purpose::Tail};
        }
        return std::nullopt;
    }
    const RangeMap taken = claimed();
    const qint64 headEnd = std::min(m_options.headBytes, size);
    if (const auto gap = taken.firstGapAfter(0, headEnd)) {
        return std::pair{*gap, Purpose::Head};
    }
    const qint64 tailStart = std::max<qint64>(0, size - m_options.tailBytes);
    if (const auto gap = taken.firstGapAfter(tailStart, size)) {
        return std::pair{*gap, Purpose::Tail};
    }
    if (const auto gap = taken.firstGapAfter(m_readHead, size)) {
        return std::pair{*gap, Purpose::Body};
    }
    if (const auto gap = taken.firstGapAfter(0, size)) {
        return std::pair{*gap, Purpose::Body};
    }
    return std::nullopt;
}

ProgressiveDownload::ConnectionPtr ProgressiveDownload::connectionToReplace(qint64 offset) const {
    ConnectionPtr pFarthest;
    qint64 farthest = -1;
    for (const ConnectionPtr& pConnection : m_connections) {
        if (pConnection->purpose != Purpose::Body || pConnection->whole) {
            continue;
        }
        const qint64 from = pConnection->next >= 0 ? pConnection->next : pConnection->start;
        const qint64 distance = from >= offset ? from - offset : offset - from;
        if (distance > farthest) {
            farthest = distance;
            pFarthest = pConnection;
        }
    }
    return pFarthest;
}

void ProgressiveDownload::schedule() {
    while (state() == State::Active && !m_finalizing) {
        const auto part = nextPart();
        if (!part || !mayOpenConnection()) {
            break;
        }
        const bool suffix = part->first.start < 0;
        open(part->first, part->second, suffix);
    }
    const int connections = static_cast<int>(m_connections.size());
    if (m_options.acquireConnection && m_connectionLimit > std::max(1, connections)) {
        // Nothing more for the spare one: it goes back at once
        m_connectionLimit = std::max(1, connections);
        emit connectionReleased();
    }
    checkComplete();
}

void ProgressiveDownload::open(const ByteRange& range, Purpose purpose, bool suffix) {
    Client* const pClient = m_options.client ? m_options.client() : nullptr;
    if (!pClient) {
        finishFailed(Error::network(QStringLiteral("The Crate server is not available")));
        return;
    }
    auto pConnection = std::make_shared<Connection>();
    pConnection->purpose = purpose;
    pConnection->suffix = suffix;
    QByteArray spec = QByteArrayLiteral("bytes=");
    if (suffix) {
        pConnection->suffixBytes = range.end;
        spec += '-' + QByteArray::number(range.end);
    } else {
        pConnection->start = range.start;
        pConnection->end = range.end;
        spec += QByteArray::number(range.start) + '-' + QByteArray::number(range.end - 1);
    }
    RequestOptions options;
    options.streamBody = true;
    options.headers = {{QByteArrayLiteral("Range"), spec}};
    const QString knownEtag = etag();
    if (!knownEtag.isEmpty()) {
        options.headers.append({QByteArrayLiteral("If-Range"), knownEtag.toUtf8()});
    }
    m_connections.push_back(pConnection);

    Reply* const pReply = pClient->get(m_options.streamPath, options);
    pConnection->pReply = pReply;
    const std::weak_ptr<Connection> weakConnection = pConnection;
    connect(pReply, &Reply::headersReceived, this, [this, weakConnection] {
        if (const ConnectionPtr pActive = weakConnection.lock()) {
            onHeaders(pActive);
        }
    });
    connect(pReply, &Reply::bodyReceived, this, [this, weakConnection](const QByteArray& chunk) {
        if (const ConnectionPtr pActive = weakConnection.lock()) {
            onBody(pActive, chunk);
        }
    });
    connect(pReply, &Reply::finished, this, [this, weakConnection](const JsonResult& result) {
        if (const ConnectionPtr pActive = weakConnection.lock()) {
            onFinished(pActive, result);
        }
    });
    // A Client that goes away deletes its Replies without an answer
    connect(pReply, &QObject::destroyed, this, [this, weakConnection] {
        if (const ConnectionPtr pActive = weakConnection.lock()) {
            pActive->pReply = nullptr;
            onFinished(pActive,
                    JsonResult(Error::network(QStringLiteral("The Crate server is gone"))));
        }
    });
}

void ProgressiveDownload::onHeaders(const ConnectionPtr& pConnection) {
    Reply* const pReply = pConnection->pReply;
    if (!pReply) {
        return;
    }
    const int status = pReply->httpStatus();
    const QString answerEtag = QString::fromLatin1(pReply->rawHeader(QByteArrayLiteral("ETag")));
    const QString knownEtag = etag();
    const qint64 knownSize = byteLength();
    qint64 first = 0;
    qint64 end = 0;
    qint64 total = -1;
    if (status == 206) {
        const std::optional<ContentRange> range =
                parseContentRange(pReply->rawHeader(QByteArrayLiteral("Content-Range")));
        if (!range || range->total < 0) {
            finishFailed(Error::decode(QStringLiteral("The server sent a range without its size")));
            return;
        }
        first = range->first;
        end = range->last + 1;
        total = range->total;
        // With If-Range, another file comes whole; without it (the first
        // answers), a range of another file is told by its ETag and size
        const bool changed = !knownEtag.isEmpty() &&
                ((!answerEtag.isEmpty() && answerEtag != knownEtag) ||
                        (knownSize >= 0 && total != knownSize));
        if (changed) {
            restart(answerEtag, total, pConnection);
        } else if (knownSize != total) {
            setSize(total);
        }
    } else if (status == 200) {
        const std::optional<qint64> length =
                parseLength(pReply->rawHeader(QByteArrayLiteral("Content-Length")));
        total = length ? *length : knownSize;
        if (total < 0) {
            finishFailed(
                    Error::decode(QStringLiteral("The server did not say the size of the track")));
            return;
        }
        // If-Range did not match: the file changed. Without an ETag to
        // compare, the server just ignored the range
        const bool changed = !knownEtag.isEmpty() && answerEtag != knownEtag;
        if (changed) {
            restart(answerEtag, total, pConnection);
        } else if (knownSize != total) {
            setSize(total);
        }
        first = 0;
        end = total;
        pConnection->purpose = Purpose::Body;
        pConnection->whole = true;
    } else {
        finishFailed(Error::decode(QStringLiteral("Unexpected answer %1 to a range").arg(status)));
        return;
    }
    if (state() != State::Active) {
        return;
    }
    {
        const QMutexLocker locker(&m_pShared->mutex);
        if (m_pShared->etag.isEmpty()) {
            m_pShared->etag = answerEtag;
        }
    }
    pConnection->suffix = false;
    pConnection->start = first;
    pConnection->end = end;
    pConnection->next = first;
}

void ProgressiveDownload::onBody(const ConnectionPtr& pConnection, const QByteArray& chunk) {
    if (pConnection->next < 0 || chunk.isEmpty() || state() != State::Active) {
        return;
    }
    const qint64 size = byteLength();
    const qint64 offset = pConnection->next;
    qint64 usable = chunk.size();
    if (size >= 0) {
        usable = std::min(usable, size - offset);
    }
    if (usable > 0) {
        const QByteArray data = usable == chunk.size() ? chunk : chunk.left(usable);
        write(offset, data);
        m_received.add(offset, offset + usable);
    }
    pConnection->next += chunk.size();
    pConnection->received += chunk.size();
    m_failures = 0;
    // Done with its part, or the rest of it is there already: the next
    // part gets the connection
    if (pConnection->next >= pConnection->end ||
            (!pConnection->whole && m_received.contains(pConnection->next, 1))) {
        drop(pConnection);
        schedule();
        return;
    }
    checkComplete();
}

void ProgressiveDownload::onFinished(const ConnectionPtr& pConnection, const JsonResult& result) {
    const auto it = std::find(m_connections.begin(), m_connections.end(), pConnection);
    if (it == m_connections.end()) {
        return;
    }
    if (Reply* const pReply = pConnection->pReply) {
        disconnect(pReply, nullptr, this, nullptr);
    }
    pConnection->pReply = nullptr;
    m_connections.erase(it);
    if (state() != State::Active) {
        return;
    }
    if (result.ok()) {
        if (pConnection->next < pConnection->end && pConnection->received == 0) {
            // An answer without the body it promised
            ++m_failures;
        }
    } else {
        const Error& error = result.error();
        switch (error.kind) {
        case Error::Kind::Cancelled:
            break;
        case Error::Kind::Network:
            if (pConnection->received == 0) {
                ++m_failures;
            }
            break;
        case Error::Kind::Http:
            if (error.httpStatus == 416 && pConnection->received == 0 && !etag().isEmpty()) {
                // The range is not in the file any more: it changed. Its
                // size comes with the next answers
                restart(QString(), -1, nullptr);
                break;
            }
            finishFailed(error);
            return;
        default:
            finishFailed(error);
            return;
        }
    }
    if (m_failures >= m_options.maxAttempts) {
        finishFailed(result.ok() ? Error::network(QStringLiteral("The download keeps breaking off"))
                                 : result.error());
        return;
    }
    schedule();
}

void ProgressiveDownload::drop(const ConnectionPtr& pConnection) {
    const auto it = std::find(m_connections.begin(), m_connections.end(), pConnection);
    if (it != m_connections.end()) {
        m_connections.erase(it);
    }
    Reply* const pReply = pConnection->pReply;
    pConnection->pReply = nullptr;
    if (pReply) {
        disconnect(pReply, nullptr, this, nullptr);
        pReply->cancel();
    }
}

void ProgressiveDownload::dropAll() {
    const std::vector<ConnectionPtr> connections = m_connections;
    for (const ConnectionPtr& pConnection : connections) {
        drop(pConnection);
    }
}

void ProgressiveDownload::setSize(qint64 size) {
    {
        const QMutexLocker locker(&m_pShared->mutex);
        m_pShared->byteLength = size;
    }
    Shared::post(m_pShared, [size](Shared& shared) {
        QString error;
        if (QFile* const pFile = shared.file(&error)) {
            pFile->resize(size);
        }
    });
    emit sizeKnown(size);
}

void ProgressiveDownload::restart(
        const QString& newEtag, qint64 size, const ConnectionPtr& pKeep) {
    kLogger.info() << "The file changed on the server; downloading it again:" << m_options.path;
    const std::vector<ConnectionPtr> connections = m_connections;
    for (const ConnectionPtr& pConnection : connections) {
        if (pConnection != pKeep) {
            drop(pConnection);
        }
    }
    {
        const QMutexLocker locker(&m_pShared->mutex);
        ++m_pShared->generation;
        m_pShared->written.clear();
        m_pShared->etag = newEtag;
        m_pShared->byteLength = size;
    }
    m_received.clear();
    Shared::post(m_pShared, [size](Shared& shared) {
        QString error;
        if (QFile* const pFile = shared.file(&error)) {
            pFile->resize(0);
            if (size >= 0) {
                pFile->resize(size);
            }
        }
    });
    m_unpersisted = false;
    emit restarted();
    emit rangesChanged();
    if (size >= 0 && state() == State::Active) {
        emit sizeKnown(size);
    }
}

void ProgressiveDownload::write(qint64 offset, const QByteArray& chunk) {
    quint64 generation = 0;
    {
        const QMutexLocker locker(&m_pShared->mutex);
        generation = m_pShared->generation;
    }
    Shared::post(m_pShared, [offset, chunk, generation](Shared& shared) {
        QString error;
        QFile* const pFile = shared.file(&error);
        if (pFile && pFile->seek(offset) && pFile->write(chunk) == chunk.size()) {
            {
                const QMutexLocker locker(&shared.mutex);
                if (shared.generation == generation) {
                    shared.written.add(offset, offset + chunk.size());
                }
                shared.condition.wakeAll();
            }
            shared.toOwner([](ProgressiveDownload* pDownload) { pDownload->onWritten(); });
            return;
        }
        if (error.isEmpty() && pFile) {
            error = pFile->errorString();
        }
        shared.toOwner([error](ProgressiveDownload* pDownload) {
            pDownload->finishFailed(
                    Error::storage(QStringLiteral("Cannot write the track: %1").arg(error)));
        });
    });
}

void ProgressiveDownload::onWritten() {
    m_unpersisted = true;
    emit progress(downloadedRanges().coveredBytes(), byteLength());
}

void ProgressiveDownload::checkComplete() {
    const qint64 size = byteLength();
    if (m_finalizing || state() != State::Active || size < 0 || !m_received.contains(0, size)) {
        return;
    }
    m_finalizing = true;
    dropAll();
    // After every write before it
    Shared::post(m_pShared, [size](Shared& shared) {
        QString error;
        QFile* const pFile = shared.file(&error);
        qint64 actual = -1;
        if (pFile) {
            pFile->flush();
            actual = pFile->size();
            shared.pFile.reset();
        }
        shared.toOwner([error, actual, size](ProgressiveDownload* pDownload) {
            pDownload->m_finalizing = false;
            if (actual < 0) {
                pDownload->finishFailed(
                        Error::storage(QStringLiteral("Cannot open the track: %1").arg(error)));
                return;
            }
            if (actual != size) {
                const QString message = QStringLiteral("The download has %1 bytes instead of %2");
                pDownload->finishFailed(Error::decode(message.arg(actual).arg(size)));
                return;
            }
            {
                const QMutexLocker locker(&pDownload->m_pShared->mutex);
                if (pDownload->m_pShared->state != State::Active ||
                        !pDownload->m_pShared->written.contains(0, size)) {
                    return;
                }
                pDownload->m_pShared->state = State::Complete;
                pDownload->m_pShared->condition.wakeAll();
            }
            pDownload->m_persistTimer.stop();
            pDownload->m_unpersisted = false;
            emit pDownload->completed();
        });
    });
}

void ProgressiveDownload::finishFailed(const Error& error) {
    {
        const QMutexLocker locker(&m_pShared->mutex);
        if (m_pShared->state == State::Complete || m_pShared->state == State::Failed) {
            return;
        }
        m_pShared->state = State::Failed;
        m_pShared->error = error;
        m_pShared->condition.wakeAll();
    }
    kLogger.warning() << "The download of" << m_options.path << "failed:" << error.message;
    dropAll();
    m_persistTimer.stop();
    m_unpersisted = false;
    emit rangesChanged();
    emit failed(error);
}

} // namespace crate::cache

#include "moc_progressivedownload.cpp"
