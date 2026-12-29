"""离线分包测试；带样片路径运行时另检查前 8 秒实收码流的解码。"""

import math
import struct
import subprocess
import sys
import threading
import time
from itertools import islice
from pathlib import Path

from sim.arm_protocol import feedback_payload
from sim.camera_d import LINKS, MODES, DelayedLink, encode, loss_mask, packets, split_frames
from sim.match_server import camera_d_block


def receive(frames, mode, ticks):
    joints = [1, 2, 3, 4, 5, 6]
    arm = feedback_payload(joints, 2)
    radar = bytes(range(81))
    received = []
    data = bytearray()
    for tick, raw in enumerate(islice(packets(frames, mode), ticks)):
        block = camera_d_block(raw, joints, 2, radar)
        assert len(block) == 300 and math.isnan(struct.unpack_from("<f", block)[0])
        magic, seq, index, size = struct.unpack_from(">4sBBH", block)
        flags = 3 if tick % 10 == 0 else int(tick % 5 == 0)
        assert magic == bytes([0x44 | flags, ord(mode[1]), 0xc0, 0x7f])
        extra = (arm if flags & 1 else b"") + (radar if flags & 2 else b"")
        assert raw[8:8 + len(extra)] == bytes(len(extra))
        assert block[8:8 + len(extra)] == extra
        part = block[8 + len(extra):]
        if not size:
            assert not data and not any(part)
            continue
        if not data:
            first = tick
            length = size
        assert seq == len(received) % 256 and index == tick - first and size == length
        data.extend(part)
        if len(data) >= size:
            assert not any(data[size:])
            received.append((first, tick + 1, bytes(data[:size])))
            data.clear()
    return received


def test_packets():
    frames = [b"a" * 187, b"b", b"c" * 16384]
    assert receive(frames, "D1", 62) == [(0, 2, frames[0]), (2, 61, frames[2]), (61, 62, frames[0])]
    for mode in ("D2", "D3", "D5"):
        result = receive(frames[:2], mode, 1000)
        assert len(result) > 256
        for i, (first, _, frame) in enumerate(result):
            assert frame == frames[i % 2] and first >= i * 50 / MODES[mode][2]


def test_loss_mask():
    assert LINKS == {"ideal": (0, 0), "normal": (130, 1), "poor": (200, 3), "extreme": (250, 5)}
    previous = set()
    for _, percent in LINKS.values():
        mask = list(islice(loss_mask(percent), 800))
        assert mask == list(islice(loss_mask(percent), 800))
        assert sum(mask[:400]) == sum(mask[400:]) == percent * 4
        assert not percent or mask[:400] != mask[400:]
        lost = {i for i, drop in enumerate(mask) if drop}
        assert previous <= lost
        previous = lost
        print(f"loss {percent}%: {sum(mask[:400])}, {sum(mask[400:])} per 400")


def test_delayed_link():
    stop = threading.Event()
    done = threading.Event()
    received = []

    def publish(block):
        received.append((time.monotonic(), block))
        if len(received) == 11:
            done.set()

    link = DelayedLink("extreme", publish, stop)
    worker = threading.Thread(target=link.run, daemon=True)
    worker.start()
    try:
        sent = []
        for tick, packet in enumerate(islice(packets([b"x" * 400], "D5"), 12)):
            block = camera_d_block(packet, [tick] * 6, 1, bytes(range(81)))
            sent.append((time.monotonic(), block))
            link.send(block)
        assert not received and done.wait(2)
        del sent[6]  # 2027 种子的首个丢包；其后仍按原 tick 发送。
        assert [b for _, b in received] == [b for _, b in sent]
        delays = [(r - s) * 1000 for (r, _), (s, _) in zip(received, sent)]
        assert min(delays) >= 250
        print(f"extreme: FIFO 11/12, min/max={min(delays):.2f}/{max(delays):.2f} ms")
        link.send(sent[0][1])
    finally:
        stop.set()
        worker.join(1)
    assert not worker.is_alive() and len(received) == 11


def check_clip(clip):
    for mode, (width, height, fps) in MODES.items():
        frames = encode(clip, mode)
        assert len(frames) == 8 * fps and split_frames(b"".join(frames), mode) == frames
        received = receive(frames, mode, 400)
        delays = []
        for i, (first, end, frame) in enumerate(received):
            source = first if mode == "D1" else i
            assert first >= source * 50 / fps and frame == frames[source]
            delays.append((end - source * 50 / fps) * 20)
        if mode != "D1":
            assert len(received) == len(frames)
        codec = "mjpeg" if mode == "D1" else "hevc"
        stream = b"".join(frame for _, _, frame in received)
        decoded = subprocess.check_output(["ffmpeg", "-v", "error", "-xerror", "-f", codec, "-i", "-",
                                           "-pix_fmt", "yuv420p", "-f", "rawvideo", "-"], input=stream)
        assert len(decoded) == width * height * 3 // 2 * len(received)
        print(f"{mode}: decoded={len(received)}, bytes={len(stream)}, "
              f"mean/max ms={sum(delays)/len(delays):.1f}/{max(delays):.1f}")


if __name__ == "__main__":
    test_packets()
    test_loss_mask()
    test_delayed_link()
    if len(sys.argv) > 1:
        check_clip(Path(sys.argv[1]))
    print("test_camera_d: OK")
