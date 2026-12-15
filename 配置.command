#!/bin/bash
# 双击打开图形配置编辑器（修改仓库里的 rm_terminal.conf）。
cd "$(dirname "$0")" || exit 1
PY=".venv/bin/python"
[ -x "$PY" ] || PY="$(command -v python3 || true)"
if [ -z "$PY" ] || [ ! -x "$PY" ]; then
  echo "找不到 Python 3。先运行 bash scripts/install_macos.sh 安装环境。"
  read -r -p "按回车关闭窗口..." _
  exit 1
fi
if ! "$PY" -c "import tkinter" >/dev/null 2>&1; then
  TK_PKG=$("$PY" -c 'import sys; print(f"python-tk@{sys.version_info.major}.{sys.version_info.minor}")' 2>/dev/null || echo python-tk)
  echo "配置编辑器需要 Tkinter（当前 Python 没有）。"
  if [ "$(uname -s)" = Darwin ]; then
    echo "请先运行：brew install $TK_PKG"
  else
    echo "请先运行：sudo apt install python3-tk"
  fi
  read -r -p "按回车关闭窗口..." _
  exit 1
fi
exec "$PY" scripts/config_editor.py --config "$(pwd)/rm_terminal.conf"
