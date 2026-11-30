// --smoke-test-stems (crate/stems/stemsmoketest.h): the packaging CI
// separates a short file with each installed package's ONNX Runtime.

#include "crate/stems/stemsmoketest.h"

#include <gtest/gtest.h>

#include <QDir>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <cmath>
#include <limits>
#include <numbers>
#include <vector>

#include "crate/stems/stemdsp.h"
#include "test/crate/wavwriter.h"
#include "test/mixxxtest.h"
#include "test/soundsourceproviderregistration.h"

namespace {

using crate::StemBuffer;
using crate::StemModel;
using crate::StemSeparationSource;
using crate::smoke::checkStems;
using crate::smoke::StemsSmokeTest;
namespace stemdsp = crate::stemdsp;

constexpr int kWaitMs = 30000;

/// Each source is a quarter of the mix, or silence.
class QuarterModel : public StemModel {
  public:
    explicit QuarterModel(float gain = 0.25f)
            : m_gain(gain) {
    }

    bool run(std::span<const float> mix,
            std::span<const float> spec,
            std::vector<float>* pSpecOut,
            std::vector<float>* pWaveOut,
            QString* pError) override {
        Q_UNUSED(pError);
        pSpecOut->assign(stemdsp::kSources * spec.size(), 0.0f);
        pWaveOut->resize(stemdsp::kSources * mix.size());
        for (int source = 0; source < stemdsp::kSources; ++source) {
            for (std::size_t i = 0; i < mix.size(); ++i) {
                (*pWaveOut)[static_cast<std::size_t>(source) * mix.size() + i] = mix[i] * m_gain;
            }
        }
        return true;
    }
    void abort() override {
    }
    void clearAbort() override {
    }
    QString description() const override {
        return QStringLiteral("quarter");
    }

  private:
    const float m_gain;
};

/// Stems of `frames` frames, every value `value`.
StemBuffer stemsOf(SINT frames, float value) {
    StemBuffer stems;
    StemSeparationSource source;
    source.frames = frames;
    stems.begin(source, nullptr);
    const std::vector<float> block(
            static_cast<std::size_t>(stemdsp::kSources * stemdsp::kChannels * frames), value);
    stems.write(0, frames, block, nullptr);
    return stems;
}

class CrateStemsSmokeTest : public MixxxTest, SoundSourceProviderRegistration {
  protected:
    void SetUp() override {
        ASSERT_TRUE(m_root.isValid());
        m_audio = QDir(m_root.path()).filePath(QStringLiteral("mix.wav"));
        // Two seconds of a 220 Hz tone
        crate::test::writeWav(m_audio, 44100, 2 * 44100, [](SINT frame, int channel) {
            Q_UNUSED(channel);
            return static_cast<int>(std::lround(
                    9000.0 * std::sin(2.0 * std::numbers::pi * 220.0 * frame / 44100.0)));
        });
    }

    QTemporaryDir m_root;
    QString m_audio;
};

} // namespace

TEST_F(CrateStemsSmokeTest, StemsPassWhenCompleteFiniteAndAudible) {
    EXPECT_TRUE(checkStems(stemsOf(1000, 0.1f)).isEmpty());
}

TEST_F(CrateStemsSmokeTest, SilentStemsFail) {
    EXPECT_TRUE(checkStems(stemsOf(1000, 0.0f)).contains(QStringLiteral("silent")));
}

TEST_F(CrateStemsSmokeTest, StemsThatAreNotNumbersFail) {
    EXPECT_FALSE(checkStems(stemsOf(1000, std::numeric_limits<float>::quiet_NaN())).isEmpty());
}

TEST_F(CrateStemsSmokeTest, IncompleteStemsFail) {
    StemBuffer stems;
    StemSeparationSource source;
    source.frames = 1000;
    stems.begin(source, nullptr);
    const std::vector<float> half(stemdsp::kSources * stemdsp::kChannels * 500, 0.1f);
    stems.write(0, 500, half, nullptr);

    EXPECT_TRUE(checkStems(stems).contains(QStringLiteral("500 of 1000")));
}

TEST_F(CrateStemsSmokeTest, SeparatesTheAudioFileAndPasses) {
    StemsSmokeTest smokeTest(QStringLiteral("model.onnx"), m_audio, [](QString* pError) {
        Q_UNUSED(pError);
        return std::make_unique<QuarterModel>();
    });
    QSignalSpy finished(&smokeTest, &StemsSmokeTest::finished);

    smokeTest.start();

    ASSERT_TRUE(finished.wait(kWaitMs));
    EXPECT_TRUE(finished.first().first().toBool());
    EXPECT_TRUE(smokeTest.passed());
}

TEST_F(CrateStemsSmokeTest, FailsWhenTheModelDoesNotLoad) {
    StemsSmokeTest smokeTest(QStringLiteral("model.onnx"), m_audio, [](QString* pError) {
        *pError = QStringLiteral("not an htdemucs graph");
        return std::unique_ptr<StemModel>();
    });
    QSignalSpy finished(&smokeTest, &StemsSmokeTest::finished);

    smokeTest.start();

    ASSERT_TRUE(finished.count() == 1 || finished.wait(kWaitMs));
    EXPECT_FALSE(finished.first().first().toBool());
    EXPECT_FALSE(smokeTest.passed());
}

TEST_F(CrateStemsSmokeTest, FailsOnSilentStems) {
    StemsSmokeTest smokeTest(QStringLiteral("model.onnx"), m_audio, [](QString* pError) {
        Q_UNUSED(pError);
        return std::make_unique<QuarterModel>(0.0f);
    });
    QSignalSpy finished(&smokeTest, &StemsSmokeTest::finished);

    smokeTest.start();

    ASSERT_TRUE(finished.wait(kWaitMs));
    EXPECT_FALSE(smokeTest.passed());
}
