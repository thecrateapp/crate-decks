#include "crate/cache/rangemap.h"

#include <gtest/gtest.h>

#include <QList>
#include <QString>
#include <optional>

namespace {

using crate::cache::ByteRange;
using crate::cache::RangeMap;

QList<ByteRange> rangesOf(const RangeMap& map) {
    return map.ranges();
}

TEST(RangeMapTest, MergesAdjacentAndOverlapping) {
    RangeMap map;
    map.add(10, 20);
    map.add(30, 40);
    EXPECT_EQ((QList<ByteRange>{{10, 20}, {30, 40}}), rangesOf(map));

    // Adjacent on either side: one range
    map.add(20, 25);
    map.add(28, 30);
    EXPECT_EQ((QList<ByteRange>{{10, 25}, {28, 40}}), rangesOf(map));

    // Overlapping two ranges and the gap between them
    map.add(22, 33);
    EXPECT_EQ((QList<ByteRange>{{10, 40}}), rangesOf(map));

    // Inside an existing range, and empty ranges: nothing changes
    map.add(12, 18);
    map.add(50, 50);
    map.add(60, 55);
    EXPECT_EQ((QList<ByteRange>{{10, 40}}), rangesOf(map));

    // Before all of them, and covering all of them
    map.add(0, 5);
    EXPECT_EQ((QList<ByteRange>{{0, 5}, {10, 40}}), rangesOf(map));
    map.add(0, 100);
    EXPECT_EQ((QList<ByteRange>{{0, 100}}), rangesOf(map));
    EXPECT_EQ(100, map.coveredBytes());
}

TEST(RangeMapTest, ContainsAcrossBoundaries) {
    RangeMap map;
    map.add(0, 100);
    map.add(200, 300);

    EXPECT_TRUE(map.contains(0, 100));
    EXPECT_TRUE(map.contains(50, 50));
    EXPECT_TRUE(map.contains(200, 1));
    EXPECT_TRUE(map.contains(299, 1));
    // One byte past the end of a range, or before its start
    EXPECT_FALSE(map.contains(50, 51));
    EXPECT_FALSE(map.contains(199, 2));
    EXPECT_FALSE(map.contains(300, 1));
    // Across the gap between two ranges
    EXPECT_FALSE(map.contains(90, 120));
    // Nothing is always there
    EXPECT_TRUE(map.contains(150, 0));
    EXPECT_FALSE(RangeMap().contains(0, 1));

    // Once the gap is filled, the same range is there
    map.add(100, 200);
    EXPECT_TRUE(map.contains(90, 120));
    EXPECT_TRUE(map.contains(0, 300));
    EXPECT_FALSE(map.contains(0, 301));
}

TEST(RangeMapTest, FirstGapAfter) {
    RangeMap map;
    map.add(0, 100);
    map.add(200, 300);
    constexpr qint64 kSize = 400;

    // From inside a range: the gap after it
    EXPECT_EQ(std::optional<ByteRange>(ByteRange{100, 200}), map.firstGapAfter(50, kSize));
    // From inside a gap: the rest of that gap
    EXPECT_EQ(std::optional<ByteRange>(ByteRange{150, 200}), map.firstGapAfter(150, kSize));
    // Past the last range, up to the size
    EXPECT_EQ(std::optional<ByteRange>(ByteRange{300, 400}), map.firstGapAfter(250, kSize));
    // Nothing missing after the position
    map.add(300, kSize);
    EXPECT_EQ(std::nullopt, map.firstGapAfter(250, kSize));
    EXPECT_EQ(std::nullopt, map.firstGapAfter(kSize, kSize));
    // An empty map is one gap
    EXPECT_EQ(std::optional<ByteRange>(ByteRange{0, kSize}), RangeMap().firstGapAfter(0, kSize));
    EXPECT_EQ(std::optional<ByteRange>(ByteRange{10, kSize}), RangeMap().firstGapAfter(10, kSize));
    // A negative position starts at 0
    EXPECT_EQ(std::optional<ByteRange>(ByteRange{100, 200}), map.firstGapAfter(-5, kSize));
}

TEST(RangeMapTest, RoundTripsSerialisation) {
    RangeMap map;
    map.add(0, 262144);
    map.add(40894464, 41943040);
    map.add(1048576, 2097152);

    const QString text = map.toString();
    EXPECT_EQ(QStringLiteral("0-262144,1048576-2097152,40894464-41943040"), text);
    EXPECT_EQ(std::optional<RangeMap>(map), RangeMap::fromString(text));

    // Empty both ways
    EXPECT_EQ(QString(), RangeMap().toString());
    EXPECT_EQ(std::optional<RangeMap>(RangeMap()), RangeMap::fromString(QString()));

    // Ranges out of order or overlapping are merged as add() would
    const std::optional<RangeMap> merged = RangeMap::fromString(QStringLiteral("50-60,0-10,5-20"));
    ASSERT_TRUE(merged.has_value());
    EXPECT_EQ((QList<ByteRange>{{0, 20}, {50, 60}}), merged->ranges());

    // Anything else is refused, not read in part
    for (const QString& broken : {QStringLiteral("0-"),
                 QStringLiteral("-10"),
                 QStringLiteral("10-5"),
                 QStringLiteral("a-b"),
                 QStringLiteral("0-10,"),
                 QStringLiteral("0-10;20-30"),
                 QStringLiteral(" 0-10")}) {
        EXPECT_EQ(std::nullopt, RangeMap::fromString(broken)) << qPrintable(broken);
    }
}

} // namespace
