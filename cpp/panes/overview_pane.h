#pragma once

#include "overview.h"

#include <QWidget>

namespace rm_terminal
{

    // 指挥手的「大局」(大局判断表.md):顶上一行写现在控制度,下一行普通字号写照这样到终场会赢/会输,
    // 中间突出终场控制度(我方:敌方和领先/落后多少),下面是翻盘/守住那条行动建议(带倒计时)和增益。
    // 配色只用主题的白和青色点缀;固定的时间点在旁边的「接下来的时间点」面板;格子矮时先收起增益行。
    class OverviewPane : public QWidget
    {
    public:
        explicit OverviewPane(QWidget* parent = nullptr);

        void setOverview(Overview overview);
        void setOwnFaction(std::uint32_t faction);
        const Overview& overview() const { return overview_; }

        QSize sizeHint() const override;
        QSize minimumSizeHint() const override;

    protected:
        void paintEvent(QPaintEvent*) override;

    private:
        Overview overview_;
        std::uint32_t own_faction_ = 1;
    };

} // namespace rm_terminal
