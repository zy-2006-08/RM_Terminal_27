#pragma once

#include <QProcess>

#if defined(Q_OS_WIN)
#include <windows.h>
#endif

namespace rm_terminal
{
    // Windows 上 rm_terminal 启动后会释放自己的控制台窗口;之后再起的控制台子进程
    // (ffmpeg / piper / ffplay)默认会各自弹一个黑框,这里统一加 CREATE_NO_WINDOW 藏掉。
    inline void hide_child_console_window(QProcess* process)
    {
#if defined(Q_OS_WIN)
        process->setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* args) {
            args->flags |= CREATE_NO_WINDOW;
        });
#else
        Q_UNUSED(process);
#endif
    }
} // namespace rm_terminal
