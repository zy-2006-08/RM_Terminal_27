"""假机械臂：按控制器固件的格式每秒发 25 帧 0x0302，同时收终端转来的
0x0309（车的机械臂回传），收到的内容发到 sim/Arm/feedback。

路径是串口符号链接时用 pty（macOS/Linux，和接了一根真的 USB 串口线一样）；
路径是 tcp://host:port 时监听回环 TCP（Windows 没有 pty，也不需要虚拟串口驱动）。
终端配置项 controller_serial 填同一个路径。

    .venv/bin/python -m sim.fake_arm                        # 链接到 /tmp/rm_terminal_arm
    .venv/bin/python -m sim.fake_arm --path /tmp/arm --no-mqtt
    python -m sim.fake_arm --path tcp://127.0.0.1:3402      # Windows 默认

控制面板（或 sim/links.py）通过 sim/Arm/* 控制它：
    sim/Arm/plugged  1 / 0   插回 / 拔线。拔线 = 关掉 pty / 监听端口，终端那边读到
                             设备错误或连接断开，和真的拔 USB 一样
    sim/Arm/joints   JSON    6 个关节角（度）
    sim/Arm/bad      任意    发一帧数据段被翻转一位的坏帧
"""

from __future__ import annotations

import argparse
import json
import os
import signal
import socket
import sys
import threading
import time
from pathlib import Path
from urllib.parse import urlsplit

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from sim.arm_protocol import (CMD_ARM_FEEDBACK, CMD_CUSTOM_CONTROLLER, FEEDBACK_BYTES,
                              FrameParser, decode_feedback, encode_frame, joints_payload)
from sim.constants import (ARM_SERIAL_PATH, ARM_TCP_PORT, MQTT_PORT, SERVER_HOST,
                           T_SIM_ARM_BAD, T_SIM_ARM_FEEDBACK, T_SIM_ARM_JOINTS,
                           T_SIM_ARM_PLUGGED)

if os.name != "nt":
    import fcntl
    import tty


class FakeArm:
    def __init__(self, path: str) -> None:
        self.path = path
        self.tcp = path.startswith("tcp://")
        self.listener: socket.socket | None = None
        self.client: socket.socket | None = None
        self.bound_port: int | None = None
        if self.tcp:
            url = urlsplit(path)
            self.tcp_host = url.hostname or SERVER_HOST
            self.tcp_port = url.port if url.port is not None else ARM_TCP_PORT
        self.lock = threading.Lock()
        self.joints_deg = [0.0] * 6
        self.bad_pending = 0
        self.master: int | None = None
        self.slave: int | None = None
        self.seq = 0
        self.sent = 0
        self.parser = FrameParser()
        self.feedback_frames = 0
        self.feedback_deg: list[float] | None = None
        self.feedback_flag: int | None = None

    def plug(self) -> None:
        if self.tcp:
            with self.lock:
                if self.listener is not None:
                    return
                server = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
                if os.name != "nt":
                    server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
                try:
                    server.bind((self.tcp_host, self.tcp_port))
                    server.listen(1)
                    server.setblocking(False)
                except OSError as exc:
                    server.close()
                    print(f"[fake_arm] 监听 {self.path} 失败：{exc}", flush=True)
                    return
                self.listener = server
                self.bound_port = server.getsockname()[1]
                self.client = None
            print(f"[fake_arm] 插上 {self.path} -> 监听 {self.tcp_host}:{self.bound_port}", flush=True)
            return
        with self.lock:
            if self.master is not None:
                return
            master, slave = os.openpty()
            tty.setraw(slave)
            # 终端没在读的时候 pty 缓冲会写满；阻塞写会把这个进程卡死，所以写满就丢帧。
            flags = fcntl.fcntl(master, fcntl.F_GETFL)
            fcntl.fcntl(master, fcntl.F_SETFL, flags | os.O_NONBLOCK)
            if os.path.islink(self.path) or os.path.exists(self.path):
                os.remove(self.path)
            os.symlink(os.ttyname(slave), self.path)
            self.master, self.slave = master, slave
        print(f"[fake_arm] 插上 {self.path} -> {os.ttyname(slave)}", flush=True)

    def unplug(self) -> None:
        if self.tcp:
            with self.lock:
                had = self.listener is not None or self.client is not None
                for sock in (self.client, self.listener):
                    if sock is not None:
                        try:
                            sock.close()
                        except OSError:
                            pass
                self.client = self.listener = None
                self.bound_port = None
            if had:
                print("[fake_arm] 拔线", flush=True)
            return
        with self.lock:
            if self.master is None:
                return
            os.close(self.master)
            os.close(self.slave)
            self.master = self.slave = None
            if os.path.islink(self.path):
                os.remove(self.path)
        print("[fake_arm] 拔线", flush=True)

    def _next_frame(self) -> bytes:
        frame = bytearray(encode_frame(CMD_CUSTOM_CONTROLLER, joints_payload(self.joints_deg),
                                       self.seq))
        self.seq = (self.seq + 1) & 0xFF
        if self.bad_pending:
            self.bad_pending -= 1
            frame[20] ^= 0x40
        return bytes(frame)

    def tick(self) -> None:
        with self.lock:
            if self.tcp:
                self._tcp_tick()
                return
            if self.master is None:
                return
            try:
                os.write(self.master, self._next_frame())
                self.sent += 1
            except (BlockingIOError, OSError):
                pass
            self._read_feedback()

    def _consume_feedback(self, chunk: bytes) -> None:
        for cmd_id, data in self.parser.feed(chunk):
            if cmd_id == CMD_ARM_FEEDBACK and len(data) >= FEEDBACK_BYTES:
                self.feedback_deg, self.feedback_flag = decode_feedback(data)
                self.feedback_frames += 1

    def _read_feedback(self) -> None:
        while True:
            try:
                chunk = os.read(self.master, 4096)
            except (BlockingIOError, OSError):
                return
            if not chunk:
                return
            self._consume_feedback(chunk)

    def _drop_client(self) -> None:
        if self.client is None:
            return
        try:
            self.client.close()
        except OSError:
            pass
        self.client = None
        print("[fake_arm] 终端断开", flush=True)

    def _read_feedback_tcp(self) -> None:
        if self.client is None:
            return
        while True:
            try:
                chunk = self.client.recv(4096)
            except BlockingIOError:
                return
            except OSError:
                self._drop_client()
                return
            if not chunk:
                self._drop_client()
                return
            self._consume_feedback(chunk)

    def _tcp_tick(self) -> None:
        self._read_feedback_tcp()
        if self.client is None and self.listener is not None:
            conn = None
            addr = ("", 0)
            try:
                conn, addr = self.listener.accept()
            except (BlockingIOError, OSError):
                pass
            if conn is not None:
                conn.setblocking(False)
                self.client = conn
                print(f"[fake_arm] 终端已连接 {addr[0]}:{addr[1]}", flush=True)
        if self.client is None:
            return
        try:
            self.client.sendall(self._next_frame())
            self.sent += 1
        except BlockingIOError:
            return
        except OSError:
            self._drop_client()
            return
        self._read_feedback_tcp()

    def feedback_report(self) -> bytes:
        with self.lock:
            return json.dumps({
                "frames": self.feedback_frames,
                "bad_frames": self.parser.bad_frames,
                "flag": self.feedback_flag,
                "joints_deg": None if self.feedback_deg is None
                else [round(value, 1) for value in self.feedback_deg],
            }).encode()


def control(arm: FakeArm) -> None:
    import paho.mqtt.client as mqtt

    def on_connect(client, _userdata, _flags, _reason, _properties=None):
        client.subscribe([(T_SIM_ARM_PLUGGED, 0), (T_SIM_ARM_JOINTS, 0), (T_SIM_ARM_BAD, 0)])

    def on_message(_client, _userdata, message):
        if message.topic == T_SIM_ARM_PLUGGED:
            (arm.plug if message.payload != b"0" else arm.unplug)()
        elif message.topic == T_SIM_ARM_JOINTS:
            try:
                values = [float(value) for value in json.loads(message.payload)][:6]
            except (ValueError, TypeError):
                return
            with arm.lock:
                arm.joints_deg = values + [0.0] * (6 - len(values))
        elif message.topic == T_SIM_ARM_BAD:
            with arm.lock:
                arm.bad_pending += 1
            print("[fake_arm] 发一帧坏帧", flush=True)

    client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id="sim-fake-arm")
    client.on_connect = on_connect
    client.on_message = on_message
    while True:
        try:
            client.connect(SERVER_HOST, MQTT_PORT, keepalive=5)
            break
        except OSError:
            time.sleep(0.5)
    client.loop_start()
    while True:
        client.publish(T_SIM_ARM_FEEDBACK, arm.feedback_report())
        time.sleep(0.5)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--path", default=ARM_SERIAL_PATH)
    parser.add_argument("--hz", type=float, default=25.0, help="固件是 25Hz")
    parser.add_argument("--no-mqtt", action="store_true", help="不接控制面板，只按固定姿态发")
    args = parser.parse_args()

    # run.sh 用 SIGTERM 收尾。Python 默认直接退出、不走 finally,符号链接就会留下来指向
    # 一个之后可能分给别的终端会话的 /dev/pts/N —— 下次终端打开它会读走别人的键盘输入。
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(0))

    arm = FakeArm(args.path)
    arm.plug()
    if not args.no_mqtt:
        threading.Thread(target=control, args=(arm,), daemon=True).start()

    interval = 1.0 / args.hz
    due = time.monotonic()
    last_report = due
    try:
        while True:
            arm.tick()
            due += interval
            now = time.monotonic()
            if now - last_report >= 5:
                print(f"[fake_arm] 已发 {arm.sent} 帧，收到车的回传 {arm.feedback_frames} 帧", flush=True)
                last_report = now
            time.sleep(max(0.0, due - now))
    except KeyboardInterrupt:
        pass
    finally:
        arm.unplug()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
