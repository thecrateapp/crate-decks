#include "crate/playback/audiospan.h"

#include <gtest/gtest.h>

#include <QFile>
#include <QtEndian>

#include "test/mixxxtest.h"

namespace {

using crate::playback::AudioSpan;
using crate::playback::ByteReader;
using crate::playback::findAudioSpan;

class AudioSpanTest : public MixxxTest {
  protected:
    QByteArray bytesOf(QStringView suffix) const {
        QFile file(getTestFile(suffix));
        EXPECT_TRUE(file.open(QIODevice::ReadOnly));
        return file.readAll();
    }

    /// Reads `bytes`, as far as `available` of them are there.
    static ByteReader readerOf(const QByteArray& bytes, qint64 available = -1) {
        return [bytes, available](qint64 offset, qint64 length) -> std::optional<QByteArray> {
            const qint64 there = available < 0 ? bytes.size() : available;
            if (offset < 0 || offset + length > there) {
                return std::nullopt;
            }
            return bytes.mid(offset, length);
        };
    }
};

TEST_F(AudioSpanTest, FlacAudioStartsAfterItsMetadataBlocks) {
    const QByteArray flac = bytesOf(u".flac");
    const std::optional<AudioSpan> span =
            findAudioSpan(QStringLiteral("flac"), flac.size(), readerOf(flac));
    ASSERT_TRUE(span);
    EXPECT_EQ(flac.size(), span->end);
    // The test file has a cover: its audio starts well into the file
    EXPECT_GT(span->start, 1024);
    // A frame header: 14 bits of sync, 0b11111111111110
    const auto* const p = reinterpret_cast<const uchar*>(flac.constData() + span->start);
    EXPECT_EQ(0xff, p[0]);
    EXPECT_EQ(0xf8, p[1] & 0xfe);
}

TEST_F(AudioSpanTest, Mp4AudioIsItsMdatBox) {
    for (const QStringView suffix : {u"-ffmpeg-aac.m4a", u"-itunes-12.7.0-alac.m4a"}) {
        SCOPED_TRACE(suffix.toString().toStdString());
        const QByteArray m4a = bytesOf(suffix);
        const std::optional<AudioSpan> span =
                findAudioSpan(QStringLiteral("m4a"), m4a.size(), readerOf(m4a));
        ASSERT_TRUE(span);
        EXPECT_EQ(QByteArrayLiteral("mdat"), m4a.mid(span->start - 4, 4));
        const qint64 boxSize = qFromBigEndian<quint32>(m4a.constData() + span->start - 8);
        EXPECT_EQ(span->start - 8 + boxSize, span->end);
    }
}

TEST_F(AudioSpanTest, OpusAudioStartsAtItsFirstAudioPage) {
    const QByteArray opus = bytesOf(u".opus");
    const std::optional<AudioSpan> span =
            findAudioSpan(QStringLiteral("opus"), opus.size(), readerOf(opus));
    ASSERT_TRUE(span);
    EXPECT_GT(span->start, 0);
    EXPECT_EQ(opus.size(), span->end);
    EXPECT_EQ(QByteArrayLiteral("OggS"), opus.mid(span->start, 4));
    EXPECT_NE(0, qFromLittleEndian<qint64>(opus.constData() + span->start + 6));
    // OpusHead and OpusTags come before it
    EXPECT_TRUE(opus.left(span->start).contains("OpusHead"));
    EXPECT_TRUE(opus.left(span->start).contains("OpusTags"));
}

TEST_F(AudioSpanTest, WaitsForTheBytesItNeeds) {
    const QByteArray flac = bytesOf(u".flac");
    const std::optional<AudioSpan> whole =
            findAudioSpan(QStringLiteral("flac"), flac.size(), readerOf(flac));
    ASSERT_TRUE(whole);
    // Only the first bytes: its last metadata block header is not there
    EXPECT_FALSE(findAudioSpan(QStringLiteral("flac"), flac.size(), readerOf(flac, 64)));
    // Up to the audio: found
    EXPECT_EQ(whole,
            findAudioSpan(QStringLiteral("flac"),
                    flac.size(),
                    readerOf(flac, whole->start)));
}

TEST_F(AudioSpanTest, WholeFileForWhatItCannotFollow) {
    const QByteArray garbage(4096, 'x');
    EXPECT_EQ((AudioSpan{0, 4096}),
            findAudioSpan(QStringLiteral("flac"), garbage.size(), readerOf(garbage)));
    EXPECT_EQ((AudioSpan{0, 4096}),
            findAudioSpan(QStringLiteral("wav"), garbage.size(), readerOf(garbage)));
    EXPECT_FALSE(findAudioSpan(QStringLiteral("flac"), 0, readerOf(garbage)));
}

} // namespace
