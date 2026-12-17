"""假机械臂回环 TCP 模式自检：Windows 用它替代 pty。"""

from __future__ import annotations

import json
import socket
import time

from sim import arm_protocol as proto
from sim.fake_arm import FakeArm


def _recv_controller_frame(sock: socket.socket, parser: proto.FrameParser,
                           timeout: float = 2.0) -> bytes:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        sock.settimeout(max(0.01, deadline - time.monotonic()))
        try:
            chunk = sock.recv(4096)
        except socket.timeout:
            continue
        for cmd_id, data in parser.feed(chunk):
            if cmd_id == proto.CMD_CUSTOM_CONTROLLER:
                return data
    raise AssertionError("没收到 0x0302 控制器帧")


def _wait_feedback(arm: FakeArm, expected: int, timeout: float = 2.0) -> None:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        arm.tick()
        if arm.feedback_frames >= expected:
            return
        time.sleep(0.01)
    raise AssertionError(f"没收到机械臂回传，当前 feedback_frames={arm.feedback_frames}")


def main() -> int:
    arm = FakeArm("tcp://127.0.0.1:0")
    arm.joints_deg = [10.0, 20.0, 30.0, 0.0, 0.0, 90.0]
    arm.plug()
    assert arm.bound_port, "TCP 假机械臂没有监听端口"
    port = arm.bound_port

    sock = socket.create_connection(("127.0.0.1", port), timeout=2.0)
    parser = proto.FrameParser()
    for _ in range(100):
        arm.tick()
        try:
            payload = _recv_controller_frame(sock, parser, timeout=0.05)
            break
        except AssertionError:
            continue
    else:
        raise AssertionError("连上后一直没收到 0x0302 帧")
    assert len(payload) == proto.DATA_BYTES, f"控制器帧数据长度 {len(payload)}"
    joints = proto.decode_joints_deg(payload)
    assert all(abs(a - b) < 1e-3 for a, b in zip(joints, arm.joints_deg)), joints

    # 坏帧：翻转一位后终端协议解析器应丢弃而不是解析成功。
    bad_parser = proto.FrameParser()
    arm.bad_pending = 1
    arm.tick()
    chunk = sock.recv(4096)
    frames = bad_parser.feed(chunk)
    assert not frames and bad_parser.bad_frames >= 1, (frames, bad_parser.bad_frames)

    # 终端 -> 假机械臂 0x0309 反馈，解析后通过 MQTT 上报。
    feedback = proto.encode_frame(
        proto.CMD_ARM_FEEDBACK,
        proto.feedback_payload([1.0, 2.0, 3.0, 4.0, 5.0, 6.0], proto.FOLLOW_FLAG), 7)
    sock.sendall(feedback)
    _wait_feedback(arm, 1)
    assert arm.feedback_flag == proto.FOLLOW_FLAG, arm.feedback_flag
    assert all(abs(a - b) < 1e-3 for a, b in
               zip(arm.feedback_deg, [1.0, 2.0, 3.0, 4.0, 5.0, 6.0])), arm.feedback_deg
    report = json.loads(arm.feedback_report())
    assert report["frames"] == 1
    assert report["flag"] == proto.FOLLOW_FLAG
    assert report["joints_deg"] == [1.0, 2.0, 3.0, 4.0, 5.0, 6.0]

    # 拔线应断开已连接的终端；重新插上能接受新连接并继续发帧。
    arm.unplug()
    assert arm.bound_port is None
    sock.settimeout(1.0)
    deadline = time.monotonic() + 1.0
    closed = False
    while time.monotonic() < deadline:
        try:
            if sock.recv(4096) == b"":
                closed = True
                break
        except (ConnectionResetError, ConnectionAbortedError):
            closed = True
            break
        except socket.timeout:
            break
    assert closed, "拔线后终端连接没有断开"
    sock.close()

    arm.plug()
    assert arm.bound_port, "重新插上后没有监听"
    sock2 = socket.create_connection(("127.0.0.1", arm.bound_port), timeout=2.0)
    parser2 = proto.FrameParser()
    arm.tick()
    arm.tick()
    _recv_controller_frame(sock2, parser2)
    sock2.close()
    arm.unplug()
    print("test_fake_arm_tcp: ok")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
