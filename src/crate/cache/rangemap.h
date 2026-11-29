#pragma once

#include <QList>
#include <QString>
#include <QStringView>
#include <QtGlobal>
#include <optional>

namespace crate::cache {

/// The bytes [start, end) of a file.
struct ByteRange {
    qint64 start = 0;
    qint64 end = 0;

    qint64 length() const {
        return end - start;
    }
    bool operator==(const ByteRange& other) const = default;
};

/// The parts of a file that are there, as sorted byte ranges that neither
/// overlap nor touch: what a progressive download has written so far
/// (design D14), kept in `crateserver_cache.ranges` to resume.
class RangeMap {
  public:
    /// Adds [start, end), merged with the ranges it overlaps or touches. An
    /// empty range changes nothing.
    void add(qint64 start, qint64 end);
    void add(const ByteRange& range) {
        add(range.start, range.end);
    }
    void clear() {
        m_ranges.clear();
    }

    /// Whether all of [offset, offset + length) is there; nothing always is.
    bool contains(qint64 offset, qint64 length) const;
    /// The first missing part at or after `position` (from 0 if negative),
    /// up to `size`: the rest of the gap `position` is in, or the next gap.
    /// nullopt if nothing is missing there.
    std::optional<ByteRange> firstGapAfter(qint64 position, qint64 size) const;

    bool isEmpty() const {
        return m_ranges.isEmpty();
    }
    /// The bytes there are in all.
    qint64 coveredBytes() const;
    const QList<ByteRange>& ranges() const {
        return m_ranges;
    }

    /// "<start>-<end>,…" in decimal, sorted; empty for an empty map.
    QString toString() const;
    /// The map toString() wrote; nullopt for anything else, which is never
    /// read in part.
    static std::optional<RangeMap> fromString(QStringView text);

    bool operator==(const RangeMap& other) const = default;

  private:
    QList<ByteRange> m_ranges;
};

} // namespace crate::cache
