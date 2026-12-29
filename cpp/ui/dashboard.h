#pragma once

#include "config.h"
#include "domain.h"
#include "map_pane.h"
#include "mark_toolbar.h"
#include "game_result.h"
#include "layout_profile.h"
#include "popup_state.h"
#include "roster_pane.h"
#include "roster_panel.h"
#include "self_status_pane.h"
#include "timeline_pane.h"
#include "battle_analysis_pane.h"
#include "overview_pane.h"
#include "buff_ledger.h"
#include "event_feed_pane.h"
#include "glass.h"
#include "link_health.h"
#include "match_alerts.h"
#include "next_step.h"
#include "next_step_pane.h"
#include "top_bar.h"
#include "ui_profile.h"
#include "ui_mode.h"
#include "video_receiver.h"
#include "video_wall.h"

#include <QImage>
#include <QLabel>
#include <QQuickWidget>
#include <QStackedLayout>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QWidget>
#include <array>
#include <cstddef>
#include <functional>
#include <map>
#include <optional>
#include <string>

class QAbstractButton;
class QComboBox;
class QPushButton;
class QSlider;
class QMouseEvent;

namespace rm_terminal
{

    class ReminderController;
    class ReminderDialog;
    class ReportPanel;
    class SelfCheckPanel;
    class UiProfileController;
    class UnitGridLayout;
    class LayoutEditor;

    // 横幅行状态灯的富文本:每条链路一个圆点,不正常时圆点后跟几个字说明。
    QString link_lights_html(const LinkReport& report);

    // VideoReceiver::snapshot() 的计数器是**累计值**。
    struct VideoFaultCounts
    {
        qint64 missing = 0;
        qint64 out_of_order = 0;
        qint64 duplicates = 0;
        qint64 incomplete = 0;
        qint64 expired = 0;
    };

    VideoFaultCounts video_fault_counts(const VideoReceiver* video);

    constexpr MonotonicMs kVideoFaultHoldMs = 3000;

    // 累计计数器用 `>0` 判定,会让开局的一次丢包在整场比赛里永久挂在界面上,操作手
    // 无法分辨「正在丢包」和「三十分钟前丢过一次」。这里只报告相对基线的新增量,并
    // 让它可见 kVideoFaultHoldMs —— 否则单帧抖动会一闪而过看不见。恢复后自动消失。
    class VideoFaultTracker
    {
    public:
        QString faultLine(const VideoFaultCounts& counts, MonotonicMs now);

    private:
        VideoFaultCounts baseline_;
        bool seeded_ = false;
        MonotonicMs visible_until_ = 0;
        QString held_;
    };

    // 图传状态。正常返回单行状态;仅在**新增**故障时追加故障行。tracker 为空时不做
    // 增量判定,只返回状态文字。
    QString video_panel_text(const VideoReceiver* video, VideoFaultTracker* tracker = nullptr, MonotonicMs now = 0);

    // 只是喂给面板的行数上限,不决定面板高度(面板画到自己那一格满为止)。取值需
    // 覆盖全屏下能显示的行数,否则高分辨率下面板底部会空着。
    constexpr std::size_t kEventPanelRows = 24;

    QColor event_level_color(std::uint32_t level);

    // 全宽告警带的文字。空字符串表示一切正常,调用方据此隐藏整条 —— 常态占位会让
    // 操作手习惯性忽略它,而这条带子存在的唯一目的就是打破这种忽略。
    QString alert_strip_text(const Snapshot& snapshot, const VideoReceiver* video);

    // Countdown and HP survive into the video overlay because during blinding they
    // are the only match state the operator can still rely on.
    QString video_overlay_countdown_text(const Snapshot& snapshot);
    QString video_overlay_hp_text(const Snapshot& snapshot);

    // Snapshot -> popup machine inputs. Separate from the machine so the machine stays
    // free of the Field/Snapshot vocabulary and testable on plain values.
    PopupInputs popup_inputs(const Snapshot& snapshot);

    // Popup::None yields an empty string, and the caller hides the overlay on empty
    // rather than showing a blank panel.
    QString popup_text(Popup popup, std::optional<std::int32_t> countdown_sec);

    // 标题/说明分开返回,而不是继续传一个带 \n 的整串:两者在 QML 里是不同字号的
    // 两层,合成一串就无法分层排版。popup_text 保留给日志和测试断言。
    QString popup_title(Popup popup);
    QString popup_detail(Popup popup);

    QString popup_kind(Popup popup);

    // BGR24 from the decoder maps to Format_BGR888, and the QImage borrows the
    // caller's bytes, so the returned image must be consumed before the next frame.
    QImage frame_to_image(const QByteArray& frame, int width, int height);

    // Q_OBJECT so findChild<VideoPane*> resolves through qobject_cast. Looking these
    // up by name as a bare QWidget and casting would be unchecked.
    class VideoPane final : public QWidget
    {
        Q_OBJECT
    public:
        explicit VideoPane(QWidget* parent = nullptr);
        void setFrame(const QImage& image);
        void setStatus(const QString& status);

        // Cover 会把画面放大到铺满整格并裁掉溢出的边,Fit 保留全幅、四周留黑边。
        // 信息页缩略图用 Cover(黑边比裁边更显眼),全屏图传用 Fit —— 全屏下操作手要看
        // 到完整视野,裁掉边缘可能裁掉对手。
        enum class Scaling
        {
            Fit, Cover };
        void setScaling(Scaling scaling);
        // 信息页的小窗:切角、底部一行「图传 / 点击放大」。全屏页不画。
        void setCaption(bool caption);
        // P 设置面板的图传方向「反向」:画面转 180°。
        void setRotated(bool rotated);
        // 画中画小窗(重装的第二路图传)。空图 = 不画,恢复成只有一个画面的老样子。
        // hint 非空时小窗右下角写提示、点小窗发 insetClicked,不触发 clicked。
        void setInset(const QImage& image, const QString& label, const QString& hint = QString());
        // 主画面左上角的名字条(底盘 / 发射机构)。空串不画。信息页的小窗不叫这个,免得压画面。
        void setMainLabel(const QString& label);
        // 上一帧画出来的画中画区域;没有画小窗时为空。给点击命中和测试看。
        QRect insetRect() const { return insetRect_; }

        // Observation only. Returns the owned copy this pane is painting, so a caller
        // can confirm both panes received the same frame.
        const QImage& currentFrame() const { return image_; }

    Q_SIGNALS:
        void clicked();
        void insetClicked();

    protected:
        void mousePressEvent(QMouseEvent* event) override;
        void paintEvent(QPaintEvent* event) override;

    private:
        QImage image_;
        QString status_ = QStringLiteral("waiting for video");
        Scaling scaling_ = Scaling::Fit;
        bool caption_ = false;
        bool rotated_ = false;
        QImage inset_;
        QString inset_label_;
        QString inset_hint_;
        QString main_label_;
        QRect insetRect_;
    };

    // Hands ONE already-owned full-resolution frame to both panes. The small info-page
    // pane downscales it for display in VideoPane::paintEvent; the full-screen pane
    // draws it at full resolution.
    //
    // Both panes are fed unconditionally, including the one on the hidden page. A
    // visibility short-circuit would leave the target pane holding the previous frame
    // at the instant of a switch, so the operator would see a stale picture for one
    // tick exactly when the layout changed.
    void apply_frame(VideoPane* thumbnail, VideoPane* full, const QImage& frame);

    class Dashboard final : public QWidget
    {
    public:
        explicit Dashboard(const Config& config, QWidget* parent = nullptr);

        // `now` is injected, never read inside this class: the caller's snapshot and
        // this mode decision must come from the same instant, and a second clock
        // source here would diverge from the one feeding Store::snapshot.
        void update(const Snapshot& snapshot, const VideoReceiver* video, MonotonicMs now);

        // 图传单独走快节拍(新帧一到就换),不跟 250ms 的数据快照绑在一起。
        void refreshVideo(const VideoReceiver* video);

        // 重装的第二路图传(发射机构的工业相机)。空图表示掉线:清掉画中画,正在看的大图
        // 若切到了第二路就回退到底盘主画面。只对重装生效;没收到过第二路时界面和原来一样。
        void setCameraFrame(const QImage& image);

        // 提醒功能后置接入。Dashboard 在测试里被单独构造(布局测试不该被迫拉起语音
        // 后端和配置文件),所以入口按钮先建好、控制器后挂上:没挂时按钮显示为不可用,
        // 而不是让整个仪表盘依赖一个可选子系统。
        void attachReminders(ReminderController* controller);

        // 操作手的界面设置。挂上后状态条出现「界面设置」按钮,当前方案立刻生效,以后每次改动
        // 都会重排。不挂时(测试、回放截图)用席位默认布局。比赛中(收到「比赛中」阶段)按钮
        // 置灰、设置页收起,直到收到别的阶段。
        void attachUiProfiles(UiProfileController* controller);
        // 按方案藏面板、调细项。attachUiProfiles 之外也给测试直接调用。
        // editing:界面设置页开着时按它正在改的那份排,「有急事才弹出」的「下一步」也画在格子里好摆。
        void applyUiScheme(const UiScheme& scheme, bool editing = false);
        // 界面设置页(一页搞定:方案、拖面板、细项)。
        bool uiSettingsVisible() const;
        void setUiSettingsVisible(bool visible);
        LayoutEditor* layoutEditor() const { return layout_editor_; }

        // 空字符串隐藏。实况录制是红点,回放是青色播放标记。
        void setRecordingStatus(const QString& text);

        // 横幅行里的四个链路状态灯。第一次调用前整块隐藏:回放和布局测试都不会调用它,
        // 那时显示一排「重连中」只会误导。
        void setLinkReport(const LinkReport& report);

        // 自检页。第一次调用后才启用「自检」按钮和赛前自动弹出;赛前(还没有比赛数据、
        // 赛外、准备、自检阶段)自动打开一次,倒计时或比赛开始时自动收起,操作手关掉后
        // 本阶段不再自己弹出。自检页开着时普通弹窗让位:它已经把链路情况说得更清楚。
        void setSelfCheck(const SelfCheck& check);
        bool selfCheckVisible() const;
        void setSelfCheckVisible(bool visible);

        // 复盘页:列出 reports 目录里每局自动生成的复盘,点一局用浏览器打开。
        void setReportsDirectory(const QString& directory);
        bool reportPanelVisible() const;
        void setReportPanelVisible(bool visible);

        // 事件提醒横幅。排队规则见 BannerQueue;显示在顶部比分栏正下方,不进 layout,
        // 出现和消失都不会推动其他控件。
        void showAlert(const QString& text, AlertLevel level, MonotonicMs now);
        // 我方基地被攻击:地图上闪 kBaseFlashMs。
        void flashBase(MonotonicMs now);
        // 这一局每秒的记录(主程序那份),指挥手的大局画趋势线用。
        void setMatchLog(const MatchLog* log) { match_log_ = log; }
        QString alertBannerText() const;

        // 回放控制栏只在回放模式出现。用回调而不是 Dashboard 信号,避免这个只做
        // 展示的控件反向依赖主程序里的 ReplayPlayer。
        void showReplayControls(bool visible);
        void setReplayProgress(qint64 position_ms, qint64 duration_ms);
        void setReplayPaused(bool paused);
        void setReplaySeekHandler(std::function<void(qint64)> handler);
        void setReplayPauseHandler(std::function<void()> handler);
        void setReplaySpeedHandler(std::function<void(double)> handler);

        UiMode mode() const;
        ModeReason reason() const;
        void forceMode(std::optional<UiMode> forced);

        void showVideoPage();
        void showInfoPage();

        Popup popup() const { return popups_.popup(); }

        // Structured layout evidence: mode, reason, and the geometry of every pane that
        // distinguishes the two layouts. Deliberately carries no match data or robot
        // coordinates - it is evidence about the LAYOUT, and mixing live values in would
        // make a byte-for-byte diff fail for reasons that have nothing to do with layout.
        std::string layoutDump() const;

        Role role() const { return role_; }

        // 指挥手往服务器发指令(地图标记)走这里;没设或断线时一律不发、不排队。
        using CommandSender = std::function<bool(const char* topic, const std::string& payload)>;
        void setCommandSender(CommandSender sender);
        void setLinkUp(bool up);
        // 步兵、重装挂了复活框(revive_popup.h)时传 true:阵亡不再弹「已阵亡 等待复活」,
        // 由复活框照官方选手端接管。弹窗状态机和日志不变,只是不画这一种。
        void setEliminatedOverlayReplaced(bool replaced);
        // 状态条上的键鼠控制开关。传空函数(其他席位)时开关隐藏。
        void setKeyboardMouseToggle(std::function<void()> toggle);
        // 非空时跟在状态条的席位名后面,例如「键鼠控制中（Esc 退出）」。
        void setKeyboardMouseStatus(const QString& text);
        // P 设置面板的「图传方向」:两块图传都转 180°。
        void setVideoRotated(bool rotated);
        // 指挥手没有自己的图传:图传格子里是队友图传的小墙,图传页是大墙。两面墙每一拍都喂,和 apply_frame
        // 一个道理。其他席位没有墙,调了什么都不做。
        void setWallFeeds(std::vector<WallFeed> feeds);
        // 状态条左边能量机关那一格(只有步兵在比赛中):「F · 长按开启小能量机关 (1)」。按住 F 或按住
        // 这一格一秒开启。text 为空时藏起来;lit 是现在能不能开,progress 是按住的进度。
        void setRuneEntry(const QString& text, bool lit, double progress, const QString& tooltip);
        void setRuneEntryHold(std::function<void(bool down)> hold);
        // 赛前一直挂在比分上方的提醒(性能体系还是默认),空串去掉。赛前卡片上有「性能体系」按钮时
        // 不再单独挂:同一句话已经写在按钮上。
        void setPreMatchReminder(const QString& text);
        // 赛前卡片(准备、自检、倒计时)上「性能体系 · P」按钮下面那行字,写现在选的是什么;空串时
        // 不显示这个按钮(不是步兵)。warn 用黄字:还是默认,开赛就锁定。
        void setPreMatchPerformance(const QString& text, bool warn);
        // 点赛前卡片上的「性能体系」:打开 P 设置面板。
        void setPerformanceHandler(std::function<void()> open);
        // P 设置面板开着时比赛弹窗让开:弹窗画在最上层,不让就盖住面板。
        void setSettingsPanelOpen(bool open);
        // 赛前卡片上现在有哪几个大按钮(按钮第一行的字),没显示卡片时为空。
        QStringList preMatchButtons() const { return pre_match_titles_; }
        // 指挥手地图下的标记工具条,其他席位为 nullptr。
        MarkToolbar* markToolbar() const { return mark_toolbar_; }
        // 这块面板现在在画面里才返回它的卡片,不在时返回 nullptr。
        QWidget* paneCard(PaneId pane) const;
        // 这个席位有这块面板就返回它的卡片,不管现在在不在画面里。主程序启动时用它放装配/飞镖/哨兵/本车:
        // 启动时的方案里没有这块,后来加回画面或换了方案,里面照样有按钮。
        QWidget* roleCard(PaneId pane) const;
        // 把主程序建的面板放进卡片。用它而不是往 paneCard()->layout() 里加:「本车」卡片下半截
        // 已经装着图传,指令面板要排在图传上面。
        void placePane(PaneId pane, QWidget* widget);
        // 卡片标题栏右侧的小字(富文本),例如「本车」的「● 就绪」。
        void setPaneHeader(PaneId pane, const QString& rich_text);

        // 「下一步」现在给「能量机关 · 按住」按钮标的编号(空串 = 不标),主程序转给本车面板。
        QString runeBadge() const { return rune_badge_; }
        // 第 1 件换了、要念出来的那句话;取一次就清空。
        QString takeNextSpeech();
        const std::vector<NextCard>& nextCards() const { return next_cards_; }
        // 这一帧双方的增益(update() 里算好),主程序把哨兵姿态那一份转给哨兵面板。
        const BuffBoard& buffBoard() const { return buffs_; }

    protected:
        // The popup is outside both page layouts (see popup_ below), so nothing else
        // would ever resize it.
        void resizeEvent(QResizeEvent* event) override;
        // 窗口背景:深空渐变 + 光晕(theme::backdrop)。
        void paintEvent(QPaintEvent* event) override;
        bool eventFilter(QObject* watched, QEvent* event) override;

    private:
        void refreshPage();
        void placeSelfCheck();
        void placeReportPanel();
        void placeBanner();
        void placeAlertStrip();
        void placeVideo();
        void capVideo();
        void layoutCells(const LayoutProfile& profile);
        // Two VideoPane instances, one per page, sharing the single resident
        // VideoReceiver. The same pane is deliberately NOT reparented between pages:
        // the reason is engineering determinism, avoiding a simultaneous
        // parent/geometry/repaint change at the moment of a switch, so each page's
        // layout ownership is fixed and each page always holds its own copy of the
        // latest frame. The cost is one extra lightweight widget.
        QStackedLayout* stack_;
        QWidget* info_page_;
        QWidget* video_page_;

        static constexpr int kStatusHeight = 28;
        ChipLabel* mode_banner_;
        ChipLabel* alert_strip_;
        QString alert_text_;
        QString pre_match_reminder_;
        // 赛前卡片:QML 弹窗里画四个大按钮的样子,底下叠同样大小的透明按钮接点击(弹窗那层
        // 铺满整窗、不接鼠标)。按钮顺序固定:性能体系、键鼠控制、战术提醒、界面设置。
        void syncPreMatchCard(bool shown);
        void setPreMatchHover(int key);
        QString pre_match_performance_;
        bool pre_match_performance_warn_ = false;
        std::function<void()> performance_handler_;
        bool settings_panel_open_ = false;
        bool pre_match_card_shown_ = false;
        QString reminder_summary_;
        std::array<QAbstractButton*, 4> pre_match_hits_{};
        int pre_match_hover_ = -1;
        QStringList pre_match_titles_;
        QVariantList pre_match_model_;
        QRect pre_match_card_rect_;

        // 固定在横幅行右端。刻意不放进 QML 顶部栏:1280 宽度下顶部栏右侧只剩约 19px,
        // 塞进去会压到前哨站徽标。
        GlassButton* reminder_entry_;
        ChipLabel* recording_status_;
        ChipLabel* link_lights_;
        GlassButton* self_check_entry_;
        GlassButton* report_entry_;
        GlassButton* keyboard_mouse_entry_;
        GlassButton* ui_settings_entry_;
        GlassButton* rune_entry_;
        UiProfileController* ui_profiles_ = nullptr;
        LayoutEditor* layout_editor_ = nullptr;
        QTimer* preview_timer_ = nullptr;
        QTimer* preview_grab_ = nullptr;
        // 每块面板最后一次在主画面上的样子:组件库里 QML 面板的缩略图从这里取。
        std::map<PaneId, QPixmap> pane_shots_;
        std::uint32_t self_robot_id_ = 3;
        void refreshEditorPreview();
        // 整个窗口(不含设置页)的样子,画在窗口背景上。
        QPixmap windowShot();
        void rememberPaneShots(const QPixmap& shot);
        QPixmap paneImage(PaneId pane, QSize size);
        void setEditingLook(bool on);
        bool editing_look_ = false;
        bool ui_locked_ = false;
        SelfCheckPanel* self_check_ = nullptr;
        ReportPanel* report_panel_ = nullptr;
        bool self_check_enabled_ = false;
        bool was_pre_match_ = false;
        GlowBanner* alert_banner_ = nullptr;
        CriticalEdgeGlow* critical_edge_ = nullptr;
        BannerQueue banners_;
        MonotonicMs base_flash_until_ = 0;
        bool our_base_left_ = true;
        ReminderController* reminders_ = nullptr;
        ReminderDialog* reminder_dialog_ = nullptr;

        // 席位决定信息页的布局(见 layout_profile.h),本次运行内不变。
        Role role_ = Role::Infantry;
        QString seat_label_;
        QString keyboard_mouse_status_;
        bool eliminated_overlay_replaced_ = false;
        // 每种面板外面那张卡片,按 PaneId 索引;不在当前布局里的卡片隐藏、不进网格。
        std::map<PaneId, QWidget*> pane_cards_;
        UnitGridLayout* grid_ = nullptr;
        LayoutProfile current_profile_;
        // 「下一步」:格子里那块和「有急事才弹出」时浮在中间的那块。
        NextStepPane* next_pane_ = nullptr;
        GlassCard* next_popup_ = nullptr;
        NextStepPane* next_popup_pane_ = nullptr;
        NextStepBoard next_board_;
        BuffTracker buff_tracker_;
        BuffBoard buffs_;
        std::vector<NextCard> next_cards_;
        bool next_enabled_ = false;
        bool next_popup_mode_ = false;
        UiOptions next_options_;
        std::optional<NextRule> spoken_rule_;
        QString pending_speech_;
        QString rune_badge_;
        void updateNextStep(const Snapshot& snapshot, MonotonicMs now);
        void placeNextPopup();
        void setVideoStatus(const QString& status);
        // 把底盘帧和第二路(画中画或主画面)铺到信息页和图传页的两块图传上。
        void showFeeds();
        // 点画中画小窗:底盘和发射机构互换大小。
        void toggleCameraMain();
        // 图传小窗藏起来了(只对装在「本车」卡片里的小窗有效)。
        bool video_hidden_ = false;

        void sendMark(double x_m, double y_m, std::optional<std::uint32_t> enemy_id);
        MarkToolbar* mark_toolbar_ = nullptr;
        MarkGate mark_gate_;
        std::vector<std::pair<MarkDraft, MonotonicMs>> sent_marks_;
        CommandSender command_sender_;
        bool link_up_ = false;
        MonotonicMs last_now_ = 0;
        MonotonicMs mark_lifetime_ms_ = 30000;
        std::uint32_t own_faction_ = 1;

        QWidget* replay_bar_;
        QPushButton* replay_play_;
        QSlider* replay_slider_;
        QLabel* replay_time_;
        QComboBox* replay_speed_;
        std::function<void(qint64)> replay_seek_;
        std::function<void()> replay_pause_;
        std::function<void(double)> replay_speed_handler_;

        TopBar* top_bar_;
        RosterPanel* ally_roster_;
        RosterPanel* enemy_roster_;
        BattleAnalysisPane* analysis_;
        // 只有指挥手有:战场数据分析那一格换成大局。
        OverviewPane* overview_ = nullptr;
        const MatchLog* match_log_ = nullptr;
        MapEffectTracker map_effects_;
        SelfStatusPane* self_status_ = nullptr;
        TimelinePane* timeline_ = nullptr;

        MapPane* map_;
        EventFeedPane* event_;
        QLabel* video_stats_;
        VideoPane* info_video_pane_;

        VideoPane* video_full_pane_;
        QLabel* video_countdown_;
        QLabel* video_hp_;
        qint64 last_video_frame_count_ = -1;
        QString video_status_;
        // 底盘这一路最近一帧;第二路最近一帧(空 = 没收到或掉线)。camera_main_:第二路现在是大图。
        QImage chassis_frame_;
        QImage camera_frame_;
        bool camera_main_ = false;
        VideoWall* wall_compact_ = nullptr;
        VideoWall* wall_full_ = nullptr;

        // Child of the Dashboard itself rather than of either page, so one instance
        // covers both layouts. A per-page copy could disagree about what is blocking,
        // and a mode switch would swap one popup for another mid-condition.
        //
        // Initialised here, not just in the constructor body: resizeEvent can fire
        // while the constructor is still building the layouts, before this member is
        // assigned, and the override must be able to tell that apart.
        QQuickWidget* popup_ = nullptr;

        // 结算动画独立于弹窗层,和上游一样是单独一个部件:它要盖住整屏(含弹窗),
        // 而且生命周期由「本局是否已判定胜负」决定,与弹窗的 dwell 规则无关。
        QQuickWidget* victory_ = nullptr;
        GameResult shown_result_ = GameResult::None;
        // 操作手按 Esc 关掉的是哪一次结算。存结果而不是 bool:同一局结算里面板不再
        // 弹回来(update() 每 250ms 跑一次,bool 会被下一跳的 raise() 推翻),
        // 而下一局换出新结果时自动恢复显示。
        GameResult dismissed_result_ = GameResult::None;

        UiModeMachine machine_;
        UiMode logged_mode_ = UiMode::Info;
        PopupStateMachine popups_;
        Popup logged_popup_ = Popup::None;
        VideoFaultTracker video_faults_;
        bool video_expanded_ = false;
    };

} // namespace rm_terminal
