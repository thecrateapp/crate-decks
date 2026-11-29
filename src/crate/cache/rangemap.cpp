#include "crate/cache/rangemap.h"

#include <QStringList>
#include <algorithm>

namespace crate::cache {

namespace {

/// A non-negative decimal number with nothing around it.
std::optional<qint64> parseOffset(QStringView text) {
    if (text.isEmpty() || !std::all_of(text.cbegin(), text.cend(), [](QChar c) {
            return c.isDigit();
        })) {
        return std::nullopt;
    }
    bool ok = false;
    const qint64 value = text.toLongLong(&ok);
    if (!ok) {
        return std::nullopt;
    }
    return value;
}

} // namespace

void RangeMap::add(qint64 start, qint64 end) {
    start = std::max<qint64>(0, start);
    if (end <= start) {
        return;
    }
    // The first range that ends at or after `start`: it touches or follows
    // the new one
    auto first = std::lower_bound(m_ranges.begin(),
            m_ranges.end(),
            start,
            [](const ByteRange& range, qint64 position) { return range.end < position; });
    auto last = first;
    while (last != m_ranges.end() && last->start <= end) {
        start = std::min(start, last->start);
        end = std::max(end, last->end);
        ++last;
    }
    const auto index = std::distance(m_ranges.begin(), first);
    m_ranges.erase(first, last);
    m_ranges.insert(index, ByteRange{start, end});
}

bool RangeMap::contains(qint64 offset, qint64 length) const {
    if (length <= 0) {
        return true;
    }
    if (offset < 0) {
        return false;
    }
    // The last range that starts at or before `offset`
    const auto after = std::upper_bound(m_ranges.cbegin(),
            m_ranges.cend(),
            offset,
            [](qint64 position, const ByteRange& range) { return position < range.start; });
    if (after == m_ranges.cbegin()) {
        return false;
    }
    const ByteRange& range = *std::prev(after);
    return offset + length <= range.end;
}

std::optional<ByteRange> RangeMap::firstGapAfter(qint64 position, qint64 size) const {
    position = std::max<qint64>(0, position);
    for (const ByteRange& range : m_ranges) {
        if (range.end <= position) {
            continue;
        }
        if (range.start > position) {
            const qint64 end = std::min(range.start, size);
            if (position < end) {
                return ByteRange{position, end};
            }
            return std::nullopt;
        }
        // Inside this range: the gap starts at its end
        position = range.end;
    }
    if (position < size) {
        return ByteRange{position, size};
    }
    return std::nullopt;
}

qint64 RangeMap::coveredBytes() const {
    qint64 bytes = 0;
    for (const ByteRange& range : m_ranges) {
        bytes += range.length();
    }
    return bytes;
}

QString RangeMap::toString() const {
    QStringList parts;
    parts.reserve(m_ranges.size());
    for (const ByteRange& range : m_ranges) {
        parts.append(QString::number(range.start) + QLatin1Char('-') + QString::number(range.end));
    }
    return parts.join(QLatin1Char(','));
}

std::optional<RangeMap> RangeMap::fromString(QStringView text) {
    RangeMap map;
    if (text.isEmpty()) {
        return map;
    }
    const QList<QStringView> parts = text.split(QLatin1Char(','));
    for (const QStringView part : parts) {
        const qsizetype dash = part.indexOf(QLatin1Char('-'));
        if (dash < 0) {
            return std::nullopt;
        }
        const std::optional<qint64> start = parseOffset(part.left(dash));
        const std::optional<qint64> end = parseOffset(part.mid(dash + 1));
        if (!start || !end || *end <= *start) {
            return std::nullopt;
        }
        map.add(*start, *end);
    }
    return map;
}

} // namespace crate::cache
