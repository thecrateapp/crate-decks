#include "crate/ui/widgets/progresslane.h"

#include <QPainter>
#include <algorithm>
#include <cmath>

#include "moc_progresslane.cpp"

namespace crate::widgets {

ProgressLane::ProgressLane(const QColor& colour, const InstrumentStyle& style, QWidget* pParent)
        : QWidget(pParent),
          m_colour(colour),
          m_style(style) {
    setObjectName(QStringLiteral("CrateProgressLane"));
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setFixedHeight(sizeHint().height());
}

QSize ProgressLane::sizeHint() const {
    return QSize(0, std::max(1, static_cast<int>(std::lround(m_style.strokeHairline))));
}

QSize ProgressLane::minimumSizeHint() const {
    return sizeHint();
}

void ProgressLane::setFraction(std::optional<double> fraction) {
    if (fraction) {
        fraction = std::clamp(*fraction, 0.0, 1.0);
    }
    // Repaint only when a pixel changes
    const auto pixels = [this](const std::optional<double>& value) {
        return value ? static_cast<int>(std::lround(*value * width())) : -1;
    };
    const bool moved = pixels(fraction) != pixels(m_fraction);
    m_fraction = fraction;
    if (moved) {
        update();
    }
}

void ProgressLane::paintEvent(QPaintEvent* pEvent) {
    Q_UNUSED(pEvent);
    if (!m_fraction) {
        return;
    }
    QPainter painter(this);
    painter.fillRect(rect(), m_style.border);
    painter.fillRect(QRectF(0, 0, std::lround(*m_fraction * width()), height()), m_colour);
}

} // namespace crate::widgets
