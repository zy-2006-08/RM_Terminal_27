#!/bin/bash
# 双击试播本机内录；也可用 ./重装相机试播.command /路径/录像.mp4 指定其他片段。
set -eu
export PATH="/opt/homebrew/bin:/usr/local/bin:$PATH"
root=$(cd "$(dirname "$0")" && pwd)
terminal=${RM_TERMINAL_BINARY:-"$root/build/macos/rm_terminal"}
mode=
case ${1:-} in D1|D2|D3|D5) mode=$1; shift ;; esac
clip=${1:-"$root/artifacts/camera-demo/预览.mp4"}
if [[ $# == 0 && ! -f "$clip" ]]; then
    clip=$(osascript -e 'POSIX path of (choose file with prompt "选择工业相机内录视频")')
fi
[[ -f "$clip" ]] || { echo "找不到录像：$clip" >&2; exit 1; }
[[ -x "$terminal" && -x "$root/.venv/bin/python" ]] || { echo '请先构建终端并安装模拟器环境。' >&2; exit 1; }
work=$(mktemp -d "${TMPDIR:-/tmp}/rm-camera.XXXXXXXX")
trap 'rm -rf "$work"' EXIT

# 底盘沿用默认 UDP 图传，工业相机走 300 字节自定义数据块。
echo "准备循环试播（最多前 30 秒）：$clip"
if [[ -n $mode ]]; then
    [[ $clip = /* ]] || clip="$PWD/$clip"
    cd "$root"
    .venv/bin/python -m sim.camera_d "$mode" "$clip" "$work/clip.d"
    RM_PREP_SEC=1 RM_CHECK_SEC=1 RM_COUNTDOWN_SEC=1 .venv/bin/python -m sim.run_simulator \
        --seat 1 --no-panel --terminal "$terminal" --camera-demo "$work/clip.d" --camera-d "$mode"
    exit
fi
ffmpeg -nostdin -v error -i "$clip" -t 30 -map 0:v:0 -an \
    -vf 'fps=5,scale=256:192:force_original_aspect_ratio=decrease:force_divisible_by=2,pad=256:192:(ow-iw)/2:(oh-ih)/2,setsar=1' \
    -q:v 18 -pix_fmt yuvj420p -f mjpeg "$work/clip.mjpeg"
[[ -s "$work/clip.mjpeg" ]] || { echo '录像没有可播放的视频帧。' >&2; exit 1; }

cd "$root"
echo '模拟比赛开始后，点击「图传」放大，再点小窗切换底盘和工业相机画面。关闭终端即可停止。'
RM_PREP_SEC=1 RM_CHECK_SEC=1 RM_COUNTDOWN_SEC=1 .venv/bin/python -m sim.run_simulator \
    --seat 1 --no-panel --terminal "$terminal" --camera-demo "$work/clip.mjpeg"
