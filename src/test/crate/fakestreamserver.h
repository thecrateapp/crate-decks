#pragma once

#include <gtest/gtest.h>

#include <QByteArray>
#include <QHash>
#include <QSet>
#include <algorithm>
#include <functional>
#include <utility>

#include "test/crate/fakecratenetwork.h"

namespace crate::test {

/// Answers the stream requests as the Crate server does (Starlette's
/// FileResponse): a 206 with the range asked for, the whole file (200) when
/// If-Range does not match, 416 for a range past the end.
class StreamServer {
  public:
    StreamServer(FakeNetworkAccessManager* pNetwork, QByteArray file, QByteArray fileEtag)
            : content(std::move(file)),
              etag(std::move(fileEtag)),
              m_pNetwork(pNetwork) {
    }

    /// The file it serves, and its ETag.
    QByteArray content;
    QByteArray etag;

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

    /// Whether request `index` has its status and headers.
    bool isAnswered(int index) const {
        return m_answers.contains(index);
    }
    /// Whether request `index` is still open: neither finished nor aborted.
    bool isOpen(int index) const {
        const FakeReply* const pReply = replyOf(index);
        return pReply && !pReply->isFinished();
    }

    /// The part of the file request `index` asks for, [start, end).
    std::pair<qint64, qint64> requestedRangeOf(int index) const {
        const qint64 size = content.size();
        const QByteArray range = rangeOf(index);
        if (!range.startsWith("bytes=")) {
            return {0, size};
        }
        const QByteArray spec = range.mid(6);
        const qsizetype dash = spec.indexOf('-');
        if (dash == 0) {
            return {std::max<qint64>(0, size - spec.mid(1).toLongLong()), size};
        }
        const QByteArray last = spec.mid(dash + 1);
        return {spec.left(dash).toLongLong(),
                last.isEmpty() ? size : std::min(size, last.toLongLong() + 1)};
    }

    /// Answers every open request whose range `serves` accepts (every one
    /// by default), then sends up to `bytes` more of its body (all of it if
    /// negative): a download at a controlled pace. Returns how many bytes it
    /// sent.
    qint64 pump(qint64 bytes,
            const std::function<bool(qint64 start, qint64 end)>& serves = nullptr) {
        qint64 sentBytes = 0;
        for (int index = 0; index < m_pNetwork->sent.size(); ++index) {
            if (!isOpen(index)) {
                continue;
            }
            const auto [start, end] = requestedRangeOf(index);
            if (serves && !serves(start, end)) {
                continue;
            }
            if (!isAnswered(index)) {
                answer(index);
                if (!isAnswered(index) || !isOpen(index)) {
                    continue;
                }
            }
            const qint64 before = m_answers.value(index).sent;
            send(index, bytes);
            sentBytes += m_answers.value(index).sent - before;
        }
        return sentBytes;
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

} // namespace crate::test
