#!/usr/bin/env python3
"""一键启动本地模拟环境 + 终端（Windows 傻瓜包入口）。

和仓库根目录的 run.sh 等价，但不依赖 bash / pty / .venv：
    - 假机械臂走回环 TCP（sim/fake_arm.py 的 tcp:// 模式），终端配 controller_serial=tcp://...
    - 子进程都用当前 Python（打包后就是包里自带的 python/）
    - 日志写到用户目录（Windows: %LOCALAPPDATA%\\rm_terminal\\sim_logs），不写安装目录
    - 关掉终端窗口即全部停止；Windows 用 Job Object 保证异常退出也不留后台进程

自己验收整套链路（不启动终端窗口）：
    python sim/run_simulator.py --seat 3 --smoke
"""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import signal
import socket
import subprocess
import sys
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from sim import arm_protocol
from sim.constants import (ARM_SERIAL_PATH, ARM_TCP_HOST, ARM_TCP_PATH, MQTT_PORT,
                           MQTT_PROXY_PORT, SERVER_HOST, T_GAME_STATUS, T_SIM_ARM_FEEDBACK,
                           T_SIM_STATE, VIDEO_UDP_PORT)

SEATS = {1: "红方 1 号 重装", 3: "红方 3 号 步兵", 4: "红方 4 号 步兵", 6: "红方 6 号 指挥手",
         101: "蓝方 1 号 重装", 103: "蓝方 3 号 步兵", 104: "蓝方 4 号 步兵", 106: "蓝方 6 号 指挥手"}
SEAT_ORDER = [1, 3, 4, 6, 101, 103, 104, 106]
STRIP_KEYS = ("mqtt_host", "mqtt_port", "controller_serial", "video_relay_host",
              "display_fullscreen", "display_screen")
DEFAULT_WALL_PORT = 3340


def validate_seat(value: str | int) -> int:
    try:
        seat = int(value)
    except (TypeError, ValueError):
        seat = -1
    if seat not in SEATS:
        raise ValueError(f"无效席位 {value!r}，只有 1、3、4、6、101、103、104、106")
    return seat


def choose_seat(cli_seat: str | int | None, env: dict[str, str] | None = None) -> int:
    if cli_seat is not None and str(cli_seat).strip() != "":
        return validate_seat(cli_seat)
    env = os.environ if env is None else env
    from_env = env.get("RM_SELF_ID", "").strip()
    if from_env:
        return validate_seat(from_env)
    if not sys.stdin or not sys.stdin.isatty():
        raise ValueError("没有选席位：请加 --seat 3（或设置 RM_SELF_ID）")
    print("请选择本次比赛的席位：")
    for index, seat in enumerate(SEAT_ORDER, 1):
        print(f"   {index}) {SEATS[seat]}")
    while True:
        try:
            pick = input("输入编号 1-8（回车确认）: ").strip()
        except EOFError:
            raise ValueError("没有选席位") from None
        if pick.isdigit() and 1 <= int(pick) <= len(SEAT_ORDER):
            return SEAT_ORDER[int(pick) - 1]
        print(f"无效编号：{pick}")


def read_conf_value(text: str, key: str, default: str | None = None) -> str | None:
    pattern = re.compile(rf"^\s*{re.escape(key)}\s*=\s*(.*?)\s*$")
    value = default
    for line in text.splitlines():
        match = pattern.match(line)
        if match:
            value = match.group(1)
    return value


def video_ports(seat: int, conf_text: str) -> list[tuple[int, int]]:
    """返回 (UDP 端口, 视频帧偏移)。指挥手要同时模拟三台地面终端的三路图传。"""
    if seat in (6, 106):
        try:
            wall = int(read_conf_value(conf_text, "video_wall_port", str(DEFAULT_WALL_PORT)) or DEFAULT_WALL_PORT)
        except ValueError:
            wall = DEFAULT_WALL_PORT
        return [(wall + robot, offset) for robot, offset in ((1, 0), (3, 133), (4, 266))]
    return [(VIDEO_UDP_PORT, 0)]


def build_sim_conf(source_text: str, arm_path: str, mqtt_host: str = SERVER_HOST,
                   mqtt_port: int = MQTT_PROXY_PORT) -> str:
    strip = re.compile(r"^\s*(?:" + "|".join(re.escape(k) for k in STRIP_KEYS) + r")\s*=")
    lines = [line for line in source_text.splitlines() if not strip.match(line)]
    lines += [f"mqtt_host={mqtt_host}", f"mqtt_port={mqtt_port}", f"controller_serial={arm_path}"]
    return "\n".join(lines) + "\n"


def default_logs_dir() -> Path:
    override = os.environ.get("RM_SIM_LOGS")
    if override:
        return Path(override)
    if os.name == "nt":
        base = os.environ.get("LOCALAPPDATA") or str(Path.home() / "AppData" / "Local")
        return Path(base) / "rm_terminal" / "sim_logs"
    xdg = os.environ.get("XDG_DATA_HOME")
    base = Path(xdg) if xdg else Path.home() / ".local" / "share"
    return base / "rm_terminal" / "sim_logs"


def find_mosquitto(arg: str | None, root: Path) -> Path:
    candidates = [arg, os.environ.get("RM_MOSQUITTO")]
    names = ["mosquitto.exe", "mosquitto"] if os.name == "nt" else ["mosquitto"]
    for name in names:
        candidates.append(str(root / "mosquitto" / name))
    which = shutil.which("mosquitto")
    if which:
        candidates.append(which)
    if os.name == "nt":
        for env_key in ("ProgramFiles", "ProgramFiles(x86)"):
            base = os.environ.get(env_key)
            if base:
                candidates.append(str(Path(base) / "mosquitto" / "mosquitto.exe"))
    else:
        candidates += ["/opt/homebrew/sbin/mosquitto", "/usr/local/sbin/mosquitto",
                       "/usr/sbin/mosquitto", "/usr/bin/mosquitto"]
    for item in candidates:
        if item and Path(item).is_file():
            return Path(item)
    raise RuntimeError("找不到 mosquitto（MQTT Broker）。重装模拟器包，或把 mosquitto 所在目录加进 PATH")


def find_terminal(arg: str | None, root: Path) -> Path:
    name = "rm_terminal.exe" if os.name == "nt" else "rm_terminal"
    for item in (arg, os.environ.get("RM_TERMINAL_BIN"), str(root / name)):
        if item and Path(item).is_file():
            return Path(item)
    raise RuntimeError(f"找不到终端程序 {root / name}，模拟器包可能不完整，请重新解压或重装")


def busy_ports(tcp_ports: list[int], udp_ports: list[int], host: str = SERVER_HOST) -> list[str]:
    busy = []
    for port in tcp_ports:
        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as probe:
            probe.settimeout(0.2)
            if probe.connect_ex((host, port)) == 0:
                busy.append(f"TCP {port}")
    for port in udp_ports:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
            try:
                probe.bind((host, port))
            except OSError:
                busy.append(f"UDP {port}")
    return busy


def wait_tcp(host: str, port: int, timeout: float = 10.0, proc: subprocess.Popen | None = None,
             log_path: Path | None = None, name: str = "") -> None:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if proc is not None and proc.poll() is not None:
            raise RuntimeError(f"{name} 启动失败（退出码 {proc.returncode}），看日志 {log_path}")
        try:
            with socket.create_connection((host, port), timeout=0.3):
                return
        except OSError:
            time.sleep(0.1)
    raise RuntimeError(f"{name} 没有在 {host}:{port} 开始监听，看日志 {log_path}")


def _stop_children(children: list[subprocess.Popen], job: int | None) -> None:
    if os.name == "nt":
        for proc in reversed(children):
            if proc.poll() is None:
                try:
                    proc.terminate()
                except OSError:
                    pass
        for proc in children:
            try:
                proc.wait(timeout=2)
            except subprocess.TimeoutExpired:
                pass
        if job is not None:
            import ctypes
            ctypes.windll.kernel32.CloseHandle(ctypes.c_void_p(job))
        for proc in reversed(children):
            if proc.poll() is None:
                subprocess.run(["taskkill", "/F", "/T", "/PID", str(proc.pid)],
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        return
    for proc in reversed(children):
        if proc.poll() is not None:
            continue
        try:
            os.killpg(proc.pid, signal.SIGTERM)
        except OSError:
            try:
                proc.terminate()
            except OSError:
                pass
    deadline = time.monotonic() + 2.5
    for proc in children:
        try:
            proc.wait(timeout=max(0.0, deadline - time.monotonic()))
        except subprocess.TimeoutExpired:
            pass
    for proc in children:
        if proc.poll() is None:
            try:
                os.killpg(proc.pid, signal.SIGKILL)
            except OSError:
                pass


def _windows_job() -> int | None:
    if os.name != "nt":
        return None
    try:
        import ctypes
        from ctypes import wintypes
        class Basic(ctypes.Structure):
            _fields_ = [("PerProcessUserTimeLimit", ctypes.c_int64),
                        ("PerJobUserTimeLimit", ctypes.c_int64),
                        ("LimitFlags", wintypes.DWORD),
                        ("MinimumWorkingSetSize", ctypes.c_size_t),
                        ("MaximumWorkingSetSize", ctypes.c_size_t),
                        ("ActiveProcessLimit", wintypes.DWORD),
                        ("Affinity", ctypes.c_size_t),
                        ("PriorityClass", wintypes.DWORD),
                        ("SchedulingClass", wintypes.DWORD)]
        class Io(ctypes.Structure):
            _fields_ = [(name, ctypes.c_uint64) for name in (
                "ReadOperationCount", "WriteOperationCount", "OtherOperationCount",
                "ReadTransferCount", "WriteTransferCount", "OtherTransferCount")]
        class Extended(ctypes.Structure):
            _fields_ = [("BasicLimitInformation", Basic), ("IoInfo", Io),
                        ("ProcessMemoryLimit", ctypes.c_size_t), ("JobMemoryLimit", ctypes.c_size_t),
                        ("PeakProcessMemoryUsed", ctypes.c_size_t), ("PeakJobMemoryUsed", ctypes.c_size_t)]
        k32 = ctypes.WinDLL("kernel32", use_last_error=True)
        k32.CreateJobObjectW.argtypes = [ctypes.c_void_p, ctypes.c_wchar_p]
        k32.CreateJobObjectW.restype = wintypes.HANDLE
        job = k32.CreateJobObjectW(None, None)
        if not job:
            return None
        info = Extended()
        info.BasicLimitInformation.LimitFlags = 0x2000  # JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
        k32.SetInformationJobObject.argtypes = [wintypes.HANDLE, ctypes.c_int, ctypes.c_void_p, wintypes.DWORD]
        if not k32.SetInformationJobObject(wintypes.HANDLE(job), 9, ctypes.byref(info), ctypes.sizeof(info)):
            k32.CloseHandle(wintypes.HANDLE(job))
            return None
        return int(job)
    except Exception:
        return None


def _spawn(cmd: list[str], cwd: Path, env: dict[str, str], log, job: int | None) -> subprocess.Popen:
    kwargs: dict = {"cwd": str(cwd), "env": env, "stdin": subprocess.DEVNULL,
                    "stdout": log, "stderr": subprocess.STDOUT}
    if os.name == "nt":
        kwargs["creationflags"] = subprocess.CREATE_NEW_PROCESS_GROUP
    else:
        kwargs["start_new_session"] = True
    proc = subprocess.Popen(cmd, **kwargs)
    if job is not None:
        try:
            import ctypes
            from ctypes import wintypes
            k32 = ctypes.WinDLL("kernel32", use_last_error=True)
            k32.AssignProcessToJobObject.argtypes = [wintypes.HANDLE, wintypes.HANDLE]
            k32.AssignProcessToJobObject.restype = wintypes.BOOL
            k32.AssignProcessToJobObject(wintypes.HANDLE(job), wintypes.HANDLE(int(proc._handle)))
        except Exception:
            pass
    return proc


def smoke_verify(seat: int, video: list[tuple[int, int]], sim_conf: Path) -> None:
    import paho.mqtt.client as mqtt

    failures: list[str] = []
    received: dict[str, list[bytes]] = {}
    lock = threading.Lock()

    def on_connect(client, _userdata, _flags, _reason, _properties=None):
        client.subscribe([(T_GAME_STATUS, 0), (T_SIM_STATE, 0), (T_SIM_ARM_FEEDBACK, 0)])

    def on_message(_client, _userdata, message):
        with lock:
            received.setdefault(message.topic, []).append(message.payload)

    client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id=f"sim-smoke-{os.getpid()}")
    client.on_connect = on_connect
    client.on_message = on_message
    try:
        client.connect(SERVER_HOST, MQTT_PROXY_PORT, keepalive=10)
    except OSError as exc:
        raise RuntimeError(f"连不上终端用的 MQTT 代理 {SERVER_HOST}:{MQTT_PROXY_PORT}：{exc}") from None
    client.loop_start()

    udp_socks: list[tuple[int, socket.socket]] = []
    arm_sock: socket.socket | None = None
    try:
        # 1) MQTT：经 link_proxy 收到赛事和模拟器状态
        deadline = time.monotonic() + 8
        while time.monotonic() < deadline:
            with lock:
                ok = bool(received.get(T_GAME_STATUS)) and bool(received.get(T_SIM_STATE))
            if ok:
                break
            time.sleep(0.05)
        with lock:
            if not received.get(T_GAME_STATUS):
                failures.append("MQTT 没收到 GameStatus")
            if not received.get(T_SIM_STATE):
                failures.append("MQTT 没收到 sim/State")

        # 2) 图传：每个席位端口都能收到 UDP 包
        for port, _offset in video:
            sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            try:
                sock.bind((SERVER_HOST, port))
                sock.settimeout(5)
                udp_socks.append((port, sock))
            except OSError as exc:
                sock.close()
                failures.append(f"图传端口 {port} 绑定失败：{exc}")
        for port, sock in udp_socks:
            try:
                data, _ = sock.recvfrom(2048)
                if len(data) < 8:
                    failures.append(f"图传端口 {port} 收到的包太短（{len(data)} 字节）")
            except socket.timeout:
                failures.append(f"图传端口 {port} 5 秒内没收到数据")

        # 3) 假机械臂 TCP：收 0x0302 帧，发 0x0309 回传，MQTT 上看到假机械臂确认
        try:
            arm_sock = socket.create_connection((ARM_TCP_HOST, int(ARM_TCP_PATH.rsplit(":", 1)[1])), timeout=3)
            parser = arm_protocol.FrameParser()
            got_controller = None
            deadline = time.monotonic() + 5
            while time.monotonic() < deadline and got_controller is None:
                arm_sock.settimeout(max(0.05, deadline - time.monotonic()))
                try:
                    chunk = arm_sock.recv(4096)
                except socket.timeout:
                    break
                for cmd_id, payload in parser.feed(chunk):
                    if cmd_id == arm_protocol.CMD_CUSTOM_CONTROLLER and len(payload) == arm_protocol.DATA_BYTES:
                        got_controller = payload
                        break
            if got_controller is None:
                failures.append("假机械臂 TCP 没发出 0x0302 控制器帧")
            else:
                arm_sock.sendall(arm_protocol.encode_frame(
                    arm_protocol.CMD_ARM_FEEDBACK,
                    arm_protocol.feedback_payload([12.0, 34.0, -5.0, 0.0, 0.0, 45.0], arm_protocol.FOLLOW_FLAG), 9))
                deadline = time.monotonic() + 5
                got_feedback = False
                while time.monotonic() < deadline and not got_feedback:
                    with lock:
                        for payload in received.get(T_SIM_ARM_FEEDBACK, []):
                            try:
                                report = json.loads(payload)
                            except ValueError:
                                continue
                            if report.get("flag") == arm_protocol.FOLLOW_FLAG and report.get("frames", 0) >= 1:
                                got_feedback = True
                                break
                    if not got_feedback:
                        time.sleep(0.05)
                if not got_feedback:
                    failures.append("假机械臂收到 TCP 回传后 MQTT 没报 flag=2")
        except OSError as exc:
            failures.append(f"假机械臂 TCP 连接失败：{exc}")

        # 4) 模拟配置：只连回环，去掉现场配置
        conf_text = sim_conf.read_text(encoding="utf-8")
        entries: dict[str, str] = {}
        duplicates = []
        for line in conf_text.splitlines():
            stripped = line.strip()
            if not stripped or stripped.startswith("#") or "=" not in stripped:
                continue
            key, value = stripped.split("=", 1)
            key = key.strip()
            if key in entries:
                duplicates.append(key)
            entries[key] = value.strip()
        for key, expected in (("mqtt_host", SERVER_HOST), ("mqtt_port", str(MQTT_PROXY_PORT)),
                              ("controller_serial", ARM_TCP_PATH)):
            if entries.get(key) != expected:
                failures.append(f"sim.conf 的 {key}={entries.get(key)!r}，应为 {expected!r}")
        for key in STRIP_KEYS:
            if key in duplicates:
                failures.append(f"sim.conf 有重复的键 {key}")
        if duplicates:
            failures.append(f"sim.conf 有重复键：{', '.join(sorted(set(duplicates)))}")
        for forbidden in ("video_relay_host", "display_fullscreen", "display_screen"):
            if forbidden in entries:
                failures.append(f"sim.conf 不该带现场配置 {forbidden}")
    finally:
        if arm_sock is not None:
            try:
                arm_sock.close()
            except OSError:
                pass
        for _port, sock in udp_socks:
            sock.close()
        client.loop_stop()
        client.disconnect()

    if failures:
        raise RuntimeError("；".join(failures))


def run(args: argparse.Namespace) -> int:
    seat = choose_seat(args.seat)
    if args.camera_demo:
        if seat not in (1, 101):
            raise ValueError("相机试播请选择重装席位 1 或 101")
        if not args.camera_demo.is_file() or not args.camera_demo.stat().st_size:
            raise ValueError(f"相机试播码流不存在或为空：{args.camera_demo}")
    elif args.camera_d:
        raise ValueError("D 试播需指定 --camera-demo 预编码文件")
    if args.camera_d:
        from sim.camera_d import LINKS, link_name
        name = link_name()
        delay, percent = LINKS[name]
        print(f"[模拟器] {args.camera_d} 0x0310 链路 {name}：延迟 {delay} ms，丢包 {percent}%")
    root = ROOT
    logs_dir = Path(args.logs_dir) if args.logs_dir else default_logs_dir()
    logs_dir.mkdir(parents=True, exist_ok=True)
    conf_source_path = root / "rm_terminal.conf"
    conf_source = conf_source_path.read_text(encoding="utf-8") if conf_source_path.is_file() else ""
    video = video_ports(seat, conf_source)
    arm_path = ARM_SERIAL_PATH if ARM_SERIAL_PATH.startswith("tcp://") else ARM_TCP_PATH
    if args.camera_d:
        arm_path = ARM_TCP_PATH
    sim_conf = logs_dir / "sim.conf"
    sim_conf.write_text(build_sim_conf(conf_source, arm_path), encoding="utf-8")

    terminals = None if args.smoke else find_terminal(args.terminal, root)
    mosquitto = find_mosquitto(args.mosquitto, root)
    if args.smoke:
        ports = [MQTT_PORT, MQTT_PROXY_PORT, int(arm_path.rsplit(":", 1)[1])]
    else:
        ports = [MQTT_PORT, MQTT_PROXY_PORT, int(arm_path.rsplit(":", 1)[1])]
    busy = busy_ports(ports, [port for port, _ in video])
    if busy:
        raise RuntimeError("这些端口被占用了（可能已经开着一个模拟器）：" + "、".join(busy))

    env = dict(os.environ)
    env.pop("RM_CAMERA_D", None)
    env["RM_SELF_ID"] = str(seat)
    env["PYTHONUNBUFFERED"] = "1"
    children: list[subprocess.Popen] = []
    logs = []
    job = _windows_job()
    log_paths: dict[str, Path] = {}

    def launch(name: str, cmd: list[str], cwd: Path) -> subprocess.Popen:
        path = logs_dir / f"{name}.log"
        handle = open(path, "w", encoding="utf-8", errors="replace")
        logs.append(handle)
        log_paths[name] = path
        proc = _spawn(cmd, cwd, env, handle, job)
        children.append(proc)
        return proc

    try:
        print(f"[模拟器] 席位: {seat} ({SEATS[seat]})")
        print(f"[模拟器] 日志目录: {logs_dir}")
        print("[模拟器] 1/6 启动 MQTT Broker")
        mosq_proc = launch("mosquitto", [str(mosquitto), "-p", str(MQTT_PORT)], mosquitto.parent)
        wait_tcp(SERVER_HOST, MQTT_PORT, 10, mosq_proc, log_paths["mosquitto"], "MQTT Broker")

        py = [sys.executable, "-u"]
        print("[模拟器] 2/6 启动链路开关（终端经 3335 连 Broker）")
        proxy_proc = launch("proxy", py + ["-m", "sim.link_proxy"], root)
        wait_tcp(SERVER_HOST, MQTT_PROXY_PORT, 10, proxy_proc, log_paths["proxy"], "链路开关")

        print("[模拟器] 3/6 启动模拟赛事服务器")
        server = py + ["-m", "sim.match_server"]
        if args.camera_demo:
            server += ["--camera-demo", str(args.camera_demo.resolve())]
        if args.camera_d:
            server += ["--camera-d", args.camera_d]
        launch("server", server, root)

        print("[模拟器] 4/6 启动模拟图传发送端")
        if seat in (6, 106):
            for port, offset in video:
                launch(f"video-{port}", py + ["-m", "sim.video_sender", "--loss", str(args.loss),
                                              "--port", str(port), "--offset", str(offset)], root)
        else:
            sender = py + ["-m", "sim.video_sender", "--loss", str(args.loss)]
            launch("video", sender, root)

        print(f"[模拟器] 5/6 启动假机械臂 ({arm_path})")
        arm_proc = launch("arm", py + ["-m", "sim.fake_arm", "--path", arm_path], root)
        wait_tcp(ARM_TCP_HOST, int(arm_path.rsplit(":", 1)[1]), 10, arm_proc, log_paths["arm"], "假机械臂")

        if args.smoke:
            smoke_verify(seat, video, sim_conf)
            print("[模拟器] 自检通过：MQTT 经代理、图传 UDP、机械臂 TCP 双向、模拟配置都正常")
            return 0

        panel_proc = None
        if not args.no_panel:
            tk_ok = subprocess.run([sys.executable, "-c", "import tkinter"],
                                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0
            if tk_ok:
                print("[模拟器] 启动控制面板")
                panel_proc = launch("panel", py + [str(root / "sim" / "control_panel.py")], root)
            else:
                print("[模拟器] 当前 Python 没有 tkinter，跳过控制面板；终端照常启动")

        print("[模拟器] 6/6 启动终端（关掉终端窗口会一起停止模拟器）")
        command = [str(terminals), "--config", str(sim_conf)]
        if args.camera_demo:
            command.append("--no-record")
        if args.camera_d:
            env = dict(env, RM_CAMERA_D="1")
        terminal_proc = launch("terminal", command, root)
        while terminal_proc.poll() is None:
            time.sleep(0.2)
            if panel_proc is not None and panel_proc.poll() is not None:
                panel_proc = None
        rc = terminal_proc.returncode
        if rc not in (0, None):
            print(f"[模拟器] 终端退出码 {rc}，看日志 {log_paths['terminal']}")
        return 0 if rc in (0, None) else 1
    except KeyboardInterrupt:
        print("\n[模拟器] 收到中断，正在停止所有进程...")
        return 0
    except RuntimeError as exc:
        print(f"[模拟器] 出错：{exc}")
        print(f"[模拟器] 子进程日志在 {logs_dir}")
        return 1
    finally:
        _stop_children(children, job)
        for handle in logs:
            try:
                handle.close()
            except OSError:
                pass


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="RM 模拟器一键启动")
    parser.add_argument("--seat", default=None, help="席位 1/3/4/6/101/103/104/106")
    parser.add_argument("--loss", default="0", help="图传模拟丢包率 0~1")
    parser.add_argument("--camera-demo", type=Path, help="重装双路试播：工业相机 MJPEG，不录制比赛")
    parser.add_argument("--camera-d", choices=("D1", "D2", "D3", "D5"), help="试播预编码 D 码流")
    parser.add_argument("--terminal", default=None, help="终端程序路径（默认包内的 rm_terminal）")
    parser.add_argument("--mosquitto", default=None, help="mosquitto 路径（默认包内或 PATH）")
    parser.add_argument("--no-panel", action="store_true", help="不启动 Tk 控制面板")
    parser.add_argument("--smoke", action="store_true", help="只启动模拟服务并自检，不开窗口")
    parser.add_argument("--logs-dir", default=None, help="日志目录（默认用户目录）")
    args = parser.parse_args(argv)

    signal.signal(signal.SIGTERM, lambda *_: (_ for _ in ()).throw(KeyboardInterrupt()))
    try:
        return run(args)
    except (ValueError, RuntimeError) as exc:
        print(f"[模拟器] 出错：{exc}")
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
