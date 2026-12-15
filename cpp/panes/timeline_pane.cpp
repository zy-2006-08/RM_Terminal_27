#include "timeline_pane.h"

#include "theme.h"

#include <QFontMetricsF>
#include <QLinearGradient>
#include <QPainter>
#include <QPaintEvent>

#include <algorithm>
#include <cmath>

namespace rm_terminal
{
    namespace
    {

        QString clock(std::int32_t seconds)
        {
            seconds = std::max(0, seconds);
            return QStringLiteral("%1:%2").arg(seconds / 60).arg(seconds % 60, 2, 10, QLatin1Char('0'));
        }

        QString clean_mark_text(QString text)
        {
            text.remove(QStringLiteral("了"));
            return text;
        }

        QColor mark_colour(const TimelineMark& mark) { return mark.kind == AlertKind::Energy ? theme::kCyan : theme::kBlueText; }

        void paint_next(QPainter& painter, const QRectF& tile, const TimelineMark& mark, std::int32_t elapsed_sec)
        {
            const QColor accent = mark_colour(mark);
            theme::paintGlass(painter, tile, 6, false, theme::kTile, theme::kRowBorder);
            painter.save();
            painter.setClipPath(theme::chamferPath(tile.adjusted(0.5, 0.5, -0.5, -0.5), 6));
            QLinearGradient glow(tile.topLeft(), tile.topRight());
            glow.setColorAt(0, QColor(accent.red(), accent.green(), accent.blue(), 30));
            glow.setColorAt(0.85, QColor(accent.red(), accent.green(), accent.blue(), 4));
            painter.fillRect(tile, glow);
            painter.restore();

            painter.save();
            painter.setPen(Qt::NoPen);
            painter.setBrush(accent);
            painter.drawPath(theme::skewBar(QRectF(tile.left() + 9, tile.top() + 8, 3, std::max<qreal>(8, tile.height() - 16)), -14));
            painter.restore();

            const qreal k = std::clamp(tile.height() / 46.0, 0.86, 1.3);
            const qreal pad = std::max<qreal>(8, std::round(9 * k));
            const int wait = mark.at_sec - elapsed_sec;
            const int number_px = std::max(17, static_cast<int>(std::lround(20 * k)));
            const int unit_px = std::max(theme::kMinLabelPx, static_cast<int>(std::lround(11.5 * k)));
            const QFont number_font = wait == 0 ? theme::labelPx(number_px, QFont::Bold) : theme::numericPx(number_px, QFont::Bold);
            const QFont unit_font = theme::labelPx(unit_px, QFont::Medium);
            const QString number_text = wait == 0 ? QStringLiteral("现在") : QString::number(wait);
            const QString unit_text = wait == 0 ? QString() : QStringLiteral("秒后");
            const QFontMetricsF number_metrics(number_font);
            const QFontMetricsF unit_metrics(unit_font);

            const qreal left = tile.left() + pad + 6;
            const qreal ascent = std::max(number_metrics.ascent(), unit_metrics.ascent());
            const qreal descent = std::max(number_metrics.descent(), unit_metrics.descent());
            const qreal baseline = tile.center().y() + (ascent - descent) / 2.0;
            painter.setFont(number_font);
            painter.setPen(theme::kAccentText);
            painter.drawText(QPointF(left, baseline), number_text);
            qreal text_right = left + number_metrics.horizontalAdvance(number_text);
            if (!unit_text.isEmpty())
            {
                text_right += 4;
                painter.setFont(unit_font);
                painter.setPen(theme::kTextSecondary);
                painter.drawText(QPointF(text_right, baseline), unit_text);
                text_right += unit_metrics.horizontalAdvance(unit_text);
            }

            const qreal title_left = text_right + std::max<qreal>(8, std::round(10 * k));
            const qreal title_w = std::max<qreal>(1, tile.right() - pad - title_left);
            const QString title = clean_mark_text(mark.text);
            const int wanted_title = std::max(13, static_cast<int>(std::lround(14 * k)));
            const int title_px = theme::fitFontPx(title, wanted_title, theme::kMinLabelPx, title_w, [](int px) { return theme::labelPx(px, QFont::DemiBold);
            });
            const QFont title_font = theme::labelPx(title_px, QFont::DemiBold);
            painter.setFont(title_font);
            painter.setPen(theme::kTextPrimary);
            painter.drawText(QRectF(title_left, tile.top(), title_w, tile.height()),
                             Qt::AlignLeft | Qt::AlignVCenter,
                             QFontMetricsF(title_font).elidedText(title, Qt::ElideRight, title_w));
        }

        void paint_row(QPainter& painter, const QRectF& row, const TimelineMark& mark, std::int32_t elapsed_sec)
        {
            const int wait = mark.at_sec - elapsed_sec;
            const qreal k = std::clamp(row.height() / 26.0, 0.86, 1.25);
            const int wait_px = std::max(theme::kMinNumberPx, static_cast<int>(std::lround(13 * k)));
            const int unit_px = std::max(theme::kMinLabelPx, static_cast<int>(std::lround(11 * k)));
            const QFont wait_font = wait == 0 ? theme::labelPx(wait_px, QFont::DemiBold) : theme::numericPx(wait_px, QFont::DemiBold);
            const QFont unit_font = theme::labelPx(unit_px, QFont::Medium);
            const QString wait_text = wait == 0 ? QStringLiteral("现在") : clock(wait);
            const QString left_text = wait == 0 ? wait_text : wait_text + QStringLiteral(" 后");
            const qreal left_w = std::max<qreal>(46, theme::mixedTextWidth(left_text, unit_font, wait_font));
            painter.setFont(wait_font);
            theme::paintMixedText(painter, QRectF(row.left(), row.top(), left_w, row.height()), Qt::AlignLeft | Qt::AlignVCenter,
                                  left_text, unit_font, wait_font, theme::kTextSecondary);

            const qreal bar_x = row.left() + left_w + 4;
            painter.save();
            painter.setPen(Qt::NoPen);
            painter.setBrush(mark_colour(mark));
            painter.drawPath(theme::skewBar(QRectF(bar_x, row.center().y() - 5.5 * k, 2.5, 11 * k), -14));
            painter.restore();

            const qreal title_left = bar_x + 10;
            const qreal title_w = std::max<qreal>(1, row.right() - title_left);
            const int wanted_px = std::max(theme::kMinLabelPx, static_cast<int>(std::lround(13 * k)));
            const QString title = clean_mark_text(mark.text);
            const int px = theme::fitFontPx(title, wanted_px, theme::kMinLabelPx, title_w, [](int size) { return theme::labelPx(size, QFont::Medium);
            });
            const QFont title_font = theme::labelPx(px, QFont::Medium);
            painter.setFont(title_font);
            painter.setPen(theme::kTextPrimary);
            painter.drawText(QRectF(title_left, row.top(), title_w, row.height()),
                             Qt::AlignLeft | Qt::AlignVCenter,
                             QFontMetricsF(title_font).elidedText(title, Qt::ElideRight, title_w));
        }

    } // namespace

    TimelinePane::TimelinePane(QWidget* parent) : QWidget(parent), marks_(match_timeline()) {}

    void TimelinePane::setClock(std::optional<std::int32_t> elapsed_sec, std::optional<std::int32_t> remaining_sec)
    {
        if (elapsed_ == elapsed_sec && remaining_ == remaining_sec)
            return;
        elapsed_ = elapsed_sec;
        remaining_ = remaining_sec;
        update();
    }

    QSize TimelinePane::sizeHint() const { return QSize(320, 120); }

    QSize TimelinePane::minimumSizeHint() const { return QSize(160, 60); }

    void TimelinePane::paintEvent(QPaintEvent*)
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        const QRectF area = QRectF(rect());
        if (!elapsed_)
        {
            painter.setFont(theme::labelPx(13));
            painter.setPen(theme::kTextMuted);
            painter.drawText(QRectF(area.left(), area.top(), area.width(), 30), Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("开赛后显示接下来的时间点"));
            return;
        }

        std::vector<const TimelineMark*> upcoming;
        for (const TimelineMark& mark : marks_)
            if (mark.at_sec >= *elapsed_)
                upcoming.push_back(&mark);
        if (upcoming.empty())
        {
            painter.setFont(theme::labelPx(13));
            painter.setPen(theme::kTextMuted);
            painter.drawText(QRectF(area.left(), area.top(), area.width(), 30), Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("这局后面没有固定的时间点了"));
            return;
        }

        const qreal gap = std::clamp<qreal>(area.height() * 0.02, 3.0, 5.0);
        const qreal next_h = std::min<qreal>(area.height(), std::clamp<qreal>(area.height() * 0.28, 40.0, 56.0));
        const QRectF next_tile(area.left(), area.top(), area.width(), next_h);
        paint_next(painter, next_tile, *upcoming.front(), *elapsed_);

        const qreal list_top = next_tile.bottom() + gap;
        const qreal list_h = area.bottom() - list_top;
        const std::size_t remaining_count = upcoming.size() - 1;
        if (remaining_count == 0 || list_h < 16)
            return;

        const qreal row_gap = std::clamp<qreal>(area.height() * 0.012, 2.0, 4.0);
        const qreal min_row = 19;
        const int fit = std::max(1, static_cast<int>(std::floor((list_h + row_gap) / (min_row + row_gap))));
        const std::size_t show = std::min<std::size_t>(remaining_count, static_cast<std::size_t>(fit));
        const qreal row_h = std::clamp<qreal>((list_h - row_gap * static_cast<qreal>(show - 1)) / static_cast<qreal>(show), min_row, 30.0);
        for (std::size_t i = 0; i < show; ++i)
        {
            const QRectF row(area.left(), list_top + static_cast<qreal>(i) * (row_h + row_gap), area.width(), row_h);
            paint_row(painter, row, *upcoming[i + 1], *elapsed_);
        }
    }

} // namespace rm_terminal
