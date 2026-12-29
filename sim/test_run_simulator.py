"""sim/run_simulator.py 纯函数自检（不启动服务）。"""

from __future__ import annotations

import argparse
import io
import os
import socket
import sys

from sim import run_simulator as rs
from sim.video_sender import split_access_units


def check(condition: bool, label: str) -> None:
    if not condition:
        raise AssertionError(label)


def test_seats() -> None:
    for seat in (1, 3, 4, 6, 101, 103, 104, 106):
        check(rs.validate_seat(seat) == seat, f"valid seat {seat}")
        check(rs.validate_seat(str(seat)) == seat, f"valid string seat {seat}")
    for bad in (0, 2, 7, 107, "x", ""):
        try:
            rs.validate_seat(bad)
        except ValueError:
            pass
        else:
            raise AssertionError(f"invalid seat accepted: {bad!r}")
    check(rs.choose_seat("6") == 6, "cli seat wins")
    check(rs.choose_seat(None, {"RM_SELF_ID": "101"}) == 101, "env seat used")

    class Tty(io.StringIO):
        def isatty(self) -> bool:
            return True

    old_stdin = sys.stdin
    sys.stdin = Tty("9\n4\n")
    try:
        check(rs.choose_seat(None, {}) == 6, "interactive menu maps 4 -> seat 6")
    finally:
        sys.stdin = old_stdin


def test_conf() -> None:
    source = (
        "# comment\n"
        "mqtt_host=192.168.12.1\n"
        "mqtt_port=3333\n"
        "log_level=info\n"
        "controller_serial=auto\n"
        "video_relay_host=10.27.0.6\n"
        "display_fullscreen=1\n"
        "display_screen=HDMI-1\n"
        "video_wall_port = 3500\n"
        "udp_port=3334\n"
    )
    conf = rs.build_sim_conf(source, "tcp://127.0.0.1:3402")
    active = dict(line.split("=", 1) for line in conf.splitlines() if line and not line.startswith("#"))
    check(active["mqtt_host"] == "127.0.0.1", "loopback mqtt host")
    check(active["mqtt_port"] == "3335", "proxy mqtt port")
    check(active["controller_serial"] == "tcp://127.0.0.1:3402", "tcp arm path")
    check(active["log_level"] == "info" and active["udp_port"] == "3334", "other keys preserved")
    for key in ("video_relay_host", "display_fullscreen", "display_screen"):
        check(key not in active, f"{key} stripped")
    check(rs.read_conf_value(source, "video_wall_port") == "3500", "read video_wall_port")

    check(rs.video_ports(3, source) == [(3334, 0)], "normal seat uses single 3334 feed")
    check(rs.video_ports(6, source) == [(3501, 0), (3503, 133), (3504, 266)], "commander has 3 feeds")
    check(rs.video_ports(106, "") == [(3341, 0), (3343, 133), (3344, 266)], "default wall ports")
    check(rs.video_ports(6, "video_wall_port=oops\n") ==
          [(3341, 0), (3343, 133), (3344, 266)], "bad wall port falls back")


def test_logs_dir() -> None:
    old = os.environ.get("RM_SIM_LOGS")
    os.environ["RM_SIM_LOGS"] = "/tmp/rm_sim_test_logs"
    try:
        check(rs.default_logs_dir() == rs.Path("/tmp/rm_sim_test_logs"), "RM_SIM_LOGS override")
    finally:
        if old is None:
            os.environ.pop("RM_SIM_LOGS", None)
        else:
            os.environ["RM_SIM_LOGS"] = old


def test_camera_frames() -> None:
    start = b"\x00\x00\x00\x01"
    headers = start + b"\x40\x01\xaa" + start + b"\x4e\x01\xbb"
    key = start + b"\x28\x01\xcc"
    delta = start + b"\x02\x01\xdd"
    check(split_access_units(headers + key + delta) == [headers + key, delta], "headers must not consume a frame")
    check(not split_access_units(headers), "headers alone are not a picture")


def test_camera_demo_rejects_invalid_input() -> None:
    for seat, path, reason in [(6, rs.ROOT / "sim/assets/sim_feed.h265", "重装席位"),
                               (1, rs.ROOT / "missing-camera.h265", "不存在或为空")]:
        try:
            rs.run(argparse.Namespace(seat=seat, camera_demo=path))
        except ValueError as exc:
            check(reason in str(exc), f"camera demo: {exc}")
        else:
            raise AssertionError("invalid camera demo started")


def test_busy_ports() -> None:
    tcp = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    tcp.bind(("127.0.0.1", 0))
    tcp.listen(1)
    tcp_port = tcp.getsockname()[1]
    udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    udp.bind(("127.0.0.1", 0))
    udp_port = udp.getsockname()[1]
    try:
        busy = rs.busy_ports([tcp_port], [udp_port])
        check(f"TCP {tcp_port}" in busy, "busy tcp detected")
        check(f"UDP {udp_port}" in busy, "busy udp detected")
    finally:
        tcp.close()
        udp.close()


def main() -> int:
    test_seats()
    test_conf()
    test_logs_dir()
    test_camera_frames()
    test_camera_demo_rejects_invalid_input()
    test_busy_ports()
    print("test_run_simulator: ok")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
