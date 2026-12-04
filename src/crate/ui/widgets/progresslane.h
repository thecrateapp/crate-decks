#pragma once

#include <QColor>
#include <QWidget>

#include "crate/ui/widgets/instrumentpainter.h"

namespace crate::widgets {

/// A 1 px lane with StackMap's grammar: a track in border and how far it is
/// in the deck's colour. Empty paints nothing and keeps its place.
class ProgressLane : public QWidget {
    Q_OBJECT
  public:
    ProgressLane(const QColor& colour,
            const InstrumentStyle& style = InstrumentStyle::installed(),
            QWidget* pParent = nullptr);

    /// How far, from 0 to 1; none empties it.
    void setFraction(std::optional<double> fraction);
    std::optional<double> fraction() const {
        return m_fraction;
    }

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

  protected:
    void paintEvent(QPaintEvent* pEvent) override;

  private:
    const QColor m_colour;
    const InstrumentStyle m_style;
    std::optional<double> m_fraction;
};

} // namespace crate::widgets
