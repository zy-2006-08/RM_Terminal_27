#include "piper_speech_backend.h"

#include "tactical_reminder.h"
#include "process_util.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>

#include <algorithm>

namespace rm_terminal
{
    namespace
    {

        // 一句话合成实测约 1.7 秒,大半是加载模型。到点卡住必须报失败,不能让准备状态一直挂着。
        constexpr int kSynthesizeTimeoutMs = 30000;
        constexpr int kPlaybackTimeoutMs = 60000;
        // 默认语速对应的 Piper 语速系数。操作手试听后选的是「快一点」那一档。
        constexpr double kDefaultLengthScale = 0.8;

    } // namespace

    PiperSpeechBackend::PiperSpeechBackend(const QString& install_dir, const QString& script, QObject* parent) : SpeechBackend(parent), script_(script), rate_wpm_(kDefaultReminderRateWpm)
    {
#if defined(Q_OS_WIN)
        // 安装包把语音资源放在 exe 旁的 tts/ 目录;ffplay.exe 在 tts/ 或 exe 旁。
        const QString dir = install_dir.isEmpty() ? QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("tts")) : install_dir;
        synth_exe_ = QDir(dir).filePath(QStringLiteral("piper.exe"));
        model_ = QDir(dir).filePath(QStringLiteral("voices/zh_CN-chaowen-medium.onnx"));
        for (const QString& candidate : {QDir(dir).filePath(QStringLiteral("ffplay.exe")), QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("ffplay.exe"))})
        {
            if (QFileInfo(candidate).isExecutable())
            {
                player_ = candidate;
                break;
            }
        }
        if (player_.isEmpty())
            player_ = QStandardPaths::findExecutable(QStringLiteral("ffplay"));
        if (!QFileInfo::exists(synth_exe_) || !QFileInfo::exists(model_))
            unavailable_ = QStringLiteral("未安装离线语音：缺少 %1 或 voices/zh_CN-chaowen-medium.onnx").arg(synth_exe_);
        else if (player_.isEmpty())
            unavailable_ = QStringLiteral("找不到播放程序（ffplay.exe）");
#else
        const QString dir = install_dir.isEmpty() ? QDir::home().filePath(QStringLiteral(".local/share/rm_terminal/tts")) : install_dir;
        synth_exe_ = QDir(dir).filePath(QStringLiteral("venv/bin/python"));
        model_ = QDir(dir).filePath(QStringLiteral("voices/zh_CN-chaowen-medium.onnx"));
        for (const auto* candidate : {"pw-play", "paplay", "aplay"})
        {
            player_ = QStandardPaths::findExecutable(QString::fromLatin1(candidate));
            if (!player_.isEmpty())
                break;
        }
        if (!QFileInfo::exists(synth_exe_) || !QFileInfo::exists(model_))
            unavailable_ = QStringLiteral("没装离线语音：运行 bash scripts/setup_voice.sh");
        else if (!QFileInfo::exists(script_))
            unavailable_ = QStringLiteral("找不到合成脚本 %1").arg(script_);
        else if (player_.isEmpty())
            unavailable_ = QStringLiteral("找不到播放程序（pw-play / paplay / aplay）");
#endif

        synth_watchdog_.setSingleShot(true);
        play_watchdog_.setSingleShot(true);
        QObject::connect(&synth_watchdog_, &QTimer::timeout, this, [this] {
                             discard(synth_);
                             finishSynthesis(
                                 false,
                                 QStringLiteral("语音合成超过 %1 秒未完成，已放弃").arg(kSynthesizeTimeoutMs / 1000));
        });
        QObject::connect(&play_watchdog_, &QTimer::timeout, this, [this] {
                             discard(play_);
                             finishPlayback(
                                 false, QStringLiteral("播放超过 %1 秒未完成，已放弃").arg(kPlaybackTimeoutMs / 1000));
        });
    }

    PiperSpeechBackend::~PiperSpeechBackend()
    {
        discard(synth_);
        discard(play_);
    }

    bool PiperSpeechBackend::setVoiceAndRate(const QString& voice, int rate_wpm)
    {
        if (!available())
            return false;
        if (!voice.isEmpty() && voice != this->voice())
            return false;
        rate_wpm_ = std::clamp(rate_wpm, kMinReminderRateWpm, kMaxReminderRateWpm);
        return true;
    }

    QString PiperSpeechBackend::lengthScale() const
    {
        // 语速越快,系数越小。225 是默认语速。
        const double scale = kDefaultLengthScale * kDefaultReminderRateWpm / rate_wpm_;
        return QString::number(std::clamp(scale, 0.5, 1.5), 'f', 2);
    }

    void PiperSpeechBackend::discard(QProcess*& slot)
    {
        if (!slot)
            return;
        auto* process = slot;
        slot = nullptr;
        // 先断开:kill() 是异步的,迟到的退出信号会被记到下一次操作的令牌上。
        process->disconnect(this);
        if (process->state() == QProcess::NotRunning)
        {
            process->deleteLater();
            return;
        }
        QObject::connect(process, &QProcess::finished, process, &QProcess::deleteLater);
        process->kill();
    }

    void PiperSpeechBackend::finishSynthesis(bool ok, const QString& error)
    {
        if (synth_token_ == 0)
            return;
        const auto token = synth_token_;
        synth_token_ = 0;
        synth_watchdog_.stop();
        Q_EMIT synthesizeFinished(token, ok, error);
    }

    void PiperSpeechBackend::finishPlayback(bool ok, const QString& error)
    {
        if (play_token_ == 0)
            return;
        const auto token = play_token_;
        play_token_ = 0;
        play_watchdog_.stop();
        Q_EMIT playbackFinished(token, ok, error);
    }

    void PiperSpeechBackend::synthesize(const QString& text, const QString& path, quint64 token)
    {
        discard(synth_);
        synth_token_ = token;
        if (!available())
        {
            finishSynthesis(false, unavailable_);
            return;
        }
        synth_ = new QProcess(this);
        hide_child_console_window(synth_);
        QObject::connect(synth_, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
                const bool ok = status == QProcess::NormalExit && code == 0;
                const QString detail =
                    ok ? QString()
                       : QString::fromUtf8(synth_->readAllStandardError()).trimmed().section(QLatin1Char('\n'), -1);
                finishSynthesis(ok, ok ? QString() : QStringLiteral("语音合成失败（%1）%2").arg(code).arg(detail));
        });
        QObject::connect(synth_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError) { finishSynthesis(false, QStringLiteral("语音合成启动失败：%1").arg(synth_->errorString()));
        });
        synth_watchdog_.start(kSynthesizeTimeoutMs);
#if defined(Q_OS_WIN)
        // piper.exe 命令行版从 stdin 读一行文本,选项用下划线风格。
        synth_->start(synth_exe_, {QStringLiteral("--model"), model_, QStringLiteral("--output_file"), path, QStringLiteral("--length_scale"), lengthScale()});
        synth_->write(text.toUtf8() + '\n');
        synth_->closeWriteChannel();
#else
        synth_->start(synth_exe_, {script_, QStringLiteral("--model"), model_, QStringLiteral("--output"), path, QStringLiteral("--length-scale"), lengthScale(), QStringLiteral("--"), text});
#endif
    }

    void PiperSpeechBackend::play(const QString& path, quint64 token)
    {
        discard(play_);
        play_token_ = token;
        if (!available())
        {
            finishPlayback(false, unavailable_);
            return;
        }
        if (!QFileInfo::exists(path))
        {
            finishPlayback(false, QStringLiteral("音频文件缺失: %1").arg(path));
            return;
        }
        play_ = new QProcess(this);
        hide_child_console_window(play_);
        QObject::connect(play_, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
                             const bool ok = status == QProcess::NormalExit && code == 0;
                             finishPlayback(ok, ok ? QString() : QStringLiteral("播放退出码 %1").arg(code));
        });
        QObject::connect(play_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError) { finishPlayback(false, QStringLiteral("播放启动失败：%1").arg(play_->errorString()));
        });
        play_watchdog_.start(kPlaybackTimeoutMs);
        play_->start(player_, player_arguments(player_, path, volume_));
    }

    bool PiperSpeechBackend::volumeAdjustable() const
    {
        const QString name = QFileInfo(player_).fileName();
        return name == QLatin1String("pw-play") || name == QLatin1String("paplay") || name == QLatin1String("ffplay") || name == QLatin1String("ffplay.exe");
    }

    QStringList player_arguments(const QString& player, const QString& path, double volume)
    {
        const QString name = QFileInfo(player).fileName();
        const double clamped = std::clamp(volume, 0.0, 1.0);
        // pw-play 收 0–1 的小数,paplay 收 0–65536 的整数;aplay 没有音量参数。
        if (name == QLatin1String("pw-play"))
            return {QStringLiteral("--volume=%1").arg(clamped, 0, 'f', 2), path};
        if (name == QLatin1String("paplay"))
            return {QStringLiteral("--volume=%1").arg(qRound(clamped * 65536)), path};
        if (name == QLatin1String("ffplay") || name == QLatin1String("ffplay.exe"))
            return {QStringLiteral("-nodisp"), QStringLiteral("-autoexit"), QStringLiteral("-loglevel"), QStringLiteral("error"), QStringLiteral("-volume"), QString::number(qRound(clamped * 100)), path};
        return {path};
    }

    void PiperSpeechBackend::stop()
    {
        discard(play_);
        // 被主动停止不是一次「播完」:清掉令牌,不发完成回调,否则会触发第二遍。
        play_token_ = 0;
        play_watchdog_.stop();
    }

} // namespace rm_terminal
