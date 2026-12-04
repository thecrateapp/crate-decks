#include "crate/ui/widgets/mixspanlane.h"

#include <QPainter>
#include <algorithm>
#include <cmath>

#include "moc_mixspanlane.cpp"

namespace crate {

std::optional<std::pair<double, double>> mixSpanOf(const QString& group,
        const std::optional<LiveMix::Snapshot>& snapshot,
        double trackDurationMs) {
    if (!snapshot || trackDurationMs <= 0.0) {
        return std::nullopt;
    }
    double startMs = 0.0;
    double endMs = 0.0;
    if (group == snapshot->outgoingGroup) {
        startMs = snapshot->startMs;
        endMs = snapshot->exitMs;
    } else if (group == snapshot->incomingGroup) {
        startMs = snapshot->entryMs;
        endMs = snapshot->incomingExitMs;
    } else {
        return std::nullopt;
    }
    const double start = std::clamp(startMs / trackDurationMs, 0.0, 1.0);
    const double end = std::clamp(endMs / trackDurationMs, 0.0, 1.0);
    if (end <= start) {
        return std::nullopt;
    }
    return std::make_pair(start, end);
}

namespace widgets {

MixSpanLane::MixSpanLane(const QColor& colour, const InstrumentStyle& style, QWidget* pParent)
        : QWidget(pParent),
          m_colour(colour),
          m_style(style) {
    setObjectName(QStringLiteral("CrateMixSpanLane"));
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setFixedHeight(sizeHint().height());
}

QSize MixSpanLane::sizeHint() const {
    return QSize(0, std::max(1, static_cast<int>(std::lround(m_style.strokeHairline))));
}

QSize MixSpanLane::minimumSizeHint() const {
    return sizeHint();
}

void MixSpanLane::setSpan(const std::optional<std::pair<double, double>>& span) {
    if (span == m_span) {
        return;
    }
    m_span = span;
    update();
}

void MixSpanLane::paintEvent(QPaintEvent* pEvent) {
    Q_UNUSED(pEvent);
    if (!m_span) {
        return;
    }
    QPainter painter(this);
    painter.setPen(patternPen(
            StrokePattern::Telemetry, m_colour, m_style.strokeHairline, m_style));
    const double y = height() / 2.0;
    painter.drawLine(QPointF(m_span->first * width(), y), QPointF(m_span->second * width(), y));
}

} // namespace widgets
} // namespace crate
