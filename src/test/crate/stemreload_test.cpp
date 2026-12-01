// Stems that are ready while their track is in a deck (plan ST6.PR1): they
// apply on the next load, a stopped deck reloads by itself and keeps its
// position, and a playing deck is never reloaded.

#include "crate/stems/stemreload.h"

#include <gtest/gtest.h>

#include <cmath>
#include <numbers>

#include "control/controlobject.h"
#include "crate/stems/stemsidecar.h"
#include "mixer/playerinfo.h"
#include "test/crate/sidecardecktest.h"

namespace {

using crate::StemReload;
using crate::StemSidecar;
using crate::test::musicSample;
using crate::test::writeSidecar;
using crate::test::writeWav;

constexpr int kRate = 44100;
constexpr SINT kFrames = 10 * kRate;

float toneStems(int row, SINT frame) {
    const double t = static_cast<double>(frame) / kRate;
    return static_cast<float>(0.1 * std::sin(2.0 * std::numbers::pi * 70.0 * (row + 1) * t));
}

class StemReloadTest : public crate::test::SidecarDeckTest {
  protected:
    void SetUp() override {
        SidecarDeckTest::SetUp();
        m_original = m_dir.filePath(QStringLiteral("track.wav"));
        writeWav(m_original, kRate, kFrames, [](SINT frame, int channel) {
            return musicSample(frame, channel, kRate);
        });
        m_pTrack = Track::newTemporary(m_original);
        StemReload::Options options;
        options.pPlayerInfo = &PlayerInfo::instance();
        options.load = [this](const TrackPointer& pTrack, const QString& group) {
            ++m_loads;
            ASSERT_EQ(m_sGroup1, group);
            m_pMixerDeck1->slotLoadTrack(pTrack, mixxx::StemChannelSelection(), false);
        };
        m_pReload = std::make_unique<StemReload>(options);
        loadAndWait(m_pMixerDeck1.get(), m_pTrack);
        ASSERT_EQ(0.0, control(QStringLiteral("stem_count")));
    }

    double control(const QString& key) {
        return ControlObject::get(ConfigKey(m_sGroup1, key));
    }

    /// The separation finishes and StemJobs says so.
    void stemsFinish() {
        writeSidecar(m_original, kFrames, toneStems);
        m_pReload->onStemsReady(StemSidecar::pathFor(m_original));
    }

    QString m_original;
    TrackPointer m_pTrack;
    std::unique_ptr<StemReload> m_pReload;
    int m_loads = 0;
};

} // namespace

TEST_F(StemReloadTest, StemsApplyOnTheNextLoad) {
    ControlObject::set(ConfigKey(m_sGroup1, QStringLiteral("play")), 1.0);
    ProcessBuffer();
    stemsFinish();
    waitFor([] { return false; }, 100);
    EXPECT_EQ(0.0, control(QStringLiteral("stem_count")));

    ControlObject::set(ConfigKey(m_sGroup1, QStringLiteral("play")), 0.0);
    loadAndWait(m_pMixerDeck1.get(), m_pTrack);
    EXPECT_EQ(4.0, control(QStringLiteral("stem_count")));
}

TEST_F(StemReloadTest, AStoppedDeckReloadsKeepingItsPosition) {
    m_pChannel1->getEngineBuffer()->queueNewPlaypos(
            mixxx::audio::FramePos(123456), EngineBuffer::SEEK_STANDARD);
    ProcessBuffer();
    const double position = control(QStringLiteral("playposition"));
    ASSERT_NEAR(123456.0 / kFrames, position, 1e-6);

    stemsFinish();
    waitFor([this, position] {
        return control(QStringLiteral("stem_count")) == 4.0 &&
                std::abs(control(QStringLiteral("playposition")) - position) < 1e-6;
    });
    EXPECT_EQ(1, m_loads);
    EXPECT_EQ(4.0, control(QStringLiteral("stem_count")));
    EXPECT_NEAR(position, control(QStringLiteral("playposition")), 1e-6);
    EXPECT_EQ(0.0, control(QStringLiteral("play")));
}

TEST_F(StemReloadTest, APlayingDeckIsNeverReloaded) {
    ControlObject::set(ConfigKey(m_sGroup1, QStringLiteral("play")), 1.0);
    ProcessBuffer();
    stemsFinish();
    waitFor([] { return false; }, 100);
    EXPECT_EQ(0, m_loads);
    EXPECT_EQ(1.0, control(QStringLiteral("play")));
    EXPECT_EQ(0.0, control(QStringLiteral("stem_count")));
}
