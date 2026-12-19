#pragma once

#include <QFrame>
#include <QString>

#include <functional>

class QLabel;
class QPushButton;
class QVBoxLayout;

namespace rm_terminal
{

    // 终端里的「复盘」页:列出每局自动生成的复盘网页,点一局就用系统浏览器打开。
    // 和自检页一样悬浮在主窗口里,不另开窗口。
    class ReportPanel final : public QFrame
    {
        Q_OBJECT
    public:
        explicit ReportPanel(QWidget* parent = nullptr);

        void setDirectory(const QString& directory);
        // 重新扫一遍目录,把每局的按钮按新的在前排出来。
        void refresh();
        // 默认用系统浏览器打开;测试里换成记录路径。
        void setOpenHandler(std::function<void(const QString&)> open);
        QSize sizeHint() const override;

    Q_SIGNALS:
        void closeRequested();

    protected:
        void paintEvent(QPaintEvent* event) override;
        void showEvent(QShowEvent* event) override;

    private:
        void open_path(const QString& path);

        QString directory_;
        std::function<void(const QString&)> open_;
        QLabel* hint_ = nullptr;
        QPushButton* compare_ = nullptr;
        QPushButton* folder_ = nullptr;
        QVBoxLayout* rows_ = nullptr;
    };

} // namespace rm_terminal
