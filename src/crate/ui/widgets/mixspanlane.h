#pragma once

#include <QColor>
#include <QWidget>
#include <optional>
#include <utility>

#include "crate/smartmix/livemix.h"
#include "crate/ui/widgets/instrumentpainter.h"

namespace crate {

/// The part of the track on the deck `group` that the transition takes, as
/// [start, end] fractions: from its start to its end on the outgoing track,
/// from the entry for as long on the incoming one. None outside it.
std::optional<std::pair<double, double>> mixSpanOf(const QString& group,
        const std::optional<LiveMix::Snapshot>& snapshot,
        double trackDurationMs);

namespace widgets {

/// That span as a "1 5" hairline in the deck's colour under the overview.
/// Transparent without one.
class MixSpanLane : public QWidget {
    Q_OBJECT
  public:
    MixSpanLane(const QColor& colour,
            const InstrumentStyle& style = InstrumentStyle::installed(),
            QWidget* pParent = nullptr);

    void setSpan(const std::optional<std::pair<double, double>>& span);
    const std::optional<std::pair<double, double>>& span() const {
        return m_span;
    }

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

  protected:
    void paintEvent(QPaintEvent* pEvent) override;

  private:
    const QColor m_colour;
    const InstrumentStyle m_style;
    std::optional<std::pair<double, double>> m_span;
};

} // namespace widgets
} // namespace crate
