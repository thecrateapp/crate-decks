#include "crate/ui/widgets/phraseruler.h"

#include <QPainter>
#include <algorithm>
#include <cmath>

#include "moc_phraseruler.cpp"

namespace crate::widgets {

namespace {

constexpr int kBeatsPerBar = 4;
constexpr int kBeatsPerFourBars = 16;

} // namespace

PhraseRuler::PhraseRuler(const QColor& colour, const InstrumentStyle& style, QWidget* pParent)
        : QWidget(pParent),
          m_colour(colour),
          m_style(style) {
    setObjectName(QStringLiteral("CratePhraseRulerWidget"));
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
}

QSize PhraseRuler::sizeHint() const {
    return QSize(0, static_cast<int>(std::ceil(m_style.tickPhrase + 2 * m_style.plan.pulseRadius)));
}

QSize PhraseRuler::minimumSizeHint() const {
    return sizeHint();
}

void PhraseRuler::setBeat(std::optional<int> beat) {
    if (beat) {
        beat = std::clamp(*beat, 0, kBeats - 1);
    }
    if (beat == m_beat) {
        return;
    }
    m_beat = beat;
    update();
}

void PhraseRuler::paintEvent(QPaintEvent* pEvent) {
    Q_UNUSED(pEvent);
    if (!m_beat) {
        return;
    }
    QPainter painter(this);
    const double pad = std::max(m_style.strokeHairline, m_style.plan.pulseRadius);
    const double step = (width() - 2 * pad) / kBeats;
    const double baseline = std::floor(height() - m_style.plan.pulseRadius - 1) + 0.5;
    drawHairline(&painter,
            QLineF(pad, baseline, width() - pad, baseline),
            m_style.border,
            m_style);
    for (int beat = 0; beat <= kBeats; ++beat) {
        const double x = std::floor(pad + beat * step) + 0.5;
        const bool bar = beat % kBeatsPerBar == 0;
        const double length = beat % kBeatsPerFourBars == 0 ? m_style.tickPhrase
                : bar                                       ? m_style.tickLong
                                                            : m_style.tickShort;
        const QColor colour = beat <= *m_beat ? m_colour
                : bar                         ? m_style.textFaint
                                              : m_style.border;
        drawHairline(&painter, QLineF(x, baseline - length, x, baseline), colour, m_style);
    }
    const double at = pad + *m_beat * step;
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(m_colour, m_style.strokeActive, Qt::SolidLine, Qt::RoundCap));
    painter.drawLine(QPointF(pad, baseline), QPointF(at, baseline));
    painter.setPen(Qt::NoPen);
    painter.setBrush(m_colour);
    painter.drawEllipse(QPointF(at, baseline), m_style.plan.pulseRadius, m_style.plan.pulseRadius);
}

} // namespace crate::widgets
