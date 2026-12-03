#include "test/crate/demobundle.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QtEndian>
#include <algorithm>
#include <cmath>

namespace crate::test {
namespace {

constexpr double kCurveRateHz = 30.0;
constexpr double kWaveformRateHz = 100.0;
/// A low EQ cut this deep or deeper reads as 0 on the hero's 0..1 lane.
constexpr double kLowCutFloorDb = -24.0;

double clamp01(double value) {
    return std::clamp(value, 0.0, 1.0);
}

/// Display data, not audio data: 3 decimals keep the JSON light.
double rounded(double value) {
    return std::round(value * 1000.0) / 1000.0;
}

/// A 32-bit float stereo WAV, as the harness writes its renders.
bool writeFloatWav(const QString& path, const std::vector<float>& interleaved, int sampleRate) {
    QByteArray header;
    const auto put32 = [&header](quint32 value) {
        char bytes[4];
        qToLittleEndian(value, bytes);
        header.append(bytes, 4);
    };
    const auto put16 = [&header](quint16 value) {
        char bytes[2];
        qToLittleEndian(value, bytes);
        header.append(bytes, 2);
    };
    const auto dataBytes = static_cast<quint32>(interleaved.size() * sizeof(float));
    header.append("RIFF");
    put32(36 + dataBytes);
    header.append("WAVEfmt ");
    put32(16);
    put16(3); // IEEE float
    put16(2);
    put32(sampleRate);
    put32(sampleRate * 8);
    put16(8);
    put16(32);
    header.append("data");
    put32(dataBytes);
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        return false;
    }
    file.write(header);
    QByteArray data(static_cast<qsizetype>(dataBytes), Qt::Uninitialized);
    for (std::size_t i = 0; i < interleaved.size(); ++i) {
        qToLittleEndian(interleaved[i], data.data() + i * sizeof(float));
    }
    return file.write(data) == data.size();
}

QJsonObject trackJson(const DemoTrackInfo& track) {
    return QJsonObject{
            {QStringLiteral("title"), track.title},
            {QStringLiteral("artist"), track.artist},
            {QStringLiteral("bpm"), track.bpm},
            {QStringLiteral("camelot"), track.camelot},
    };
}

/// The five curves at 30 Hz, interpolated from the trace's callback rows.
/// Both decks' gains share one scale (their trace maximum) so the hero's
/// curves cross where the mix did; the low EQ lane maps a 0 dB cut to 1 and
/// kLowCutFloorDb to 0, and the crossfader lane maps -1..1 to 0..1.
QJsonObject curvesJson(const DemoInput& in) {
    double maxGain = 0.0;
    for (const DemoTraceRow& row : in.trace) {
        maxGain = std::max({maxGain, row.gain[0], row.gain[1]});
    }
    const double gainScale = maxGain > 0.0 ? 1.0 / maxGain : 0.0;
    QJsonArray gainOut;
    QJsonArray gainIn;
    QJsonArray lowOut;
    QJsonArray lowIn;
    QJsonArray xfader;
    const double durationS = static_cast<double>(in.mix.size()) / 2.0 / in.sampleRate;
    const int count = std::max(1, static_cast<int>(std::lround(durationS * kCurveRateHz)));
    qsizetype at = 0;
    for (int i = 0; i < count; ++i) {
        const double tS = i / kCurveRateHz;
        if (in.trace.isEmpty()) {
            gainOut.append(0.0);
            gainIn.append(0.0);
            lowOut.append(1.0);
            lowIn.append(1.0);
            xfader.append(0.5);
            continue;
        }
        while (at + 1 < in.trace.size() && in.trace[at + 1].tS <= tS) {
            ++at;
        }
        const DemoTraceRow& a = in.trace[at];
        const DemoTraceRow& b = in.trace[std::min(at + 1, in.trace.size() - 1)];
        const double f = b.tS > a.tS ? clamp01((tS - a.tS) / (b.tS - a.tS)) : 0.0;
        const auto interpolate = [&a, &b, f](double(DemoTraceRow::* member)[2], int index) {
            return (a.*member)[index] + f * ((b.*member)[index] - (a.*member)[index]);
        };
        gainOut.append(rounded(clamp01(interpolate(&DemoTraceRow::gain, 0) * gainScale)));
        gainIn.append(rounded(clamp01(interpolate(&DemoTraceRow::gain, 1) * gainScale)));
        lowOut.append(rounded(clamp01(
                1.0 - interpolate(&DemoTraceRow::lowDb, 0) / kLowCutFloorDb)));
        lowIn.append(rounded(clamp01(1.0 - interpolate(&DemoTraceRow::lowDb, 1) / kLowCutFloorDb)));
        xfader.append(rounded(clamp01((a.xfader + f * (b.xfader - a.xfader) + 1.0) / 2.0)));
    }
    return QJsonObject{
            {QStringLiteral("rateHz"), kCurveRateHz},
            {QStringLiteral("gainOut"), gainOut},
            {QStringLiteral("gainIn"), gainIn},
            {QStringLiteral("lowOut"), lowOut},
            {QStringLiteral("lowIn"), lowIn},
            {QStringLiteral("xfader"), xfader},
    };
}

/// Each deck's waveform: the peak and the energy (RMS of both channels) of
/// its solo output per 10 ms bin, both scaled by the deck's own maximum peak
/// to 0..1.
QJsonObject waveformJson(const DemoInput& in) {
    const qsizetype binFrames = std::max<qsizetype>(1, in.sampleRate / 100);
    QJsonArray decks[2];
    QJsonArray energies[2];
    for (int deck = 0; deck < 2; ++deck) {
        const std::vector<float>& solo = in.solo[deck];
        const qsizetype frames = static_cast<qsizetype>(solo.size()) / 2;
        const qsizetype bins = frames / binFrames;
        std::vector<double> peaks(static_cast<std::size_t>(bins), 0.0);
        std::vector<double> rms(static_cast<std::size_t>(bins), 0.0);
        double maxPeak = 0.0;
        for (qsizetype bin = 0; bin < bins; ++bin) {
            double peak = 0.0;
            double squares = 0.0;
            for (qsizetype frame = bin * binFrames; frame < (bin + 1) * binFrames; ++frame) {
                const double left = static_cast<double>(solo[2 * frame]);
                const double right = static_cast<double>(solo[2 * frame + 1]);
                peak = std::max({peak, std::abs(left), std::abs(right)});
                squares += left * left + right * right;
            }
            peaks[static_cast<std::size_t>(bin)] = peak;
            rms[static_cast<std::size_t>(bin)] =
                    std::sqrt(squares / (2.0 * static_cast<double>(binFrames)));
            maxPeak = std::max(maxPeak, peak);
        }
        const double scale = maxPeak > 0.0 ? 1.0 / maxPeak : 0.0;
        for (const double peak : peaks) {
            decks[deck].append(rounded(clamp01(peak * scale)));
        }
        for (const double energy : rms) {
            energies[deck].append(rounded(clamp01(energy * scale)));
        }
    }
    return QJsonObject{
            {QStringLiteral("rateHz"), kWaveformRateHz},
            {QStringLiteral("out"), decks[0]},
            {QStringLiteral("in"), decks[1]},
            {QStringLiteral("outRms"), energies[0]},
            {QStringLiteral("inRms"), energies[1]},
    };
}

} // namespace

bool writeDemoBundle(const QString& dir, const DemoInput& in) {
    if (!QDir().mkpath(dir)) {
        return false;
    }
    const QDir outDir(dir);
    if (!writeFloatWav(
                outDir.filePath(QStringLiteral("mix.wav")), in.mix, in.sampleRate)) {
        return false;
    }
    const double durationS = static_cast<double>(in.mix.size()) / 2.0 / in.sampleRate;
    const QJsonObject json{
            {QStringLiteral("schema"), QStringLiteral("decks-demo/1")},
            {QStringLiteral("id"), in.id},
            {QStringLiteral("mode"), in.mode},
            {QStringLiteral("durationS"), durationS},
            {QStringLiteral("outgoing"), trackJson(in.outgoing)},
            {QStringLiteral("incoming"), trackJson(in.incoming)},
            {QStringLiteral("plan"),
                    QJsonObject{
                            {QStringLiteral("startS"), in.startS},
                            {QStringLiteral("endS"), in.endS},
                            {QStringLiteral("entryS"), in.entryS},
                            {QStringLiteral("bassHandoffS"),
                                    in.bassHandoffS ? QJsonValue(*in.bassHandoffS)
                                                    : QJsonValue()},
                    }},
            {QStringLiteral("curves"), curvesJson(in)},
            {QStringLiteral("waveform"), waveformJson(in)},
    };
    QFile file(outDir.filePath(QStringLiteral("demo.json")));
    if (!file.open(QIODevice::WriteOnly)) {
        return false;
    }
    return file.write(QJsonDocument(json).toJson()) != -1;
}

} // namespace crate::test
