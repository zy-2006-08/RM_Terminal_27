#include "report_panel.h"

#include "match_report.h"
#include "theme.h"

#include <QDesktopServices>
#include <QDir>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QShowEvent>
#include <QStringList>
#include <QUrl>
#include <QVBoxLayout>

namespace rm_terminal
{
    ReportPanel::ReportPanel(QWidget* parent) : QFrame(parent)
    {
        setObjectName(QStringLiteral("reportPanel"));
        // 底和边框由 paintEvent 画成切角玻璃,样式表只管里面的字和按钮。
        setStyleSheet(QStringLiteral("QFrame#reportPanel{background:transparent; border:none;}"
                                     "QFrame#reportPanel QLabel{background:transparent; border:none;}"
                                     "QFrame#reportPanel QPushButton{background:%1; color:%2;"
                                     " border:1px solid %3; padding:4px 14px; font-weight:bold;}"
                                     "QFrame#reportPanel QPushButton[reportRow=\"true\"]{text-align:left;"
                                     " padding:7px 12px; font-weight:normal;}"
                                     "QFrame#reportPanel QPushButton:disabled{color:%4;}"
                                     "QScrollArea{background:transparent; border:none;}"
                                     "QWidget#reportRows{background:transparent;}")
                          .arg(theme::css(theme::kSurfaceRaised), theme::css(theme::kTextPrimary), theme::css(theme::kBorder), theme::css(theme::kTextSecondary)));

        auto* column = new QVBoxLayout(this);
        column->setContentsMargins(18, 14, 18, 14);
        column->setSpacing(10);

        auto* header = new QHBoxLayout();
        auto* title = new QLabel(QStringLiteral("复盘报告"), this);
        title->setFont(theme::labelFont(15, true));
        title->setStyleSheet(QStringLiteral("color:%1;").arg(theme::css(theme::kTextPrimary)));
        hint_ = new QLabel(QStringLiteral("点一局打开网页"), this);
        hint_->setObjectName(QStringLiteral("reportHint"));
        hint_->setFont(theme::labelFont(12, false));
        hint_->setStyleSheet(QStringLiteral("color:%1;").arg(theme::css(theme::kTextSecondary)));
        compare_ = new QPushButton(QStringLiteral("多局对比"), this);
        compare_->setObjectName(QStringLiteral("reportCompare"));
        folder_ = new QPushButton(QStringLiteral("打开文件夹"), this);
        folder_->setObjectName(QStringLiteral("reportFolder"));
        auto* close = new QPushButton(QStringLiteral("收起"), this);
        close->setObjectName(QStringLiteral("reportClose"));
        header->addWidget(title);
        header->addSpacing(12);
        header->addWidget(hint_, 1);
        header->addWidget(compare_);
        header->addWidget(folder_);
        header->addWidget(close);
        column->addLayout(header);

        auto* scroll = new QScrollArea(this);
        scroll->setObjectName(QStringLiteral("reportScroll"));
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        scroll->setMinimumHeight(120);
        scroll->setMaximumHeight(420);
        auto* content = new QWidget(scroll);
        content->setObjectName(QStringLiteral("reportRows"));
        rows_ = new QVBoxLayout(content);
        rows_->setContentsMargins(0, 0, 0, 0);
        rows_->setSpacing(6);
        scroll->setWidget(content);
        column->addWidget(scroll);

        open_ = [](const QString& path) { QDesktopServices::openUrl(QUrl::fromLocalFile(path)); };
        connect(close, &QPushButton::clicked, this, &ReportPanel::closeRequested);
        connect(compare_, &QPushButton::clicked, this, [this] {
            if (directory_.isEmpty())
                return;
            QString error;
            const QString index = write_report_index(directory_, &error);
            if (index.isEmpty())
            {
                hint_->setText(QStringLiteral("对比页生成失败：%1").arg(error));
                return;
            }
            open_path(index);
        });
        connect(folder_, &QPushButton::clicked, this, [this] {
            if (directory_.isEmpty())
                return;
            QDir().mkpath(directory_);
            open_path(directory_);
        });
        refresh();
    }

    void ReportPanel::setDirectory(const QString& directory)
    {
        directory_ = directory;
        refresh();
    }

    void ReportPanel::setOpenHandler(std::function<void(const QString&)> open)
    {
        if (open)
            open_ = std::move(open);
    }

    void ReportPanel::open_path(const QString& path)
    {
        if (open_)
            open_(path);
    }

    void ReportPanel::refresh()
    {
        while (QLayoutItem* item = rows_->takeAt(0))
        {
            delete item->widget();
            delete item;
        }
        hint_->setText(QStringLiteral("点一局打开网页"));

        const std::vector<ReportEntry> entries = list_match_reports(directory_);
        compare_->setEnabled(!entries.empty());
        folder_->setEnabled(!directory_.isEmpty());

        if (entries.empty())
        {
            auto* empty = new QLabel(QStringLiteral("还没有复盘：每局进入结算后会自动生成。"), this);
            empty->setObjectName(QStringLiteral("reportEmpty"));
            empty->setStyleSheet(QStringLiteral("color:%1; padding:8px 2px;").arg(theme::css(theme::kTextSecondary)));
            rows_->addWidget(empty);
            rows_->addStretch(1);
            return;
        }

        for (std::size_t i = 0; i < entries.size(); ++i)
        {
            const ReportEntry& entry = entries[i];
            QStringList parts;
            parts << (entry.round > 0 ? QStringLiteral("第 %1 局").arg(entry.round) : QStringLiteral("未知局次"));
            if (!entry.finished.isEmpty())
                parts << entry.finished;
            if (!entry.seat.isEmpty())
                parts << entry.seat;
            parts << (entry.verdict.isEmpty() ? QStringLiteral("判断未知") : entry.verdict);

            auto* row_widget = new QWidget(this);
            auto* row = new QHBoxLayout(row_widget);
            row->setContentsMargins(0, 0, 0, 0);
            row->setSpacing(6);
            auto* main = new QPushButton(parts.join(QStringLiteral(" · ")), row_widget);
            main->setObjectName(QStringLiteral("reportRow%1").arg(i));
            main->setProperty("reportRow", true);
            main->setToolTip(entry.html);
            main->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
            const QString html = entry.html;
            connect(main, &QPushButton::clicked, this, [this, html] { open_path(html); });
            row->addWidget(main, 1);
            if (!entry.pdf.isEmpty())
            {
                auto* pdf = new QPushButton(QStringLiteral("PDF"), row_widget);
                pdf->setObjectName(QStringLiteral("reportPdf%1").arg(i));
                pdf->setToolTip(entry.pdf);
                const QString pdf_path = entry.pdf;
                connect(pdf, &QPushButton::clicked, this, [this, pdf_path] { open_path(pdf_path); });
                row->addWidget(pdf);
            }
            rows_->addWidget(row_widget);
        }
        rows_->addStretch(1);
        adjustSize();
    }

    QSize ReportPanel::sizeHint() const
    {
        return QSize(860, QFrame::sizeHint().height());
    }

    void ReportPanel::showEvent(QShowEvent* event)
    {
        QFrame::showEvent(event);
        refresh();
    }

    void ReportPanel::paintEvent(QPaintEvent* event)
    {
        QPainter painter(this);
        theme::paintGlass(painter, QRectF(rect()), 10, false, theme::kOverlay, theme::kBorderBright, true);
        QFrame::paintEvent(event);
    }

} // namespace rm_terminal
