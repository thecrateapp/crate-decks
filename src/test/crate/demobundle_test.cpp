// The demo bundle of the decks.cratemusic.app hero (Task 2 of the site
// plan): a pure export of what a G4 render played, so the site draws and
// plays the same transition. Only derived data (demo.json) and the main
// output (mix.wav); no Mixxx code is involved.

#include "test/crate/demobundle.h"

#include <gtest/gtest.h>

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtEndian>
#include <cmath>
#include <optional>

namespace {

constexpr int kSampleRate = 44100;
constexpr int kFrames = 2 * kSampleRate; // 2 s

crate::test::DemoInput makeInput() {
    crate::test::DemoInput in;
    in.id = QStringLiteral("out-uid-in-uid");
    in.mode = QStringLiteral("beatmatch");
    in.sampleRate = kSampleRate;
    in.startS = 0.5;
    in.endS = 1.75;
    in.entryS = 0.6;
    in.bassHandoffS = 1.25;
    in.outgoing = {QStringLiteral("Spike A"),
            QStringLiteral("Artist A"),
            124.0,
            QStringLiteral("8A")};
    in.incoming = {QStringLiteral("Spike B"),
            QStringLiteral("Artist B"),
            124.0,
            QStringLiteral("9A")};
    in.mix.assign(2 * kFrames, 0.0f);
    in.solo[0].assign(2 * kFrames, 0.0f);
    in.solo[1].assign(2 * kFrames, 0.0f);
    // One row per 1024-frame callback, as the harness runs them
    for (int i = 0; i * 1024 < kFrames; ++i) {
        const double tS = i * 1024.0 / kSampleRate;
        crate::test::DemoTraceRow row;
        row.tS = tS;
        row.gain[0] = tS / 2.0;
        row.gain[1] = 1.0;
        row.lowDb[0] = -6.0 * tS;
        row.lowDb[1] = 0.0;
        row.xfader = tS - 1.0;
        in.trace.append(row);
    }
    return in;
}

QJsonObject writeAndRead(const crate::test::DemoInput& in, const QString& dir) {
    EXPECT_TRUE(crate::test::writeDemoBundle(dir, in));
    QFile file(QDir(dir).filePath(QStringLiteral("demo.json")));
    EXPECT_TRUE(file.open(QIODevice::ReadOnly));
    return QJsonDocument::fromJson(file.readAll()).object();
}

} // namespace

TEST(DemoBundleTest, WritesCurvesAt30HzFromTrace) {
    QTemporaryDir dir;
    const QJsonObject json = writeAndRead(makeInput(), dir.path());
    const QJsonObject curves = json.value(QStringLiteral("curves")).toObject();
    ASSERT_EQ(30.0, curves.value(QStringLiteral("rateHz")).toDouble());
    const QJsonArray gainOut = curves.value(QStringLiteral("gainOut")).toArray();
    const QJsonArray gainIn = curves.value(QStringLiteral("gainIn")).toArray();
    const QJsonArray lowOut = curves.value(QStringLiteral("lowOut")).toArray();
    const QJsonArray lowIn = curves.value(QStringLiteral("lowIn")).toArray();
    const QJsonArray xfader = curves.value(QStringLiteral("xfader")).toArray();
    ASSERT_EQ(60, gainOut.size());
    ASSERT_EQ(60, lowOut.size());
    ASSERT_EQ(60, xfader.size());
    for (int i = 0; i < 60; ++i) {
        const double tS = i / 30.0;
        // gainIn is a constant 1, so the shared gain scale is 1 and the
        // outgoing ramp keeps its values; every channel interpolates the
        // trace at i/30 s
        EXPECT_NEAR(tS / 2.0, gainOut[i].toDouble(), 0.001) << i;
        EXPECT_DOUBLE_EQ(1.0, gainIn[i].toDouble()) << i;
        EXPECT_NEAR(1.0 - 6.0 * tS / 24.0, lowOut[i].toDouble(), 0.001) << i;
        EXPECT_DOUBLE_EQ(1.0, lowIn[i].toDouble()) << i;
        EXPECT_NEAR(tS / 2.0, xfader[i].toDouble(), 0.001) << i;
    }
}

TEST(DemoBundleTest, WaveformEnergyPer10ms) {
    crate::test::DemoInput in = makeInput();
    // As in WaveformPeaksPer10ms: the RMS of both channels of each bin is
    // peak * sqrt((1 + 1/4) / 2), on the same scale as the peaks
    for (int bin = 0; bin < 200; ++bin) {
        const float peak = static_cast<float>(bin + 1) / 200.0f;
        for (int frame = bin * 441; frame < (bin + 1) * 441; ++frame) {
            in.solo[0][2 * frame] = -peak;
            in.solo[0][2 * frame + 1] = peak / 2.0f;
        }
    }
    QTemporaryDir dir;
    const QJsonObject json = writeAndRead(in, dir.path());
    const QJsonObject waveform = json.value(QStringLiteral("waveform")).toObject();
    const QJsonArray out = waveform.value(QStringLiteral("outRms")).toArray();
    const QJsonArray incoming = waveform.value(QStringLiteral("inRms")).toArray();
    ASSERT_EQ(200, out.size());
    ASSERT_EQ(200, incoming.size());
    for (int bin = 0; bin < 200; ++bin) {
        EXPECT_NEAR((bin + 1) / 200.0 * 0.790569, out[bin].toDouble(), 0.001) << bin;
        EXPECT_EQ(0.0, incoming[bin].toDouble()) << bin;
    }
}

TEST(DemoBundleTest, WaveformPeaksPer10ms) {
    crate::test::DemoInput in = makeInput();
    // Each 10 ms bin of the outgoing deck has a known peak: the left channel
    // carries it negative, the right at half; the incoming deck is silent
    for (int bin = 0; bin < 200; ++bin) {
        const float peak = static_cast<float>(bin + 1) / 200.0f;
        for (int frame = bin * 441; frame < (bin + 1) * 441; ++frame) {
            in.solo[0][2 * frame] = -peak;
            in.solo[0][2 * frame + 1] = peak / 2.0f;
        }
    }
    QTemporaryDir dir;
    const QJsonObject json = writeAndRead(in, dir.path());
    const QJsonObject waveform = json.value(QStringLiteral("waveform")).toObject();
    ASSERT_EQ(100.0, waveform.value(QStringLiteral("rateHz")).toDouble());
    const QJsonArray out = waveform.value(QStringLiteral("out")).toArray();
    const QJsonArray incoming = waveform.value(QStringLiteral("in")).toArray();
    ASSERT_EQ(200, out.size());
    ASSERT_EQ(200, incoming.size());
    for (int bin = 0; bin < 200; ++bin) {
        EXPECT_NEAR((bin + 1) / 200.0, out[bin].toDouble(), 0.001) << bin;
        EXPECT_DOUBLE_EQ(0.0, incoming[bin].toDouble()) << bin;
    }
}

TEST(DemoBundleTest, JsonHasSchemaAndBothTracks) {
    QTemporaryDir dir;
    const QJsonObject json = writeAndRead(makeInput(), dir.path());
    EXPECT_EQ(QStringLiteral("decks-demo/1"), json.value(QStringLiteral("schema")).toString());
    EXPECT_EQ(QStringLiteral("out-uid-in-uid"), json.value(QStringLiteral("id")).toString());
    EXPECT_EQ(QStringLiteral("beatmatch"), json.value(QStringLiteral("mode")).toString());
    EXPECT_DOUBLE_EQ(2.0, json.value(QStringLiteral("durationS")).toDouble());
    const QJsonObject outgoing = json.value(QStringLiteral("outgoing")).toObject();
    EXPECT_EQ(QStringLiteral("Spike A"), outgoing.value(QStringLiteral("title")).toString());
    EXPECT_EQ(QStringLiteral("Artist A"), outgoing.value(QStringLiteral("artist")).toString());
    EXPECT_DOUBLE_EQ(124.0, outgoing.value(QStringLiteral("bpm")).toDouble());
    EXPECT_EQ(QStringLiteral("8A"), outgoing.value(QStringLiteral("camelot")).toString());
    const QJsonObject incoming = json.value(QStringLiteral("incoming")).toObject();
    EXPECT_EQ(QStringLiteral("Spike B"), incoming.value(QStringLiteral("title")).toString());
    EXPECT_EQ(QStringLiteral("9A"), incoming.value(QStringLiteral("camelot")).toString());
    const QJsonObject plan = json.value(QStringLiteral("plan")).toObject();
    EXPECT_DOUBLE_EQ(0.5, plan.value(QStringLiteral("startS")).toDouble());
    EXPECT_DOUBLE_EQ(1.75, plan.value(QStringLiteral("endS")).toDouble());
    EXPECT_DOUBLE_EQ(0.6, plan.value(QStringLiteral("entryS")).toDouble());
    EXPECT_DOUBLE_EQ(1.25, plan.value(QStringLiteral("bassHandoffS")).toDouble());
    EXPECT_EQ(30.0,
            json.value(QStringLiteral("curves"))
                    .toObject()
                    .value(QStringLiteral("rateHz"))
                    .toDouble());
    EXPECT_EQ(100.0,
            json.value(QStringLiteral("waveform"))
                    .toObject()
                    .value(QStringLiteral("rateHz"))
                    .toDouble());

    // mix.wav: the main output as rendered, 32-bit float stereo at the
    // render's own sample rate
    QFile wav(dir.filePath(QStringLiteral("mix.wav")));
    ASSERT_TRUE(wav.open(QIODevice::ReadOnly));
    const QByteArray data = wav.readAll();
    ASSERT_EQ(44 + 2 * kFrames * 4, data.size());
    EXPECT_EQ(QByteArray("RIFF"), data.mid(0, 4));
    EXPECT_EQ(QByteArray("WAVEfmt "), data.mid(8, 8));
    const auto at16 = [&data](int offset) {
        return qFromLittleEndian<quint16>(data.constData() + offset);
    };
    const auto at32 = [&data](int offset) {
        return qFromLittleEndian<quint32>(data.constData() + offset);
    };
    EXPECT_EQ(3, at16(20)); // IEEE float
    EXPECT_EQ(2, at16(22));
    EXPECT_EQ(kSampleRate, at32(24));
    EXPECT_EQ(QByteArray("data"), data.mid(36, 4));
    EXPECT_EQ(2 * kFrames * 4, at32(40));
}

TEST(DemoBundleTest, NoBassHandoffWritesNull) {
    crate::test::DemoInput in = makeInput();
    in.bassHandoffS = std::nullopt;
    QTemporaryDir dir;
    const QJsonObject json = writeAndRead(in, dir.path());
    EXPECT_TRUE(json.value(QStringLiteral("plan"))
                    .toObject()
                    .value(QStringLiteral("bassHandoffS"))
                    .isNull());
}
