#include "crate/ui/widgets/downloadedranges.h"

#include <gtest/gtest.h>

#include <QDir>
#include <QImage>
#include <QPainter>

#include "crate/ui/skin/crateskin.h"
#include "crate/ui/widgets/instrumentpainter.h"
#include "preferences/configobject.h"
#include "test/mixxxtest.h"

namespace {

using crate::widgets::DownloadedRanges;
using crate::widgets::InstrumentStyle;

constexpr int kWidth = 200;

class DownloadedRangesTest : public MixxxTest {
  protected:
    void SetUp() override {
        m_style = InstrumentStyle::fromVariables(crate::readSkinVariables(
                QDir(ConfigObject<ConfigValue>::computeResourcePath())
                        .filePath(QStringLiteral("skins/CrateDecks/generated/vars.xml"))));
        ASSERT_TRUE(m_style.isValid());
    }

    /// The lane over the overview's background, as the skin shows it.
    QImage render(DownloadedRanges& lane) const {
        lane.resize(kWidth, lane.sizeHint().height());
        QImage image(lane.size(), QImage::Format_RGB32);
        image.fill(m_style.background);
        QPainter painter(&image);
        lane.render(&painter, QPoint(), QRegion(), QWidget::DrawChildren);
        return image;
    }

    InstrumentStyle m_style;
};

TEST_F(DownloadedRangesTest, OnePixelLaneOfTheDownloadedParts) {
    DownloadedRanges lane(m_style);
    EXPECT_EQ(1, lane.sizeHint().height());
    lane.setRanges({{0.0, 0.25}, {0.5, 0.6}, {0.95, 1.0}}, true);
    const QImage image = render(lane);
    ASSERT_EQ(1, image.height());

    const auto colourAt = [&image](double fraction) {
        return QColor(image.pixel(static_cast<int>(fraction * (kWidth - 1)), 0));
    };
    const QColor accentHi = m_style.accentHi;
    // The track's border is translucent: over the overview's background
    QImage blended(1, 1, QImage::Format_RGB32);
    blended.fill(m_style.background);
    {
        QPainter painter(&blended);
        painter.fillRect(QRect(0, 0, 1, 1), m_style.border);
    }
    const QColor track(blended.pixel(0, 0));
    EXPECT_EQ(accentHi.rgb(), colourAt(0.0).rgb());
    EXPECT_EQ(accentHi.rgb(), colourAt(0.2).rgb());
    EXPECT_EQ(track.rgb(), colourAt(0.3).rgb());
    EXPECT_EQ(track.rgb(), colourAt(0.45).rgb());
    EXPECT_EQ(accentHi.rgb(), colourAt(0.55).rgb());
    EXPECT_EQ(track.rgb(), colourAt(0.8).rgb());
    EXPECT_EQ(accentHi.rgb(), colourAt(1.0).rgb());
    // Pixels in accentHi: a quarter, a tenth and a twentieth
    int lit = 0;
    for (int x = 0; x < kWidth; ++x) {
        lit += QColor(image.pixel(x, 0)).rgb() == accentHi.rgb() ? 1 : 0;
    }
    EXPECT_NEAR(0.4 * kWidth, lit, 2);
}

TEST_F(DownloadedRangesTest, TinyPartStillShows) {
    DownloadedRanges lane(m_style);
    lane.setRanges({{0.5, 0.5001}}, true);
    const QImage image = render(lane);
    EXPECT_EQ(m_style.accentHi.rgb(), QColor(image.pixel(kWidth / 2, 0)).rgb());
}

TEST_F(DownloadedRangesTest, TransparentWithoutADownload) {
    DownloadedRanges lane(m_style);
    lane.setRanges({{0.0, 0.5}}, false);
    const QImage image = render(lane);
    for (int x = 0; x < kWidth; ++x) {
        ASSERT_EQ(m_style.background.rgb(), QColor(image.pixel(x, 0)).rgb());
    }
}

} // namespace
