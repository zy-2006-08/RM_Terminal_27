# 在 Windows 上装终端：宝宝教程

> 状态：安装包脚本和 CI 已写好，还没在 Windows 真机上验收；下面的步骤以真机验证后的安装包为准。

目标机器：Windows 10/11 x64。不需要装 Qt、Python、FFmpeg 或任何开发工具。

## 一、安装

1. 把 `RM-Terminal-Setup-<版本>.exe` 拷到那台 Windows 电脑（U 盘即可，不用联网）。
2. 双击它。安装包没有代码签名，Windows 可能弹蓝色提示：
   点「更多信息」→「仍要运行」。
3. 弹出管理员权限询问时点「是」。
4. 一路点「下一步」；「创建桌面快捷方式」按需勾选，最后点「安装」，装完会自动打开终端。
5. 第一次打开先选席位（红方 1/3/4/6 或蓝方对应席位）。

安装程序会自动：

- 把程序装到 `C:\Program Files\RM Terminal`，桌面/开始菜单留快捷方式；
- 放一份队内配置到 `C:\ProgramData\RM Terminal\rm_terminal.conf`（升级不会覆盖你改过的配置）；
- 给 `rm_terminal.exe` 添加入站 UDP 防火墙规则（卸载时删掉）；
- 自带 Qt、FFmpeg、离线中文语音（Piper + 超文模型），提醒语音不用再装东西。

## 二、连设备

- 网络：电脑网口/Wi-Fi 要能访问裁判系统 `192.168.12.1` 和图传端口 `3334/UDP`。
- 串口控制器（小机械臂）：USB 插上。配置里写的是 `controller_serial=auto`，终端会自动找
  带 USB VID 的串口。Windows 10/11 一般会自动装 CH340/CP210x 驱动；**离线电脑如果设备管理器里
  出现带感叹号的未知串口，要先装一次 USB 转串口驱动**。
- 提醒语音：安装包已带，不用配置。没有音频设备时只有横幅提醒。

## 三、文件在哪

- 配置：`C:\ProgramData\RM Terminal\rm_terminal.conf`（优先）或程序旁边的 `rm_terminal.conf`
- 日志：`%LOCALAPPDATA%\rm_terminal\rm_terminal.log`
- 录像、报告：`%APPDATA%\rm_terminal\`

## 四、升级 / 卸载

- 升级：直接运行新版本安装包，程序和配置自动更新/保留。
- 卸载：设置 → 应用 → RM 终端。`C:\ProgramData\RM Terminal\rm_terminal.conf` 会保留，避免升级或
  重装后丢配置。

模拟器不在 Windows 安装包里；需要模拟器时按 `BUILD.md` 在 macOS/Linux 或 WSL 里跑。
