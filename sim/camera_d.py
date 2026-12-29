"""本地 D 试播：离线编码，按 50 Hz 分片。"""

import os
import queue
import random
import re
import struct
import subprocess
import sys
import time
from pathlib import Path


MODES = {"D1": (256, 192, 50), "D2": (320, 240, 15), "D3": (480, 360, 20), "D5": (640, 480, 20)}
MAX_FRAME = 16384
LINKS = {"ideal": (0, 0), "normal": (130, 1), "poor": (200, 3), "extreme": (250, 5)}


def link_name() -> str:
    name = os.environ.get("RM_CAMERA_LINK", "ideal")
    if name not in LINKS:
        raise ValueError(f"RM_CAMERA_LINK={name!r} 无效，请选择 {'|'.join(LINKS)}")
    return name


def loss_mask(percent: int):
    rng = random.Random(2027)
    while True:
        lost = set(rng.sample(range(400), 20)[:percent * 4])
        for tick in range(400):
            yield tick in lost


class DelayedLink:
    def __init__(self, name, publish, stop):
        delay_ms, percent = LINKS[name]
        self.delay = delay_ms / 1000
        self.loss = loss_mask(percent)
        self.publish = publish
        self.stop = stop
        # 250 ms × 50 Hz 最多 13 包在途，额外留出调度余量。
        self.pending = queue.Queue(maxsize=32)

    def send(self, block: bytes) -> None:
        if self.stop.is_set() or next(self.loss):
            return
        try:
            self.pending.put_nowait((time.monotonic() + self.delay, block))
        except queue.Full:
            print("[server] 0x0310 延迟队列已满，丢弃当前包", file=sys.stderr)

    def run(self) -> None:
        while not self.stop.is_set():
            try:
                due, block = self.pending.get(timeout=0.05)
            except queue.Empty:
                continue
            while (remaining := due - time.monotonic()) > 0:
                if self.stop.wait(remaining * 0.8 if remaining > 0.001 else remaining):
                    return
            if not self.stop.is_set():
                self.publish(block)


def split_frames(data: bytes, mode: str) -> list[bytes]:
    if mode == "D1":
        frames = [part + b"\xff\xd9" for part in data.split(b"\xff\xd9")[:-1]]
    else:
        # x265 aud=1：每个 AU 从 AUD 开始，VPS/SPS/PPS 随 IDR 一起发送。
        frames = re.split(rb"(?=\x00\x00\x00\x01\x46\x01)", data)[1:]
    if not frames or sum(map(len, frames)) != len(data):
        raise ValueError(f"{mode} 试播码流为空或分帧失败")
    return frames


def _slots(tick):
    flags = int(tick % 5 == 0) | (2 if tick % 10 == 0 else 0)
    return flags, (25 if flags & 1 else 0) + (81 if flags & 2 else 0)


def _schedule(frames, mode, start):
    fps = MODES[mode][2]
    tick = start
    index = 0
    while index < len(frames):
        due = start + (index * 50 + fps - 1) // fps
        tick = max(tick, due)
        remaining = len(frames[index])
        first = tick
        while remaining > 0:
            remaining -= 292 - _slots(tick)[1]
            tick += 1
        yield frames[index], first, tick, due
        index = tick - start if mode == "D1" else index + 1


def encode(clip: Path, mode: str) -> list[bytes]:
    w, h, fps = MODES[mode]
    vf = (f"fps={fps},scale={w}:{h}:force_original_aspect_ratio=decrease:force_divisible_by=2,"
          f"pad={w}:{h}:(ow-iw)/2:(oh-ih)/2,setsar=1")
    cmd = ["ffmpeg", "-nostdin", "-v", "error", "-i", str(clip.resolve()), "-t", "30",
           "-map", "0:v:0", "-an", "-vf", vf]
    if mode == "D1":
        data = subprocess.check_output(cmd + ["-q:v", "18", "-pix_fmt", "yuvj420p", "-f", "mjpeg", "-"])
        frames = split_frames(data, mode)
        if max(map(len, frames)) > MAX_FRAME:
            raise ValueError("D1 JPEG 超过 16384 字节")
        return frames

    # 用实际片尾填充、遥测占位和逐帧到期时间试排，限制关键帧造成的排队。
    rates = (80, 68, 56, 44, 32)
    if mode == "D5":
        rates = (90, 88, 86, 84, 82) + rates
    for rate in rates:
        params = (f"aud=1:repeat-headers=1:open-gop=0:keyint={fps}:scenecut=0:bframes=0:"
                  f"vbv-maxrate={rate}:vbv-bufsize={rate // 5}:info=0:log-level=error")
        data = subprocess.check_output(cmd + ["-pix_fmt", "yuv420p", "-c:v", "libx265", "-preset",
                                              "veryfast", "-tune", "zerolatency", "-b:v", f"{rate}k",
                                              "-x265-params", params, "-f", "hevc", "-"])
        frames = split_frames(data, mode)
        if max(map(len, frames)) > MAX_FRAME:
            continue
        duration = (len(frames) * 50 + fps - 1) // fps
        schedule = list(_schedule(frames, mode, 0))
        peak = max(end - due for _, _, end, due in schedule)
        if mode == "D5":
            print(f"D5 {rate} kb/s: ticks={schedule[-1][2]}/{duration}, peak={peak}/12")
        if schedule[-1][2] <= duration and peak <= 12:
            print(f"{mode}: {rate} kb/s, {len(frames)} 帧")
            return frames
    raise ValueError(f"{mode} 无法在 300 B × 50 Hz 内播放此片段")


def packets(frames: list[bytes], mode: str):
    if not frames or any(not 0 < len(frame) <= MAX_FRAME for frame in frames):
        raise ValueError("D 试播帧长度无效")
    fps = MODES[mode][2]
    tick = seq = start = 0
    while True:
        for frame, first, end, _ in _schedule(frames, mode, start):
            offset = 0
            while tick < end:
                flags, reserved = _slots(tick)
                magic = bytes((0x44 | flags, ord(mode[1]), 0xc0, 0x7f))
                if tick < first:
                    yield struct.pack(">4sBBH", magic, seq, 0, 0).ljust(300, b"\0")
                else:
                    header = struct.pack(">4sBBH", magic, seq, tick - first, len(frame))
                    part = frame[offset:offset + 292 - reserved]
                    yield (header + bytes(reserved) + part).ljust(300, b"\0")
                    offset += len(part)
                tick += 1
            seq = (seq + 1) % 256
        start = max(tick, start + (len(frames) * 50 + fps - 1) // fps)


if __name__ == "__main__":
    mode, clip, output = sys.argv[1:]
    try:
        link_name()
    except ValueError as exc:
        sys.exit(str(exc))
    Path(output).write_bytes(b"".join(encode(Path(clip), mode)))
