#include "crate/ui/widgets/downloadedranges.h"

#include <QPainter>
#include <algorithm>
#include <cmath>

#include "crate/playback/progressiveguard.h"
#include "moc_downloadedranges.cpp"

namespace crate::widgets {

DownloadedRanges::DownloadedRanges(const InstrumentStyle& style, QWidget* pParent)
        : QWidget(pParent),
          m_style(style) {
    setObjectName(QStringLiteral("CrateDownloadedRanges"));
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setFixedHeight(sizeHint().height());
}

QSize DownloadedRanges::sizeHint() const {
    return QSize(0, std::max(1, static_cast<int>(std::lround(m_style.strokeHairline))));
}

QSize DownloadedRanges::minimumSizeHint() const {
    return sizeHint();
}

void DownloadedRanges::setGuard(playback::ProgressiveGuard* pGuard) {
    if (m_pGuard) {
        disconnect(m_pGuard, nullptr, this, nullptr);
    }
    m_pGuard = pGuard;
    if (m_pGuard) {
        connect(m_pGuard,
                &playback::ProgressiveGuard::rangesChanged,
                this,
                &DownloadedRanges::follow);
        connect(m_pGuard,
                &playback::ProgressiveGuard::attachedChanged,
                this,
                &DownloadedRanges::follow);
    }
    follow();
}

void DownloadedRanges::follow() {
    if (!m_pGuard) {
        setRanges({}, false);
        return;
    }
    setRanges(m_pGuard->downloadedFractions(), m_pGuard->isAttached());
}

void DownloadedRanges::setRanges(const QList<std::pair<double, double>>& ranges, bool active) {
    if (ranges == m_ranges && active == m_active) {
        return;
    }
    m_ranges = ranges;
    m_active = active;
    update();
}

void DownloadedRanges::paintEvent(QPaintEvent* pEvent) {
    Q_UNUSED(pEvent);
    if (!m_active) {
        return;
    }
    QPainter painter(this);
    const QRectF lane(0, 0, width(), height());
    painter.fillRect(lane, m_style.border);
    for (const auto& [start, end] : std::as_const(m_ranges)) {
        // Whole pixels: a part narrower than one still shows as one
        const double left = std::floor(std::clamp(start, 0.0, 1.0) * lane.width());
        const double right = std::max(
                left + 1, std::ceil(std::clamp(end, 0.0, 1.0) * lane.width()));
        painter.fillRect(QRectF(left, lane.top(), right - left, lane.height()), m_style.accentHi);
    }
}

} // namespace crate::widgets
