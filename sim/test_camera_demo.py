"""离线检查双路试播的 0x0310 数据块：.venv/bin/python -m sim.test_camera_demo"""

import struct

from sim.arm_protocol import feedback_payload
from sim.match_server import camera_tails, feedback_block


def test_camera_demo() -> None:
    joints = [12, -23, 34, 0, 10, 45]
    arm = feedback_payload(joints, 2)
    radar = bytes(range(81))
    prefix = arm.ljust(32, b"\0") + radar
    assert feedback_block(joints, 2, None) == arm
    assert feedback_block(joints, 2, radar) == prefix

    small = b"\xff\xd8" + bytes(range(200)) + b"\xff\xd9"
    large = b"\xff\xd8" + b"x" * 8996 + b"\xff\xd9"
    oversized = large[:2] + b"!" + large[2:]
    camera = camera_tails(small + oversized + large)
    for seq, frame, count in [(0, small, 2), (1, large, 50), (2, small, 2)]:
        data = bytearray()
        for index in range(max(count, 10)):
            block = feedback_block(joints, 2, radar if index % 2 else None, camera)
            assert len(block) == 300
            assert block[:113] == (prefix if index % 2 else arm.ljust(113, b"\0"))
            if index >= count:
                assert block[113:] == bytes(187)
                continue
            assert struct.unpack_from(">2sHBH", block, 113) == (b"C1", seq, index, len(frame))
            data.extend(block[120:])
        assert data == frame.ljust(count * 180, b"\0")
    assert next(camera_tails(oversized)) == bytes(187)


if __name__ == "__main__":
    test_camera_demo()
    print("test_camera_demo: OK")
