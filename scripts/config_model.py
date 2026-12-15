"""rm_terminal.conf 的解析、校验和保留注释的写回。

校验规则与 cpp/app/config.cpp 对齐。唯一额外限制：mqtt_port / udp_port 必须
在 1..65535（C++ 只检查正整数，但超过 65535 的端口无法使用）。
"""

from __future__ import annotations

import os
import re
import shutil
import tempfile
from dataclasses import dataclass
from pathlib import Path

INT_MAX = 2147483647
_INT_RE = re.compile(r"^[+-]?[0-9]+$")


class ConfigError(Exception):
    pass


@dataclass(frozen=True)
class FieldSpec:
    key: str
    label: str
    group: str
    kind: str  # text | int | bool | enum | ipv4
    default: str
    help: str
    min_value: int | None = None
    max_value: int | None = None
    choices: tuple[tuple[str, str], ...] = ()
    optional: bool = False
    toggle_label: str = ""


_SEATS = (
    ("1", "红方 1 号 · 重装"),
    ("3", "红方 3 号 · 步兵"),
    ("4", "红方 4 号 · 步兵"),
    ("6", "红方 6 号 · 指挥手"),
    ("101", "蓝方 1 号 · 重装"),
    ("103", "蓝方 3 号 · 步兵"),
    ("104", "蓝方 4 号 · 步兵"),
    ("106", "蓝方 6 号 · 指挥手"),
)

_BAUDS = tuple(
    (str(baud), str(baud))
    for baud in (9600, 19200, 38400, 57600, 115200, 230400, 460800, 921600)
)

_HWACCEL = (
    ("none", "none · 软件解码"),
    ("vaapi", "vaapi · Intel 核显硬解"),
    ("auto", "auto · 有核显就硬解，失败退回软解"),
)

_LOG_LEVELS = (
    ("debug", "debug · 调试"),
    ("info", "info · 一般信息"),
    ("warning", "warning · 警告"),
    ("error", "error · 只记错误"),
)

FIELDS = (
    FieldSpec(
        "mqtt_host", "MQTT 服务器地址", "网络与图传", "text", "127.0.0.1",
        "官方服务器在比赛网络里通常是 192.168.12.1；本地模拟器用 127.0.0.1。",
    ),
    FieldSpec(
        "mqtt_port", "MQTT 端口", "网络与图传", "int", "3333",
        "2027 协议用 3333。", min_value=1, max_value=65535,
    ),
    FieldSpec(
        "udp_port", "图传接收端口", "网络与图传", "int", "3334",
        "2027 协议用 3334。", min_value=1, max_value=65535,
    ),
    FieldSpec(
        "video_hwaccel", "图传解码方式", "网络与图传", "enum", "none",
        "none = 软件解码（最稳）；vaapi = Intel 核显硬解（需在 render 组）；auto = 能用硬解就用。",
        choices=_HWACCEL,
    ),
    FieldSpec(
        "video_relay_host", "图传转发地址", "网络与图传", "ipv4", "",
        "地面席位把图传转发到指挥手有线网卡的 IPv4，例如 10.27.0.6；不设置 = 不转发。",
        optional=True, toggle_label="启用图传转发（不勾选 = 不转发）",
    ),
    FieldSpec(
        "video_wall_port", "图传墙起始端口", "网络与图传", "int", "3340",
        "指挥手按 起始端口 + 车号 监听（+1 / +3 / +4）；不能和「图传接收端口」撞上。",
        min_value=1, max_value=65531,
    ),
    FieldSpec(
        "self_robot_id", "固定席位", "席位与界面", "enum", "3",
        "不设置时每次启动都会让操作手选席位；设了就用这里固定。命令行 --seat 优先。",
        choices=_SEATS, optional=True,
        toggle_label="在配置里固定席位（不勾选 = 每次启动时选择）",
    ),
    FieldSpec(
        "display_fullscreen", "全屏显示", "席位与界面", "bool", "false",
        "是否在官方 1080p 显示器上全屏（重装和指挥手席位常用）。",
    ),
    FieldSpec(
        "display_screen", "指定显示器", "席位与界面", "text", "",
        "填写启动日志里列出的 QScreen 名称，例如 HDMI-1；不设置 = 主屏。",
        optional=True, toggle_label="指定显示器（不勾选 = 用主屏）",
    ),
    FieldSpec(
        "stale_window_ms", "数据过期窗口（毫秒）", "时间与提醒", "int", "2200",
        "超过这个时间没更新的字段会标成「过期」。必须大于 1000，否则位置数据刚收到就过期。",
        min_value=1, max_value=INT_MAX,
    ),
    FieldSpec(
        "mode_exit_hysteresis_ms", "退出视频模式等待（毫秒）", "时间与提醒", "int", "3000",
        "致盲数据连续干净这么久，界面才允许退出视频模式，防止来回闪。",
        min_value=1, max_value=INT_MAX,
    ),
    FieldSpec(
        "blind_stale_fallback_ms", "致盲超时回退（毫秒）", "时间与提醒", "int", "15000",
        "致盲数据过期多久后强制回退到视频模式；填 0 = 关闭这个回退。",
        min_value=0, max_value=INT_MAX,
    ),
    FieldSpec(
        "map_mark_ms", "地图标记停留（毫秒）", "时间与提醒", "int", "30000",
        "地图标记保留多久，最后 5 秒淡出。", min_value=1, max_value=INT_MAX,
    ),
    FieldSpec(
        "mqtt_keepalive_s", "MQTT 保活（秒）", "时间与提醒", "int", "5",
        "网线拔掉后大约两个保活周期才能发现。", min_value=1, max_value=INT_MAX,
    ),
    FieldSpec(
        "alert_control_gap", "控制度落后提醒（分）", "时间与提醒", "int", "30",
        "控制度落后多少分触发一次提醒。", min_value=1, max_value=INT_MAX,
    ),
    FieldSpec(
        "event_history_capacity", "事件历史条数", "时间与提醒", "int", "50",
        "事件历史最多保留多少条，满了丢最旧的。", min_value=1, max_value=INT_MAX,
    ),
    FieldSpec(
        "controller_serial", "控制器串口", "控制器与语音", "text", "",
        "填 auto 自动识别；或固定路径如 /dev/serial/by-id/...（比 /dev/ttyUSB0 稳）。不设置 = 不启用控制器。",
        optional=True, toggle_label="启用控制器串口（不勾选 = 不启用）",
    ),
    FieldSpec(
        "controller_baud", "控制器波特率", "控制器与语音", "enum", "115200",
        "控制器固件（UART4）用 115200。", choices=_BAUDS,
    ),
    FieldSpec(
        "speech_dir", "离线语音目录", "控制器与语音", "text", "",
        "Linux 离线语音安装目录（scripts/setup_voice.sh）；不设置 = 用默认查找。",
        optional=True, toggle_label="指定离线语音目录（不勾选 = 不设置）",
    ),
    FieldSpec(
        "log_level", "日志等级", "日志", "enum", "info",
        "写进日志的最低等级。", choices=_LOG_LEVELS,
    ),
    FieldSpec(
        "log_destination", "日志文件", "日志", "text", "rm_terminal.log",
        "日志文件路径，重启会继续往后追加。",
    ),
)

FIELD_BY_KEY = {spec.key: spec for spec in FIELDS}
GROUPS = ("网络与图传", "席位与界面", "时间与提醒", "控制器与语音", "日志")


@dataclass
class LoadedConfig:
    path: Path
    lines: list[str]
    values: dict[str, str]
    present: dict[str, list[int]]


def normalize_value(spec: FieldSpec, raw: str) -> str:
    text = raw.strip()
    if not text:
        raise ValueError("不能为空")
    if spec.kind == "text":
        if "\n" in text or "\r" in text:
            raise ValueError("不能包含换行")
        return text
    if spec.kind == "bool":
        if text not in ("true", "false"):
            raise ValueError("只能填 true 或 false")
        return text
    if spec.kind == "int":
        if not _INT_RE.match(text):
            raise ValueError("必须填写整数")
        number = int(text)
        low = 1 if spec.min_value is None else spec.min_value
        high = INT_MAX if spec.max_value is None else spec.max_value
        if number < low or number > high:
            if high == INT_MAX:
                raise ValueError(f"必须是大于等于 {low} 的整数")
            raise ValueError(f"必须是 {low} 到 {high} 之间的整数")
        return str(number)
    if spec.kind == "enum":
        values = [value for value, _ in spec.choices]
        if text not in values:
            raise ValueError("可选值：" + "、".join(values))
        return text
    if spec.kind == "ipv4":
        parts = text.split(".")
        if len(parts) != 4:
            raise ValueError("必须是四段的 IPv4 地址，例如 10.27.0.6")
        for part in parts:
            if not (1 <= len(part) <= 3) or not all("0" <= char <= "9" for char in part):
                raise ValueError("必须是四段的 IPv4 地址，例如 10.27.0.6（每段 0–255）")
            if int(part) > 255:
                raise ValueError("必须是四段的 IPv4 地址，例如 10.27.0.6（每段 0–255）")
        return text
    raise ValueError(f"未知的字段类型 {spec.kind}")


def cross_field_error(values: dict[str, str]) -> str | None:
    try:
        udp_port = int(values["udp_port"])
        wall_port = int(values["video_wall_port"])
    except (KeyError, ValueError):
        return None
    for robot in (1, 3, 4):
        if wall_port + robot == udp_port:
            return (
                f"端口冲突：图传墙端口 video_wall_port={wall_port} + {robot} = {udp_port}，"
                f"和 udp_port 相同。请改其中一个。"
            )
    return None


def parse_config_text(text: str, path: Path | None = None) -> LoadedConfig:
    lines = text.splitlines()
    values = {spec.key: spec.default for spec in FIELDS}
    present: dict[str, list[int]] = {}
    for index, raw_line in enumerate(lines, start=1):
        line = raw_line.strip()
        if not line or line.startswith("#"):
            continue
        separator = line.find("=")
        if separator <= 0:
            raise ConfigError(f"第 {index} 行：格式应为 键=值")
        key = line[:separator].strip()
        raw_value = line[separator + 1:].strip()
        if not raw_value:
            raise ConfigError(f"第 {index} 行：{key} 的值不能为空")
        spec = FIELD_BY_KEY.get(key)
        if spec is None:
            raise ConfigError(f"第 {index} 行：不认识的配置项 {key}")
        try:
            values[key] = normalize_value(spec, raw_value)
        except ValueError as exc:
            raise ConfigError(
                f"第 {index} 行：{spec.label}（{key}）{exc}（当前值：{raw_value}）"
            ) from exc
        present.setdefault(key, []).append(index - 1)
    conflict = cross_field_error(values)
    if conflict:
        raise ConfigError(conflict)
    return LoadedConfig(
        path=Path(path) if path is not None else Path(""),
        lines=lines,
        values=values,
        present=present,
    )


def load_config_file(path: Path | str) -> LoadedConfig:
    path = Path(path)
    if not path.exists():
        return parse_config_text("", path)
    try:
        data = path.read_bytes()
    except OSError as exc:
        raise ConfigError(f"读不了配置文件 {path}：{exc}") from exc
    try:
        text = data.decode("utf-8")
    except UnicodeDecodeError as exc:
        raise ConfigError(f"配置文件 {path} 不是有效的 UTF-8 文本") from exc
    return parse_config_text(text, path)


def validate_form(values: dict[str, str], enabled: dict[str, bool]) -> list[str]:
    errors: list[str] = []
    normalized: dict[str, str] = {}
    for spec in FIELDS:
        if spec.optional and not enabled.get(spec.key, False):
            normalized[spec.key] = spec.default
            continue
        try:
            normalized[spec.key] = normalize_value(spec, values.get(spec.key, ""))
        except ValueError as exc:
            errors.append(f"{spec.label}（{spec.key}）：{exc}")
    if errors:
        return errors
    conflict = cross_field_error(normalized)
    if conflict:
        errors.append(conflict)
    return errors


def render_config(
    loaded: LoadedConfig,
    values: dict[str, str],
    enabled: dict[str, bool],
) -> str:
    lines = list(loaded.lines)
    deletions: set[int] = set()
    replacements: dict[int, str] = {}
    used_examples: set[int] = set()
    appends: list[str] = []
    for spec in FIELDS:
        key = spec.key
        active = loaded.present.get(key, [])
        if spec.optional and not enabled.get(key, False):
            deletions.update(active)
            continue
        normalized = normalize_value(spec, values.get(key, ""))
        if active:
            if normalized != loaded.values[key]:
                replacements[active[-1]] = f"{key}={normalized}"
        else:
            if not spec.optional and normalized == spec.default:
                continue
            example = None
            pattern = re.compile(rf"^\s*#\s*{re.escape(key)}\s*=.*$")
            for index, line in enumerate(lines):
                if index in deletions or index in replacements or index in used_examples:
                    continue
                if pattern.match(line):
                    example = index
                    break
            if example is not None:
                replacements[example] = f"{key}={normalized}"
                used_examples.add(example)
            else:
                appends.append(f"{key}={normalized}")
    output: list[str] = []
    for index, line in enumerate(lines):
        if index in deletions:
            continue
        output.append(replacements.get(index, line))
    output.extend(appends)
    if not output:
        return ""
    return "\n".join(output) + "\n"


def write_config_atomic(path: Path, text: str) -> None:
    path = Path(path)
    directory = path.parent if str(path.parent) else Path(".")
    fd, tmp_name = tempfile.mkstemp(
        prefix=f".{path.name}.", suffix=".tmp", dir=str(directory)
    )
    tmp = Path(tmp_name)
    try:
        with os.fdopen(fd, "w", encoding="utf-8", newline="\n") as handle:
            handle.write(text)
            handle.flush()
            os.fsync(handle.fileno())
        if path.exists():
            shutil.copymode(path, tmp)
        else:
            os.chmod(tmp, 0o644)
        os.replace(tmp, path)
    except BaseException:
        try:
            tmp.unlink()
        except OSError:
            pass
        raise
    try:
        dir_fd = os.open(directory, os.O_RDONLY)
        try:
            os.fsync(dir_fd)
        finally:
            os.close(dir_fd)
    except OSError:
        pass


def save_config(
    loaded: LoadedConfig,
    values: dict[str, str],
    enabled: dict[str, bool],
) -> LoadedConfig:
    try:
        text = render_config(loaded, values, enabled)
    except ValueError as exc:
        raise ConfigError(f"配置有错误，未写入：{exc}") from exc
    try:
        new_loaded = parse_config_text(text, loaded.path)
    except ConfigError as exc:
        raise ConfigError(f"生成的内容没有通过校验，未写入：{exc}") from exc
    expected: dict[str, str] = {}
    for spec in FIELDS:
        if spec.optional and not enabled.get(spec.key, False):
            expected[spec.key] = spec.default
        else:
            expected[spec.key] = normalize_value(spec, values.get(spec.key, ""))
    if new_loaded.values != expected:
        raise ConfigError("内部校验失败：生成的内容和表单不一致，未写入")
    write_config_atomic(loaded.path, text)
    return new_loaded
