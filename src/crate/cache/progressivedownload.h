#pragma once

#include <QByteArray>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "crate/cache/rangemap.h"
#include "crate/client/crateresult.h"

namespace crate {
class Client;
class Reply;
} // namespace crate

namespace crate::cache {

/// Stops ProgressiveDownload::waitFor(). Copies share one state, so the
/// thread that waits and the one that cancels each keep their own copy.
class CancelToken {
  public:
    CancelToken();
    /// Also cancelled for as long as `isAborted` returns true, which is
    /// polled every few milliseconds: for abort flags that cannot call
    /// cancel(), such as a reader thread's "stop" flag. Called on the
    /// waiting thread; it must not block.
    explicit CancelToken(std::function<bool()> isAborted);

    /// Wakes every waitFor() that uses this token at once; thread-safe and
    /// for good.
    void cancel() const;
    bool isCancelled() const;

  private:
    friend class ProgressiveDownload;
    struct State;
    std::shared_ptr<State> m_pState;
};

/// The download of one track that can be read while it comes in (design
/// D14, plan F4b.PR1).
///
/// The file is reserved at its final size (QFile::resize) at the stable
/// path of D4 and filled with Range requests (`Range: bytes=…` and
/// `If-Range: <ETag>`) on the stream of the track, in this order:
/// 1. the head (Options::headBytes) and the tail (Options::tailBytes, with
///    a suffix range when the size is not known yet), which the decoders
///    read before anything else;
/// 2. the rest, in order from the read head: the last offset given to
///    prioritize() (0 at first), then what is left before it.
/// prioritize() moves the read head for a seek: a part that is not there
/// and not on its way gets the next connection, or the one that serves
/// another part. At most connectionLimit() requests are under way: every
/// one of Options::maxConnections, unless Options::acquireConnection grants
/// them one by one (AudioCache's cap per server, plan F4b decision 4a).
///
/// The ETag of the first answer is the file's: an answer with another one,
/// or a whole file instead of a range (If-Range did not match), means the
/// file changed on the server, and everything starts again (restarted()).
///
/// The network and the state live on the thread of this object (the main
/// thread); the file is written on a thread of its own, and a part counts
/// as downloaded once it is written. waitFor(), contains() and the other
/// const accessors can be called from any thread.
class ProgressiveDownload : public QObject {
    Q_OBJECT
  public:
    static constexpr qint64 kHeadBytes = 256 * 1024;
    static constexpr qint64 kTailBytes = 1024 * 1024;
    static constexpr qint64 kNearBytes = 512 * 1024;

    struct Options {
        /// The file it writes: its final path in the cache (D4).
        QString path;
        /// The API path of the stream, e.g.
        /// "/api/tracks/by-entity/<uid>/stream".
        QString streamPath;
        /// The Client of the server; nullptr if there is none (any more).
        std::function<Client*()> client;
        /// The expected size (the server's `byte_length`), -1 if unknown:
        /// the first answer tells it then.
        qint64 byteLength = -1;
        qint64 headBytes = kHeadBytes;
        qint64 tailBytes = kTailBytes;
        int maxConnections = 2;
        /// A part this close ahead of a connection is served by it: a seek
        /// there needs no request of its own.
        qint64 nearBytes = kNearBytes;
        /// How often rangesChanged() is sent while new parts are written.
        int persistIntervalMs = 2000;
        /// Requests in a row that may break off or fail before anything
        /// of them arrives, the first included.
        int maxAttempts = 3;
        /// If set, the download starts with one connection and asks this
        /// before it opens each one more, up to maxConnections: true grants
        /// it. A connection it no longer needs goes back at once
        /// (connectionReleased()). Called on the thread of this object; it
        /// must not call back into it.
        std::function<bool()> acquireConnection;
    };

    /// What a download resumes from: the parts that its file already has,
    /// of the stream whose ETag was `etag`. Without an ETag nothing is
    /// resumed: the parts could be of another file.
    struct Resume {
        QString etag;
        qint64 byteLength = -1;
        RangeMap ranges;
    };

    enum class State {
        /// Not started yet.
        Idle,
        Active,
        /// Stopped by pause(); start() goes on.
        Paused,
        /// The whole file is written and has the size it should.
        Complete,
        /// For good: failed() said why.
        Failed,
    };

    enum class WaitResult {
        /// The bytes are in the file.
        Ready,
        /// The CancelToken stopped the wait.
        Cancelled,
        /// The download failed, or waitFor() was called on the thread that
        /// downloads, where waiting would never end.
        Failed,
    };

    explicit ProgressiveDownload(Options options, QObject* parent = nullptr);
    ~ProgressiveDownload() override;

    ProgressiveDownload(const ProgressiveDownload&) = delete;
    ProgressiveDownload& operator=(const ProgressiveDownload&) = delete;

    const QString& path() const {
        return m_options.path;
    }

    /// Starts or goes on, from `resume` the first time: the file keeps the
    /// parts it has if the ETag is given. Main thread only.
    void start(const Resume& resume);
    void start() {
        start(Resume());
    }
    /// Stops the requests; what is written stays and rangesChanged() is
    /// sent. start() goes on from there. Main thread only.
    void pause();
    /// Ends the download for good with `error`, e.g. when the cache has no
    /// room for the file. Main thread only.
    void fail(const crate::Error& error);

    /// Moves the read head to `offset`, for a seek: from there on, the
    /// download goes on from it. Never waits; any thread. Without a
    /// connection to spare, it moves the one farthest from the read head.
    void prioritize(qint64 offset);

    /// How many requests may be under way at once. Main thread only.
    int connectionLimit() const {
        return m_connectionLimit;
    }
    /// Lowers (or raises) connectionLimit(), within [1, maxConnections]:
    /// the requests beyond it stop, the one farthest from the read head
    /// first, and their parts are fetched again later. Main thread only.
    void setConnectionLimit(int limit);
    /// A connection may be free: the download asks for it
    /// (Options::acquireConnection) if it has a part to fetch. Main thread
    /// only.
    void offerConnection();

    /// Blocks until all of [offset, offset + length) is in the file, the
    /// token is cancelled or the download fails: never with a part of it.
    /// A part that is not there is prioritized. For the threads that read
    /// the file (plan F4b.PR2), never the thread of this object: there it
    /// does not wait, and fails unless the bytes are there.
    WaitResult waitFor(qint64 offset, qint64 length, const CancelToken& token) const;
    /// Whether all of [offset, offset + length) is in the file. Any thread.
    bool contains(qint64 offset, qint64 length) const;

    /// The parts that are in the file. Any thread.
    RangeMap downloadedRanges() const;
    /// The size of the file; -1 until it is known. Any thread.
    qint64 byteLength() const;
    QString etag() const;
    /// Goes up each time the download restarts (restarted()): bytes read
    /// under another generation are of another file. Any thread.
    quint64 generation() const;
    State state() const;
    /// Why it failed, once it did.
    std::optional<crate::Error> error() const;
    /// What a later download of the same file resumes from. Any thread.
    Resume resumeState() const;

  signals:
    /// The size of the file is known: from Options::byteLength at start(),
    /// or from the first answer.
    void sizeKnown(qint64 byteLength);
    /// More of the file was written: `bytesDownloaded` of `byteLength`.
    void progress(qint64 bytesDownloaded, qint64 byteLength);
    /// The parts in the file changed: resumeState() is worth keeping. Sent
    /// at most every Options::persistIntervalMs, on pause() and when it
    /// restarts.
    void rangesChanged();
    /// The file changed on the server: what was downloaded is gone, and
    /// the new file comes from the start.
    void restarted();
    /// The whole file is written and has its size.
    void completed();
    void failed(const crate::Error& error);
    /// Sent by AudioCache when the last handle it gave out goes.
    void unused();
    /// connectionLimit() went down by itself: with Options::acquireConnection,
    /// a connection it no longer needs is free for others.
    void connectionReleased();

  private:
    struct Shared;
    struct Connection;
    using ConnectionPtr = std::shared_ptr<Connection>;

    enum class Purpose {
        Head,
        Tail,
        /// Everything else, from the read head.
        Body,
    };

    bool isOwnerThread() const;
    void schedule();
    /// The next part to fetch, by the order of the class comment; nullopt
    /// if every part is there or on its way.
    std::optional<std::pair<ByteRange, Purpose>> nextPart() const;
    /// What is there or on its way, here.
    RangeMap claimed() const;
    /// A connection to drop for a part at the read head, when all are busy:
    /// the one farthest from it, but never the head's or the tail's.
    ConnectionPtr connectionToReplace(qint64 offset) const;
    /// Whether one more connection may open: below the limit, or granted
    /// by Options::acquireConnection, which raises it.
    bool mayOpenConnection();
    void open(const ByteRange& range, Purpose purpose, bool suffix);
    void onHeaders(const ConnectionPtr& pConnection);
    void onBody(const ConnectionPtr& pConnection, const QByteArray& chunk);
    void onFinished(const ConnectionPtr& pConnection, const crate::JsonResult& result);
    void drop(const ConnectionPtr& pConnection);
    void dropAll();
    void setSize(qint64 byteLength);
    /// Starts again with the file of `etag`: everything downloaded goes,
    /// and every connection but `pKeep`, which brings the new file.
    void restart(const QString& etag, qint64 byteLength, const ConnectionPtr& pKeep);
    void write(qint64 offset, const QByteArray& chunk);
    void onWritten();
    /// Once every part has arrived: closes the file and checks its size.
    void checkComplete();
    void finishFailed(const crate::Error& error);

    Options m_options;
    /// What the writer thread and the readers share with this object.
    std::shared_ptr<Shared> m_pShared;
    std::vector<ConnectionPtr> m_connections;
    /// What has arrived and was handed to the writer, here.
    RangeMap m_received;
    qint64 m_readHead = 0;
    int m_connectionLimit = 1;
    /// Requests in a row that failed before anything of them arrived.
    int m_failures = 0;
    bool m_finalizing = false;
    bool m_unpersisted = false;
    QTimer m_persistTimer;
};

} // namespace crate::cache
