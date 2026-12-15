#!/usr/bin/env python3
"""配置模型检查（不依赖 pytest / Tk）：

    .venv/bin/python scripts/test_config_editor.py
"""

from __future__ import annotations

import os
import stat
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import config_model as model

SAMPLE = Path(__file__).resolve().parent.parent / "rm_terminal.conf.sample"


def defaults_values() -> dict[str, str]:
    return {spec.key: spec.default for spec in model.FIELDS}


def defaults_enabled() -> dict[str, bool]:
    return {spec.key: not spec.optional for spec in model.FIELDS}


def expect_error(text: str, fragment: str) -> None:
    try:
        model.parse_config_text(text)
    except model.ConfigError as exc:
        assert fragment in str(exc), (fragment, str(exc))
    else:
        raise AssertionError(f"应当报错：{fragment}")


def test_preserve_comments() -> None:
    sample_text = SAMPLE.read_text(encoding="utf-8")
    loaded = model.parse_config_text(sample_text, SAMPLE)
    assert loaded.values["mqtt_host"] == "127.0.0.1"
    assert loaded.values["video_hwaccel"] == "none"
    assert not loaded.present.get("video_relay_host")

    # 不改任何项：文件逐字节不变。
    assert model.render_config(loaded, loaded.values, defaults_enabled()) == sample_text

    # 改已有键：只改那一行，注释和顺序保留。
    values = dict(loaded.values)
    values["mqtt_host"] = "192.168.12.1"
    changed = model.render_config(loaded, values, defaults_enabled())
    assert "mqtt_host=192.168.12.1\n" in changed
    assert "mqtt_host=127.0.0.1\n" not in changed
    assert "# MQTT broker 端口。" in changed
    assert changed.index("mqtt_host=192.168.12.1") < changed.index("mqtt_port=3333")


def test_optional_fields() -> None:
    sample_text = SAMPLE.read_text(encoding="utf-8")
    loaded = model.parse_config_text(sample_text, SAMPLE)
    values = dict(loaded.values)
    enabled = defaults_enabled()
    enabled["video_relay_host"] = True
    values["video_relay_host"] = "10.27.0.6"
    enabled["self_robot_id"] = True
    values["self_robot_id"] = "104"
    text = model.render_config(loaded, values, enabled)
    assert "\nvideo_relay_host=10.27.0.6\n" in text
    assert "#video_relay_host=" not in text
    assert "\nself_robot_id=104\n" in text
    assert "#self_robot_id=" not in text

    # 样例里 display_screen 也有注释示例：替换示例行。
    values2 = defaults_values()
    enabled2 = defaults_enabled()
    enabled2["display_screen"] = True
    values2["display_screen"] = "HDMI-2"
    replaced = model.render_config(loaded, values2, enabled2)
    assert "\ndisplay_screen=HDMI-2\n" in replaced
    assert "#display_screen=HDMI-1" not in replaced
    assert model.parse_config_text(replaced).values["display_screen"] == "HDMI-2"

    # 没有注释示例时追加到末尾。
    bare = model.parse_config_text("mqtt_host=127.0.0.1\n")
    values3 = defaults_values()
    enabled3 = defaults_enabled()
    enabled3["display_screen"] = True
    values3["display_screen"] = "HDMI-1"
    appended = model.render_config(bare, values3, enabled3)
    assert appended == "mqtt_host=127.0.0.1\ndisplay_screen=HDMI-1\n", appended

    # 停用选填项：删除有效行。
    real_text = (
        "# 队内配置\n"
        "mqtt_host=192.168.12.1\n"
        "controller_serial=auto\n"
        "video_relay_host=10.27.0.6\n"
        "display_fullscreen=false\n"
    )
    real = model.parse_config_text(real_text)
    assert real.present["controller_serial"] == [2]
    real_values = dict(real.values)
    real_enabled = defaults_enabled()
    real_enabled["video_relay_host"] = True
    removed = model.render_config(real, real_values, real_enabled)
    assert removed == (
        "# 队内配置\n"
        "mqtt_host=192.168.12.1\n"
        "video_relay_host=10.27.0.6\n"
        "display_fullscreen=false\n"
    )

    # 缺省项未修改不写入；改了才追加。
    minimal = model.parse_config_text("mqtt_host=192.168.12.1\n")
    default_values = dict(minimal.values)
    assert model.render_config(minimal, default_values, defaults_enabled()) == "mqtt_host=192.168.12.1\n"
    default_values["log_level"] = "warning"
    grown = model.render_config(minimal, default_values, defaults_enabled())
    assert grown == "mqtt_host=192.168.12.1\nlog_level=warning\n"


def test_validation() -> None:
    assert model.normalize_value(model.FIELD_BY_KEY["mqtt_port"], " 65535 ") == "65535"
    assert model.normalize_value(model.FIELD_BY_KEY["mqtt_port"], "03333") == "3333"
    assert model.normalize_value(model.FIELD_BY_KEY["blind_stale_fallback_ms"], "0") == "0"
    assert model.normalize_value(model.FIELD_BY_KEY["video_wall_port"], "65531") == "65531"
    assert model.normalize_value(model.FIELD_BY_KEY["video_relay_host"], "010.027.000.006") == "010.027.000.006"

    bad_cases = [
        ("mqtt_port", "0"),
        ("mqtt_port", "-1"),
        ("mqtt_port", "abc"),
        ("mqtt_port", "65536"),
        ("mqtt_port", "1.5"),
        ("udp_port", "70000"),
        ("blind_stale_fallback_ms", "-1"),
        ("video_wall_port", "65532"),
        ("video_hwaccel", "cuda"),
        ("log_level", "trace"),
        ("controller_baud", "1234"),
        ("self_robot_id", "2"),
        ("video_relay_host", "10.27.0"),
        ("video_relay_host", "10.27.0.256"),
        ("video_relay_host", "10.27.0.0006"),
        ("video_relay_host", "10.27.a.6"),
        ("video_relay_host", "10.27.0.6.7"),
        ("mqtt_host", "   "),
        ("display_fullscreen", "yes"),
    ]
    for key, value in bad_cases:
        try:
            model.normalize_value(model.FIELD_BY_KEY[key], value)
        except ValueError:
            pass
        else:
            raise AssertionError(f"{key}={value!r} 应被拒绝")

    # 跨项：默认 udp_port=3334，video_wall_port=3333 冲突（+1）。
    values = defaults_values()
    enabled = defaults_enabled()
    values["video_wall_port"] = "3333"
    errors = model.validate_form(values, enabled)
    assert len(errors) == 1 and "udp_port" in errors[0], errors
    for wall in (3333, 3331, 3330):
        values = defaults_values()
        values["video_wall_port"] = str(wall)
        assert len(model.validate_form(values, enabled)) == 1
    values = defaults_values()
    values["video_wall_port"] = "3340"
    values["udp_port"] = "3340"
    assert model.validate_form(values, enabled) == []

    # 多个字段错误一次列全。
    values = defaults_values()
    values["mqtt_port"] = "x"
    values["log_level"] = "nope"
    errors = model.validate_form(values, enabled)
    assert len(errors) == 2 and any("mqtt_port" in e for e in errors) and any("log_level" in e for e in errors)


def test_parse_errors() -> None:
    expect_error("mqtt_host=1\nwat=2\n", "不认识的配置项 wat")
    expect_error("mqtt_host\n", "格式应为 键=值")
    expect_error("mqtt_host=\n", "不能为空")
    expect_error("mqtt_port=0\n", "第 1 行")
    expect_error("mqtt_port=1\nvideo_wall_port=3333\n", "端口冲突")
    expect_error("self_robot_id=2\n", "可选值")
    assert model.parse_config_text("").values["udp_port"] == "3334"
    assert model.parse_config_text("# 注释\n\n  mqtt_host = 10.0.0.1  \n").values["mqtt_host"] == "10.0.0.1"


def test_file_roundtrip() -> None:
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "rm_terminal.conf"
        original = (
            "# 保留我\r\n"
            "mqtt_host=192.168.12.1\r\n"
            "mqtt_port=3333\r\n"
            "video_hwaccel=auto\r\n"
            "controller_serial=auto\r\n"
            "video_relay_host=10.27.0.6\r\n"
        )
        path.write_text(original, encoding="utf-8", newline="")
        os.chmod(path, 0o640)
        loaded = model.load_config_file(path)
        assert loaded.values["video_hwaccel"] == "auto"
        values, enabled = dict(loaded.values), defaults_enabled()
        enabled["video_relay_host"] = True
        values["log_level"] = "warning"
        enabled["controller_serial"] = False  # 停用控制器
        new_loaded = model.save_config(loaded, values, enabled)
        saved = path.read_text(encoding="utf-8")
        assert "# 保留我\n" in saved
        assert "mqtt_host=192.168.12.1\n" in saved
        assert "log_level=warning\n" in saved
        assert "controller_serial" not in saved
        assert "video_relay_host=10.27.0.6\n" in saved
        assert stat.S_IMODE(path.stat().st_mode) == 0o640
        assert new_loaded.values["log_level"] == "warning"
        assert not new_loaded.present.get("controller_serial")
        assert [p.name for p in Path(tmp).iterdir()] == ["rm_terminal.conf"]

        # 缺失文件用默认值，保存后生成合法文件。
        missing = Path(tmp) / "sub" / "rm_terminal.conf"
        missing.parent.mkdir()
        empty = model.load_config_file(missing)
        assert empty.values == defaults_values()
        v, e = dict(empty.values), defaults_enabled()
        v["mqtt_host"] = "192.168.12.1"
        model.save_config(empty, v, e)
        assert missing.read_text(encoding="utf-8") == "mqtt_host=192.168.12.1\n"

        # 原子保存失败时不留临时文件、不改原文件。
        broken = Path(tmp) / "rm_terminal.conf"
        before = broken.read_text(encoding="utf-8")
        dir_path = Path(tmp) / "not_a_dir"
        dir_path.write_text("x")
        loaded2 = model.load_config_file(broken)
        loaded2.path = dir_path / "rm_terminal.conf"
        try:
            model.save_config(loaded2, loaded2.values, defaults_enabled())
        except OSError:
            pass
        else:
            raise AssertionError("写不进去应该抛 OSError")
        assert broken.read_text(encoding="utf-8") == before


def main() -> None:
    test_preserve_comments()
    test_optional_fields()
    test_validation()
    test_parse_errors()
    test_file_roundtrip()
    print("config editor model: all checks passed")


if __name__ == "__main__":
    main()
