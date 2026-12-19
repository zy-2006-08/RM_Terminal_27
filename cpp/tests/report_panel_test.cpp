#include "config.h"
#include "dashboard.h"
#include "match_report.h"
#include "report_panel.h"

#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPushButton>
#include <QStringList>
#include <QTemporaryDir>

#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace rm_terminal;

namespace
{

    void check(bool condition, const char* name)
    {
        if (!condition)
            throw std::runtime_error(name);
        std::cout << "PASS " << name << '\n';
    }

    void write_report(const QString& dir, const QString& stem, const QJsonObject& fields, bool write_html = true)
    {
        QFile file(QDir(dir).filePath(stem + QStringLiteral(".json")));
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
            throw std::runtime_error("cannot write report json");
        file.write(QJsonDocument(fields).toJson());
        if (write_html && fields.contains(QStringLiteral("report")))
        {
            QFile html(QDir(dir).filePath(fields.value(QStringLiteral("report")).toString()));
            if (!html.open(QIODevice::WriteOnly | QIODevice::Truncate) || html.write("<html></html>") <= 0)
                throw std::runtime_error("cannot write report html");
        }
    }

    QJsonObject fields(const QString& html, int round, const QString& finished, const QString& seat, const QString& verdict)
    {
        QJsonObject object;
        object.insert(QStringLiteral("report"), html);
        object.insert(QStringLiteral("round"), round);
        object.insert(QStringLiteral("finished"), finished);
        object.insert(QStringLiteral("seat"), seat);
        object.insert(QStringLiteral("verdict"), verdict);
        return object;
    }

    QPushButton* button(QWidget& parent, const char* name)
    {
        auto* found = parent.findChild<QPushButton*>(QString::fromLatin1(name));
        if (!found)
            throw std::runtime_error(std::string("missing button ") + name);
        return found;
    }

    void lists_reports_newest_first()
    {
        QTemporaryDir dir;
        const QString older = QStringLiteral("2026-12-19_20-00-00_第1局");
        const QString newer = QStringLiteral("2026-12-19_21-00-00_第2局");
        write_report(dir.path(), older, fields(older + QStringLiteral(".html"), 1, QStringLiteral("2026-12-19 20:00"), QStringLiteral("蓝方 5 号 步兵"), QStringLiteral("敌方赢 · 控制度 80:120")));
        write_report(dir.path(), newer, fields(newer + QStringLiteral(".html"), 2, QStringLiteral("2026-12-19 21:00"), QStringLiteral("红方 3 号 步兵"), QStringLiteral("我方赢 · 控制度 120:80")));
        write_report(dir.path(), QStringLiteral("2026-12-19_22-00-00_无网页"), fields(QStringLiteral("missing.html"), 3, QString(), QString(), QString()), false);
        {
            QFile stray(QDir(dir.path()).filePath(QStringLiteral("not_a_report.json")));
            check(stray.open(QIODevice::WriteOnly) && stray.write("{\"hello\":1}") > 0, "stray json written");
        }
        {
            QFile pdf(QDir(dir.path()).filePath(newer + QStringLiteral(".pdf")));
            check(pdf.open(QIODevice::WriteOnly) && pdf.write("%PDF") > 0, "pdf written");
        }

        const std::vector<ReportEntry> entries = list_match_reports(dir.path());
        check(entries.size() == 2, "only json with an existing report html is listed");
        check(entries[0].stem == newer && entries[1].stem == older, "reports come newest first");
        check(entries[0].round == 2 && entries[0].finished == QStringLiteral("2026-12-19 21:00"), "newest report keeps its fields");
        check(entries[0].seat == QStringLiteral("红方 3 号 步兵") && entries[0].verdict == QStringLiteral("我方赢 · 控制度 120:80"), "seat and verdict are listed");
        check(QFileInfo(entries[0].html).isAbsolute() && QFileInfo::exists(entries[0].html), "html path is absolute and exists");
        check(!entries[0].pdf.isEmpty() && QFileInfo::exists(entries[0].pdf), "pdf is listed when present");
        check(entries[1].pdf.isEmpty(), "missing pdf stays empty");
        check(list_match_reports(QDir(dir.path()).filePath(QStringLiteral("nope"))).empty(), "missing directory lists nothing");
    }

    void panel_opens_reports_through_handler()
    {
        QTemporaryDir dir;
        const QString older = QStringLiteral("2026-12-19_20-00-00_第1局");
        const QString newer = QStringLiteral("2026-12-19_21-00-00_第2局");
        write_report(dir.path(), older, fields(older + QStringLiteral(".html"), 1, QStringLiteral("2026-12-19 20:00"), QStringLiteral("蓝方 5 号 步兵"), QStringLiteral("敌方赢 · 控制度 80:120")));
        write_report(dir.path(), newer, fields(newer + QStringLiteral(".html"), 2, QStringLiteral("2026-12-19 21:00"), QStringLiteral("红方 3 号 步兵"), QStringLiteral("我方赢 · 控制度 120:80")));
        {
            QFile pdf(QDir(dir.path()).filePath(newer + QStringLiteral(".pdf")));
            check(pdf.open(QIODevice::WriteOnly) && pdf.write("%PDF") > 0, "pdf written");
        }

        ReportPanel panel;
        QStringList opened;
        panel.setOpenHandler([&opened](const QString& path) { opened << path;
        });
        panel.setDirectory(dir.path());
        panel.resize(860, 420);
        panel.show();
        QCoreApplication::processEvents();

        auto* newest = button(panel, "reportRow0");
        check(newest->text().contains(QStringLiteral("第 2 局")) && newest->text().contains(QStringLiteral("红方 3 号 步兵")), "newest row shows round and seat");
        check(panel.findChild<QPushButton*>(QStringLiteral("reportRow1")) != nullptr, "older row is listed too");
        check(panel.findChild<QPushButton*>(QStringLiteral("reportPdf0")) != nullptr, "pdf button appears when pdf exists");
        check(panel.findChild<QPushButton*>(QStringLiteral("reportPdf1")) == nullptr, "no pdf button without pdf");

        newest->click();
        check(opened.size() == 1 && opened[0] == QFileInfo(QDir(dir.path()).filePath(newer + QStringLiteral(".html"))).absoluteFilePath(), "clicking a row opens its html");

        button(panel, "reportCompare")->click();
        check(opened.size() == 2 && opened[1] == QFileInfo(QDir(dir.path()).filePath(QStringLiteral("index.html"))).absoluteFilePath(), "compare opens index.html");
        check(QFileInfo::exists(QDir(dir.path()).filePath(QStringLiteral("index.html"))), "compare writes index.html");

        button(panel, "reportFolder")->click();
        check(opened.size() == 3 && opened[2] == dir.path(), "folder button opens the reports directory");

        QTemporaryDir empty;
        panel.setDirectory(empty.path());
        QCoreApplication::processEvents();
        check(panel.findChild<QPushButton*>(QStringLiteral("reportRow0")) == nullptr, "switching to an empty directory clears old rows");
        check(panel.findChild<QLabel*>(QStringLiteral("reportEmpty")) != nullptr, "empty directory shows the empty hint");
        check(!button(panel, "reportCompare")->isEnabled(), "compare is disabled without reports");
    }

    void dashboard_entry_toggles_panel()
    {
        QTemporaryDir dir;
        const QString stem = QStringLiteral("2026-12-19_21-00-00_第2局");
        write_report(dir.path(), stem, fields(stem + QStringLiteral(".html"), 2, QStringLiteral("2026-12-19 21:00"), QStringLiteral("红方 3 号 步兵"), QStringLiteral("我方赢 · 控制度 120:80")));

        Config config;
        Dashboard dashboard(config);
        dashboard.resize(1440, 900);
        dashboard.setReportsDirectory(dir.path());
        dashboard.show();
        QCoreApplication::processEvents();

        auto* entry = button(dashboard, "reportEntry");
        check(entry->isVisible(), "report button is visible in the banner row");
        auto* panel = dashboard.findChild<ReportPanel*>();
        check(panel != nullptr, "dashboard owns a report panel");
        check(!dashboard.reportPanelVisible() && !panel->isVisible(), "report panel starts hidden");

        entry->click();
        QCoreApplication::processEvents();
        check(dashboard.reportPanelVisible() && panel->isVisible(), "clicking report opens the panel");
        check(panel->geometry().left() >= 0 && panel->geometry().right() <= dashboard.width() && panel->geometry().top() >= 0, "report panel stays inside the window");
        auto* row = panel->findChild<QPushButton*>(QStringLiteral("reportRow0"));
        check(row != nullptr, "panel refreshes reports when opened");
        QStringList opened;
        panel->setOpenHandler([&opened](const QString& path) { opened << path;
        });
        row->click();
        check(opened.size() == 1 && opened[0] == QFileInfo(QDir(dir.path()).filePath(stem + QStringLiteral(".html"))).absoluteFilePath(), "row opens the round report");

        dashboard.setSelfCheckVisible(true);
        QCoreApplication::processEvents();
        check(!dashboard.reportPanelVisible(), "opening self-check closes the report panel");
        check(dashboard.selfCheckVisible(), "self-check is visible");

        entry->click();
        QCoreApplication::processEvents();
        check(dashboard.reportPanelVisible(), "report can be opened again");
        check(!dashboard.selfCheckVisible(), "opening report closes self-check");

        entry->click();
        QCoreApplication::processEvents();
        check(!dashboard.reportPanelVisible() && !panel->isVisible(), "clicking report again closes the panel");
    }

} // namespace

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    try
    {
        lists_reports_newest_first();
        panel_opens_reports_through_handler();
        dashboard_entry_toggles_panel();
        std::cout << "report_panel_test PASS\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
