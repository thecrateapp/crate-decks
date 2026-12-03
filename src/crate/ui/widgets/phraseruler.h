#pragma once

#include <QColor>
#include <QWidget>
#include <optional>

#include "crate/ui/widgets/instrumentpainter.h"

namespace crate::widgets {

/// The phrase rule under a deck's overview (GU1): 64 beats with beat, bar
/// and four-bar ticks, and where the deck is in its block of 16 bars in the
/// deck's colour. Paints nothing without a position, and keeps its place.
class PhraseRuler : public QWidget {
    Q_OBJECT
  public:
    static constexpr int kBeats = 64;

    PhraseRuler(const QColor& colour,
            const InstrumentStyle& style = InstrumentStyle::installed(),
            QWidget* pParent = nullptr);

    /// The beat within the block, from 0; none empties the rule.
    void setBeat(std::optional<int> beat);
    std::optional<int> beat() const {
        return m_beat;
    }

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

  protected:
    void paintEvent(QPaintEvent* pEvent) override;

  private:
    const QColor m_colour;
    const InstrumentStyle m_style;
    std::optional<int> m_beat;
};

} // namespace crate::widgets
