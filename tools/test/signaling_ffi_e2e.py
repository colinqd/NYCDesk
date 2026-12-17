#!/usr/bin/env python3
"""桌面主控走信令的端到端验收（NYCD-178）：直接用 `nycdesk_ffi.dll` 的 C ABI。

为什么用 ctypes 而不是写一个 C++ 壳：这一条要验的是**导出函数与它给出的结论**
（会话建立、首帧、诊断快照），而 Dart 那一侧已经用假原生桥把网关的失败分类钉住了
（`apps/desktop_ui/test/ffi_pairing_gateway_test.dart`）。用 ctypes 调的是同一条
C ABI，不必为一次验收再造一个可执行文件的构建目标。

用法：
    python tools/test/signaling_ffi_e2e.py --dll build/win_media/nycdesk_ffi.dll \
        --server 100.27.204.28:8443 --code A1B2C3D4 \
        --server-pin b4dda2d5... --timeout 20

退出码：0 = 出首帧；1 = 失败（原因打在 stderr）；2 = 用法错。

它**会**建一条真实会话：跑之前确认被控端已经注册到那台信令服务器。
"""

from __future__ import annotations

import argparse
import ctypes
import os
import sys
import time
from ctypes import POINTER, Structure, c_char_p, c_int32, c_uint16, c_uint32, c_void_p

NYCDESK_OK = 0
EVENT_CONNECTED = 2
EVENT_FAILED = 4
EVENT_FRAME_READY = 6


class FrameStatus(Structure):
    _fields_ = [
        ("struct_size", c_uint32),
        ("failure_reason", c_int32),
        ("frame_width", c_uint32),
        ("frame_height", c_uint32),
        ("texture_width", c_uint32),
        ("texture_height", c_uint32),
        ("cursor_baked", c_int32),
    ]


class SignalingInfo(Structure):
    _fields_ = [
        ("struct_size", c_uint32),
        ("used", c_int32),
        ("server_pin_verified", c_int32),
        ("lookup_ms", c_uint32),
        ("channel", c_int32),
        ("candidates", c_uint32),
        ("candidates_dialable", c_uint32),
        ("session_pin_from_lookup", c_int32),
    ]


CHANNEL_NAMES = {0: "未报告", 1: "直连", 2: "打洞", 3: "中继"}

EVENT_T = ctypes.CFUNCTYPE(None, c_void_p, c_int32, POINTER(ctypes.c_uint8), c_uint32)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--dll", required=True)
    parser.add_argument("--server", required=True, help="信令服务器 host:port")
    parser.add_argument("--code", required=True)
    parser.add_argument("--server-pin", required=True, help="信令服务器中间 CA 的 SPKI（64 hex）")
    parser.add_argument("--timeout", type=float, default=20.0)
    parser.add_argument("--hold-after-frame", type=float, default=0.0,
                        help="首帧后继续维持会话指定秒数；用于捕获固定 15 秒自动断流回归")
    parser.add_argument("--no-texture", action="store_true",
                        help="不建纹理（默认建，与桌面壳一致：帧只有落到纹理才会报尺寸）")
    args = parser.parse_args()

    host, _, port_text = args.server.rpartition(":")
    if not host or not port_text.isdigit():
        print("--server 要写成 host:port", file=sys.stderr)
        return 2

    # Windows Python 3.8+ does not implicitly search the target DLL directory for
    # dependent native libraries. Load the main module while that directory is active.
    with os.add_dll_directory(os.path.dirname(os.path.abspath(args.dll))):
        lib = ctypes.WinDLL(os.path.abspath(args.dll))
    lib.nycdesk_create.restype = c_void_p
    lib.nycdesk_destroy.argtypes = [c_void_p]
    lib.nycdesk_set_event_callback.argtypes = [c_void_p, EVENT_T, c_void_p]
    lib.nycdesk_connect_via_signaling.restype = c_int32
    lib.nycdesk_connect_via_signaling.argtypes = [
        c_void_p, c_char_p, c_uint16, c_char_p, c_char_p, c_uint32
    ]
    lib.nycdesk_session_running.restype = c_int32
    lib.nycdesk_session_running.argtypes = [c_void_p]
    lib.nycdesk_session_established.restype = c_int32
    lib.nycdesk_session_established.argtypes = [c_void_p]
    lib.nycdesk_last_error_code.restype = c_int32
    lib.nycdesk_last_error_code.argtypes = [c_void_p]
    lib.nycdesk_last_error.restype = c_char_p
    lib.nycdesk_last_error.argtypes = [c_void_p]
    lib.nycdesk_frame_status.restype = c_int32
    lib.nycdesk_frame_status.argtypes = [c_void_p, POINTER(FrameStatus)]
    lib.nycdesk_signaling_info.restype = c_int32
    lib.nycdesk_signaling_info.argtypes = [c_void_p, POINTER(SignalingInfo)]
    lib.nycdesk_signaling_server.restype = c_char_p
    lib.nycdesk_signaling_server.argtypes = [c_void_p]
    lib.nycdesk_signaling_endpoint.restype = c_char_p
    lib.nycdesk_signaling_endpoint.argtypes = [c_void_p]
    lib.nycdesk_disconnect.argtypes = [c_void_p]
    lib.nycdesk_texture_create.restype = ctypes.c_int64
    lib.nycdesk_texture_create.argtypes = [c_void_p, c_int32, c_int32]

    # 输出统一 UTF-8：渠道中文在 GBK 控制台上会变成乱码，而这份输出要贴进报告。
    try:
        sys.stdout.reconfigure(encoding="utf-8")
        sys.stderr.reconfigure(encoding="utf-8")
    except Exception:
        pass

    instance = lib.nycdesk_create()
    if not instance:
        print("nycdesk_create 失败", file=sys.stderr)
        return 1

    events: list[int] = []

    def on_event(_ctx, kind, _payload, _length):
        events.append(kind)
        if kind == EVENT_FAILED:
            pass  # 失败文案在轮询里取（payload 只在回调期间有效）。

    callback = EVENT_T(on_event)
    lib.nycdesk_set_event_callback(instance, callback, None)

    # 桌面壳在连接前就建好纹理：帧只有 Present 到纹理才会写出真实尺寸，
    # 不建纹理时 nycdesk_frame_status 恒为 0（那不是"没收到帧"，只是没人接）。
    if not args.no_texture:
        token = lib.nycdesk_texture_create(instance, 1280, 720)
        print(f"texture token={token}")
        if token <= 0:
            print("无法创建桌面共享纹理", file=sys.stderr)
            lib.nycdesk_destroy(instance)
            return 1

    started = time.monotonic()
    rc = lib.nycdesk_connect_via_signaling(
        instance,
        host.encode(),
        int(port_text),
        args.code.encode(),
        args.server_pin.encode(),
        15000,
    )
    print(f"connect_via_signaling rc={rc} (0 = 会话线程已起，结果异步)")
    if rc != NYCDESK_OK:
        print(f"last_error={lib.nycdesk_last_error(instance)!r}", file=sys.stderr)
        lib.nycdesk_destroy(instance)
        return 1

    deadline = started + args.timeout
    first_frame_ms = None
    frame_ready = False
    while time.monotonic() < deadline:
        code = lib.nycdesk_last_error_code(instance)
        if code != 0:
            print(f"failed code={code} message={lib.nycdesk_last_error(instance)!r}")
            lib.nycdesk_destroy(instance)
            return 1
        status = FrameStatus()
        status.struct_size = ctypes.sizeof(FrameStatus)
        lib.nycdesk_frame_status(instance, ctypes.byref(status))
        if EVENT_FRAME_READY in events:
            frame_ready = True
        if status.frame_width > 0 and not frame_ready:
            frame_ready = True
        if frame_ready:
            first_frame_ms = (time.monotonic() - started) * 1000.0
            break
        time.sleep(0.05)

    established = lib.nycdesk_session_established(instance)
    running = lib.nycdesk_session_running(instance)
    info = SignalingInfo()
    info.struct_size = ctypes.sizeof(SignalingInfo)
    info_rc = lib.nycdesk_signaling_info(instance, ctypes.byref(info))
    server = (lib.nycdesk_signaling_server(instance) or b"").decode(errors="replace")
    endpoint = (lib.nycdesk_signaling_endpoint(instance) or b"").decode(errors="replace")

    print(f"elapsed_ms={(time.monotonic() - started) * 1000.0:.0f} "
          f"established={established} running={running} events={events}")
    if info_rc == NYCDESK_OK:
        print(f"signaling used={info.used} server_pin_verified={info.server_pin_verified} "
              f"lookup_ms={info.lookup_ms} channel={CHANNEL_NAMES.get(info.channel, '?')} "
              f"candidates={info.candidates}/{info.candidates_dialable} "
              f"session_pin_from_lookup={info.session_pin_from_lookup}")
        print(f"server={server} endpoint={endpoint}")
    else:
        print(f"signaling_info rc={info_rc}（本机库没有这条导出）")

    if first_frame_ms is None:
        print("没有在预算内收到首帧", file=sys.stderr)
        lib.nycdesk_disconnect(instance)
        lib.nycdesk_destroy(instance)
        return 1

    # 首帧不是验收终点：persistent 会话必须在首帧后继续存活。
    # 固定 15 秒回归曾把建连 timeout 错当成接收寿命；此处默认不额外等待，
    # CI 会显式给 18 秒，跨过旧截止点并持续检查线程/会话状态。
    hold_deadline = time.monotonic() + max(0.0, args.hold_after_frame)
    while time.monotonic() < hold_deadline:
        code = lib.nycdesk_last_error_code(instance)
        if code != 0:
            print(f"首帧后会话失败 code={code} message={lib.nycdesk_last_error(instance)!r}",
                  file=sys.stderr)
            lib.nycdesk_disconnect(instance)
            lib.nycdesk_destroy(instance)
            return 1
        if not lib.nycdesk_session_running(instance):
            print("首帧后会话线程提前退出", file=sys.stderr)
            lib.nycdesk_disconnect(instance)
            lib.nycdesk_destroy(instance)
            return 1
        if not lib.nycdesk_session_established(instance):
            print("首帧后 established 状态丢失", file=sys.stderr)
            lib.nycdesk_disconnect(instance)
            lib.nycdesk_destroy(instance)
            return 1
        time.sleep(0.05)

    status = FrameStatus()
    status.struct_size = ctypes.sizeof(FrameStatus)
    lib.nycdesk_frame_status(instance, ctypes.byref(status))
    if info_rc != NYCDESK_OK or info.used != 1 or info.server_pin_verified != 1:
        print("信令 TLS pin 验证状态不正确", file=sys.stderr)
        lib.nycdesk_disconnect(instance)
        lib.nycdesk_destroy(instance)
        return 1
    if info.session_pin_from_lookup != 1:
        print("会话证书 pin 未从信令 lookup 取得", file=sys.stderr)
        lib.nycdesk_disconnect(instance)
        lib.nycdesk_destroy(instance)
        return 1
    print(f"first_frame_ms={first_frame_ms:.0f} frame={status.frame_width}x{status.frame_height}")
    print(f"post_frame_hold_ms={args.hold_after_frame * 1000:.0f} running="
          f"{lib.nycdesk_session_running(instance)} established={lib.nycdesk_session_established(instance)}")
    print("PASS：桌面主控经信令连上被控端、验证信令与会话证书 pin，且会话持续存活")
    lib.nycdesk_disconnect(instance)
    lib.nycdesk_destroy(instance)
    return 0


if __name__ == "__main__":
    sys.exit(main())
