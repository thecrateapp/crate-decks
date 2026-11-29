#pragma once

#include <QList>
#include <QPointer>
#include <QWidget>
#include <utility>

#include "crate/ui/widgets/instrumentpainter.h"

namespace crate::playback {
class ProgressiveGuard;
} // namespace crate::playback

namespace crate::widgets {

/// The downloaded parts of a track that a deck plays while it downloads
/// (design D14, plan F4b.PR3), as a lane of strokeHairline under the
/// overview with StackMap's grammar (stack-map.css, as LevelRing): a track
/// in border along the whole track, and the parts that are there in
/// accentHi, at the place of the overview they belong to. Transparent while
/// the deck reads no download. It is a view of the deck's
/// ProgressiveGuard, and repaints only when its ranges change.
class DownloadedRanges : public QWidget {
    Q_OBJECT
  public:
    explicit DownloadedRanges(const InstrumentStyle& style = InstrumentStyle::installed(),
            QWidget* pParent = nullptr);

    /// The deck it shows; nullptr for none.
    void setGuard(playback::ProgressiveGuard* pGuard);
    /// The downloaded parts as [start, end) fractions of the track, and
    /// whether the lane shows at all (setGuard() keeps them).
    void setRanges(const QList<std::pair<double, double>>& ranges, bool active);

    bool isActive() const {
        return m_active;
    }
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

  protected:
    void paintEvent(QPaintEvent* pEvent) override;

  private:
    void follow();

    const InstrumentStyle m_style;
    QPointer<playback::ProgressiveGuard> m_pGuard;
    QList<std::pair<double, double>> m_ranges;
    bool m_active = false;
};

} // namespace crate::widgets
