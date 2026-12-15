#include "overview_pane.h"

#include "theme.h"

#include <QFontMetricsF>
#include <QPainter>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <vector>

namespace rm_terminal
{
    namespace
    {

        QString status_word(Leader leader)
        {
            switch (leader)
            {
            case Leader::Ours: return QStringLiteral("会赢");
            case Leader::Theirs: return QStringLiteral("会输");
            case Leader::Even: return QStringLiteral("会打平");
            case Leader::Unknown: break;
            }
            return QStringLiteral("等数据");
        }

        QString control_pair_text(const std::optional<std::pair<std::uint32_t, std::uint32_t>>& control)
        {
            if (!control)
                return QStringLiteral("--:--");
            return QStringLiteral("%1:%2").arg(control->first).arg(control->second);
        }

        QString control_diff_text(const std::optional<std::pair<std::uint32_t, std::uint32_t>>& control)
        {
            if (!control)
                return QStringLiteral("等待数据");
            const std::int64_t diff = static_cast<std::int64_t>(control->first) - static_cast<std::int64_t>(control->second);
            if (diff > 0)
                return QStringLiteral("领先 %1").arg(diff);
            if (diff < 0)
                return QStringLiteral("落后 %1").arg(-diff);
            return QStringLiteral("持平");
        }

        // 规则 5.8 里不是按控制度分的胜负(基地被打掉、总伤害、剩余血量……)单独提示。
        QString outcome_note(const Overview& o)
        {
            const QString separator = QStringLiteral(" · ");
            const int split = o.at_end.text.indexOf(separator);
            if (split < 0)
                return {};
            const QString tail = o.at_end.text.mid(split + separator.size());
            return tail.startsWith(QStringLiteral("控制度")) ? QString() : tail;
        }

        struct Piece
        {
            QString text;
            QFont label;
            QFont number;
            QColor colour;
        };

        qreal pieces_width(const std::vector<Piece>& pieces)
        {
            qreal width = 0;
            for (const Piece& piece : pieces)
                width += theme::mixedTextWidth(piece.text, piece.label, piece.number);
            return width;
        }

        void paint_pieces(QPainter& painter, const QRectF& box, const std::vector<Piece>& pieces)
        {
            qreal x = box.left();
            for (const Piece& piece : pieces)
            {
                const qreal width = theme::mixedTextWidth(piece.text, piece.label, piece.number);
                theme::paintMixedText(painter, QRectF(x, box.top(), width + 1, box.height()), Qt::AlignLeft | Qt::AlignVCenter,
                                      piece.text, piece.label, piece.number, piece.colour);
                x += width;
            }
        }

        void paint_action(QPainter& painter, const QRectF& box, const FlipAction& action)
        {
            theme::paintGlass(painter, box, 6, false, theme::kTile, theme::kRowBorder);
            painter.save();
            painter.setPen(Qt::NoPen);
            painter.setBrush(theme::kCyan);
            painter.drawPath(theme::skewBar(QRectF(box.left() + 10, box.top() + 8, 3, std::max<qreal>(8, box.height() - 16)), -14));
            painter.restore();

            const qreal k = std::clamp(box.height() / 48.0, 0.86, 1.35);
            const qreal pad = std::max<qreal>(8, std::round(9 * k));
            const qreal left = box.left() + 20;
            const qreal right = box.right() - pad;

            const int time_px = std::max(15, static_cast<int>(std::lround(19 * k)));
            const int unit_px = std::max(11, time_px - 3);
            const QFont time_font = theme::numericPx(time_px, QFont::Bold);
            const QFont unit_font = theme::labelPx(unit_px, QFont::DemiBold);
            const QString deadline_text = action.deadline.isEmpty() ? action.tag : action.deadline + QStringLiteral(" 前");
            const QFont deadline_label = action.deadline.isEmpty() ? theme::labelPx(time_px - 2, QFont::Bold) : unit_font;
            const qreal deadline_w = theme::mixedTextWidth(deadline_text, deadline_label, time_font);
            theme::paintMixedText(painter, QRectF(left, box.top(), deadline_w, box.height()), Qt::AlignLeft | Qt::AlignVCenter,
                                  deadline_text, deadline_label, time_font, theme::kAccentText);

            const int right_px = std::max(theme::kMinLabelPx, static_cast<int>(std::lround(11.5 * k)));
            const QFont right_font = theme::labelPx(right_px, QFont::Medium);
            const QFont right_number = theme::numericPx(right_px + 1, QFont::DemiBold);
            QString right_text;
            qreal right_w = 0;
            if (!action.deadline.isEmpty())
            {
                right_text = QStringLiteral("还有 %1 秒").arg(action.wait_sec);
                right_w = theme::mixedTextWidth(right_text, right_font, right_number);
            }
            const qreal right_left = right - right_w;
            if (!right_text.isEmpty() && right_left > left + deadline_w + 8)
                theme::paintMixedText(painter, QRectF(right_left, box.top(), right_w, box.height()), Qt::AlignRight | Qt::AlignVCenter,
                                      right_text, right_font, right_number, theme::kTextSecondary);

            const qreal title_left = left + deadline_w + std::max<qreal>(8, std::round(10 * k));
            const qreal title_right = right_text.isEmpty() ? right : right_left - 8;
            const qreal title_w = std::max<qreal>(1, title_right - title_left);
            const int wanted_title = std::max(13, static_cast<int>(std::lround(15.5 * k)));
            const int title_px = theme::fitFontPx(action.action, wanted_title, theme::kMinLabelPx, title_w, [](int px) { return theme::labelPx(px, QFont::DemiBold);
            });
            const QFont title_font = theme::labelPx(title_px, QFont::DemiBold);
            painter.setFont(title_font);
            painter.setPen(theme::kTextPrimary);
            painter.drawText(QRectF(title_left, box.top(), title_w, box.height()),
                             Qt::AlignLeft | Qt::AlignVCenter,
                             QFontMetricsF(title_font).elidedText(action.action, Qt::ElideRight, title_w));
        }

        // 没有结构化行动建议的翻盘句子(守基地、换阵地也追不上……)按原来的句子画进一条玻璃条。
        void paint_flip_fallback(QPainter& painter, const QRectF& box, const QString& flip, qreal k)
        {
            theme::paintGlass(painter, box, 6, false, theme::kTile, theme::kRowBorder);
            painter.save();
            painter.setPen(Qt::NoPen);
            painter.setBrush(theme::kCyan);
            painter.drawPath(theme::skewBar(QRectF(box.left() + 10, box.top() + 8, 3, std::max<qreal>(8, box.height() - 16)), -14));
            painter.restore();

            QString tag = QStringLiteral("翻盘");
            QString body = flip;
            const int colon = flip.indexOf(QStringLiteral("："));
            if (colon > 0)
            {
                tag = flip.left(colon);
                body = flip.mid(colon + 1);
            }
            const qreal pad = std::max<qreal>(8, std::round(9 * k));
            const int tag_px = std::max(theme::kMinLabelPx, static_cast<int>(std::lround(12 * k)));
            const QFont tag_font = theme::labelPx(tag_px, QFont::Bold);
            const qreal tag_w = QFontMetricsF(tag_font).horizontalAdvance(tag) + 2;
            const qreal left = box.left() + 20;
            painter.setFont(tag_font);
            painter.setPen(theme::kAccentText);
            painter.drawText(QRectF(left, box.top(), tag_w, box.height()), Qt::AlignLeft | Qt::AlignVCenter, tag);

            const qreal body_left = left + tag_w + 10;
            const qreal body_w = std::max<qreal>(20, box.right() - pad - body_left);
            const int wanted = std::max(theme::kMinLabelPx, static_cast<int>(std::lround(13 * k)));
            const int body_px = theme::fitFontPx(body, wanted, theme::kMinLabelPx, body_w, [](int px) { return theme::labelPx(px, QFont::Medium);
            });
            const QFont body_font = theme::labelPx(body_px, QFont::Medium);
            const QRectF body_box(body_left, box.top() + 4, body_w, std::max<qreal>(1, box.height() - 8));
            painter.setFont(body_font);
            painter.setPen(theme::kTextPrimary);
            const QFontMetricsF metrics(body_font);
            const bool fits_single = metrics.horizontalAdvance(body) <= body_w;
            if (!fits_single && box.height() >= metrics.height() * 1.7)
                painter.drawText(body_box, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextWordWrap, body);
            else
                painter.drawText(body_box, Qt::AlignLeft | Qt::AlignVCenter, metrics.elidedText(body, Qt::ElideRight, body_w));
        }

    } // namespace

    OverviewPane::OverviewPane(QWidget* parent) : QWidget(parent) { setAttribute(Qt::WA_TranslucentBackground); }

    void OverviewPane::setOverview(Overview overview)
    {
        overview_ = std::move(overview);
        update();
    }

    void OverviewPane::setOwnFaction(std::uint32_t faction)
    {
        own_faction_ = faction;
        update();
    }

    QSize OverviewPane::sizeHint() const { return {340, 180}; }

    QSize OverviewPane::minimumSizeHint() const { return {220, 90}; }

    void OverviewPane::paintEvent(QPaintEvent*)
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const QRectF area = QRectF(rect()).adjusted(6, 4, -6, -4);
        const Overview& o = overview_;

        if (!o.in_match)
        {
            painter.setFont(theme::labelPx(14));
            painter.setPen(theme::kTextSecondary);
            painter.drawText(area, Qt::AlignLeft | Qt::AlignVCenter, o.now.text);
            return;
        }

        const qreal k = std::clamp(area.height() / 160.0, 0.86, 1.35);
        const qreal gap1 = std::max<qreal>(3, std::round(4 * k));
        const qreal gap2 = std::max<qreal>(4, std::round(6 * k));
        const qreal gap3 = std::max<qreal>(4, std::round(5 * k));

        // 现在控制度:小字一行,写在最上面,免得和下面「照这样到终场」的数字混在一起。
        const int small_px = std::max(theme::kMinLabelPx, static_cast<int>(std::lround(11.5 * k)));
        const QFont small_font = theme::labelPx(small_px, QFont::Medium);
        const QFont small_number = theme::numericPx(small_px + 1, QFont::DemiBold);
        const qreal top_h = std::max<qreal>(15, QFontMetricsF(small_font).height());
        {
            const QFont label = theme::labelPx(small_px, QFont::Medium);
            const QFont number = theme::numericPx(small_px + 1, QFont::DemiBold);
            std::vector<Piece> pieces{
                {QStringLiteral("现在控制度 "), label, label, theme::kTextSecondary},
                {control_pair_text(o.now_control), label, number, theme::kTextPrimary},
                {QStringLiteral("  "), label, label, theme::kTextSecondary},
                {control_diff_text(o.now_control), label, number, theme::kTextSecondary},
            };
            paint_pieces(painter, QRectF(area.left(), area.top(), area.width(), top_h), pieces);
        }

        // 照这样到终场:会赢/会输只是正常一句话,不再用大字和粉红色抢戏。
        const int status_px = std::max(theme::kMinLabelPx, static_cast<int>(std::lround(12.5 * k)));
        const QFont status_font = theme::labelPx(status_px, QFont::Medium);
        const QFont status_bold = theme::labelPx(status_px, QFont::Bold);
        const QFont status_number = theme::numericPx(status_px + 1, QFont::Medium);
        const qreal status_h = std::max<qreal>(16, QFontMetricsF(status_font).height());
        const qreal status_top = area.top() + top_h + gap1;
        {
            const QString note = outcome_note(o);
            std::vector<Piece> pieces{
                {QStringLiteral("照这样到终场 · "), status_font, status_number, theme::kTextSecondary},
                {status_word(o.at_end.leader), status_bold, status_number, theme::kTextBright},
            };
            if (!note.isEmpty())
                pieces.push_back({QStringLiteral(" · ") + note, status_font, status_number, theme::kTextMuted});
            const qreal width = pieces_width(pieces);
            if (width > area.width())
            {
                // 放不下先丢后面的原因说明,保留会赢/会输。
                if (!note.isEmpty())
                {
                    pieces.pop_back();
                    const int fitted = theme::fitFontPx(status_word(o.at_end.leader), status_px, theme::kMinLabelPx,
                                                        std::max<qreal>(20, area.width() - pieces_width({pieces.front()})), [](int px) { return theme::labelPx(px, QFont::Bold);
                    });
                    pieces[1].label = theme::labelPx(fitted, QFont::Bold);
                    pieces[1].number = theme::numericPx(fitted + 1, QFont::Medium);
                }
            }
            paint_pieces(painter, QRectF(area.left(), status_top, area.width(), status_h), pieces);
        }

        // 底部行动建议和增益先把高度定下来,剩下的都给中间的大号控制度。
        const int buffs_px = std::max(theme::kMinLabelPx, static_cast<int>(std::lround(11.5 * k)));
        const QFont buffs_font = theme::labelPx(buffs_px, QFont::Medium);
        const qreal buffs_h = o.buffs.isEmpty() ? 0 : QFontMetricsF(buffs_font).height();
        bool show_buffs = !o.buffs.isEmpty();
        const qreal action_h = std::clamp<qreal>(area.height() * 0.28, 38.0, 58.0);
        const auto big_height = [&]() {
            return area.height() - top_h - gap1 - status_h - gap2 - action_h - (show_buffs ? gap3 + buffs_h : 0) - gap2;
        };
        qreal big_h = big_height();
        if (big_h < 26 && show_buffs)
        {
            show_buffs = false;
            big_h = big_height();
        }
        big_h = std::max<qreal>(24, big_h);
        const qreal big_top = status_top + status_h + gap2;
        const qreal action_top = big_top + big_h + gap2;

        // 突出控制度:终场控制度 41:187 + 落后 146,数字用大号,配色沿用主题的青白。
        const int label_px = std::max(theme::kMinLabelPx, static_cast<int>(std::lround(12.5 * k)));
        const QFont control_label = theme::labelPx(label_px, QFont::Medium);
        const int diff_px = std::clamp(static_cast<int>(std::lround(big_h * 0.34)), 14, 20);
        const QFont diff_label = theme::labelPx(diff_px, QFont::Bold);
        const QFont diff_number = theme::numericPx(diff_px + 2, QFont::Bold);
        const QString scores = control_pair_text(o.end_control);
        const QString diff = control_diff_text(o.end_control);
        const int wanted_score_px = std::clamp(static_cast<int>(std::lround(big_h * 0.72)), 24, 42);
        int score_px = wanted_score_px;
        const auto big_pieces = [&](int px) {
            const QFont score = theme::numericPx(px, QFont::Bold);
            const QFont score_label = theme::numericPx(px, QFont::Bold);
            return std::vector<Piece>{
                {QStringLiteral("终场控制度 "), control_label, control_label, theme::kTextSecondary},
                {scores, score_label, score, theme::kTextPrimary},
                {QStringLiteral("  "), diff_label, diff_number, theme::kAccentText},
                {diff, diff_label, diff_number, theme::kAccentText},
            };
        };
        while (score_px > 18 && pieces_width(big_pieces(score_px)) > area.width())
            --score_px;
        paint_pieces(painter, QRectF(area.left(), big_top, area.width(), big_h), big_pieces(score_px));

        const QRectF action_box(area.left(), action_top, area.width(), action_h);
        if (o.flip_action)
            paint_action(painter, action_box, *o.flip_action);
        else if (!o.flip.isEmpty())
            paint_flip_fallback(painter, action_box, o.flip, k);

        if (show_buffs)
        {
            const bool quiet = o.buffs.startsWith(QStringLiteral("双方都没有"));
            const int px = theme::fitFontPx(o.buffs, buffs_px, theme::kMinLabelPx, area.width(), [](int size) { return theme::labelPx(size, QFont::Medium);
            });
            const QFont font = theme::labelPx(px, QFont::Medium);
            painter.setFont(font);
            painter.setPen(quiet ? theme::kTextSecondary : theme::kTextBright);
            const QRectF box(area.left(), area.bottom() - buffs_h, area.width(), buffs_h);
            painter.drawText(box, Qt::AlignLeft | Qt::AlignVCenter,
                             QFontMetricsF(font).elidedText(o.buffs, Qt::ElideRight, box.width()));
        }
    }

} // namespace rm_terminal
