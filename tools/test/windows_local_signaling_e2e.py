#!/usr/bin/env python3
"""Windows host + local TLS signaling + Windows FFI client end-to-end test.

Starts an isolated Windows signaling server and controlled host, then uses the
same nycdesk_ffi.dll C ABI as the desktop controller. Verifies signaling CA
pin, session pin learned from lookup, decoded video, and a persistent session
that stays alive beyond the historical 15-second timeout cutoff.
"""

from __future__ import annotations

import argparse
import os
import re
import socket
import struct
import subprocess
import sys
import time
from pathlib import Path
from typing import IO


PAIR_CODE = "SIG12345"


def free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.bind(("127.0.0.1", 0))
        return int(sock.getsockname()[1])


def read_log(path: Path) -> str:
    try:
        return path.read_text(encoding="utf-8", errors="replace")
    except FileNotFoundError:
        return ""


def wait_for_log(
    process: subprocess.Popen[bytes],
    log_path: Path,
    pattern: str,
    timeout: float,
    label: str,
) -> str:
    deadline = time.monotonic() + timeout
    regex = re.compile(pattern)
    while time.monotonic() < deadline:
        content = read_log(log_path)
        if regex.search(content):
            return content
        if process.poll() is not None:
            raise RuntimeError(
                f"{label} exited early (code={process.returncode}):\n{content}"
            )
        time.sleep(0.1)
    raise TimeoutError(
        f"Timed out waiting for {label} log pattern {pattern!r}:\n{read_log(log_path)}"
    )


def write_stimulus_bmp(path: Path, width: int = 640, height: int = 480) -> None:
    """Write a deterministic 24-bit BMP without GDI or third-party packages."""
    row_bytes = width * 3
    padding = (-row_bytes) % 4
    stride = row_bytes + padding
    image_size = stride * height
    file_size = 54 + image_size

    file_header = struct.pack("<2sIHHI", b"BM", file_size, 0, 0, 54)
    dib_header = struct.pack(
        "<IiiHHIIiiII",
        40, width, height, 1, 24, 0, image_size, 2835, 2835, 0, 0,
    )

    pixels = bytearray()
    # BMP stores rows bottom-up. A high-contrast grid gives the encoder a
    # deterministic visible source while remaining independent of a desktop.
    for y in range(height - 1, -1, -1):
        row = bytearray()
        for x in range(width):
            grid = ((x // 40) + (y // 40)) % 2
            r = (x * 3 + y) & 0xFF
            g = (y * 5 + (96 if grid else 0)) & 0xFF
            b = (x * 2 + (160 if grid else 24)) & 0xFF
            row.extend((b, g, r))
        row.extend(b"\x00" * padding)
        pixels.extend(row)

    path.write_bytes(file_header + dib_header + pixels)


def stop_process(process: subprocess.Popen[bytes] | None) -> None:
    if process is None or process.poll() is not None:
        return
    process.terminate()
    try:
        process.wait(timeout=5)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait(timeout=5)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin-dir", default="build/win_media")
    parser.add_argument("--work-dir", default="build/e2e/windows-local-signaling")
    parser.add_argument("--hold-after-frame", type=float, default=18.0)
    parser.add_argument("--timeout", type=float, default=45.0)
    args = parser.parse_args()

    if os.name != "nt":
        print("This test must run on Windows.", file=sys.stderr)
        return 2
    if args.hold_after_frame < 16:
        print("--hold-after-frame must exceed the former 15s cutoff.", file=sys.stderr)
        return 2

    bin_dir = Path(args.bin_dir).resolve()
    work_dir = Path(args.work_dir).resolve()
    host_exe = bin_dir / "nycdesk_host.exe"
    client_dll = bin_dir / "nycdesk_ffi.dll"
    signaling_exe = bin_dir / "signaling-windows.exe"
    devcert_exe = bin_dir / "nycdesk-devcert.exe"
    client_test = Path(__file__).with_name("signaling_ffi_e2e.py")

    required = [host_exe, client_dll, signaling_exe, devcert_exe, client_test]
    missing = [str(path) for path in required if not path.is_file()]
    if missing:
        print("Missing required test files:\n" + "\n".join(missing), file=sys.stderr)
        return 2

    if work_dir.exists():
        for child in sorted(work_dir.rglob("*"), reverse=True):
            if child.is_file() or child.is_symlink():
                child.unlink(missing_ok=True)
            elif child.is_dir():
                child.rmdir()
        work_dir.rmdir()
    work_dir.mkdir(parents=True)

    tls_dir = work_dir / "tls"
    tls_dir.mkdir()
    server_port = free_port()
    host_port = free_port()
    while host_port == server_port:
        host_port = free_port()

    server_log = work_dir / "signaling-server.log"
    host_log = work_dir / "controlled-host.log"
    server_proc: subprocess.Popen[bytes] | None = None
    host_proc: subprocess.Popen[bytes] | None = None
    server_stream: IO[bytes] | None = None
    host_stream: IO[bytes] | None = None

    try:
        devcert = subprocess.run(
            [str(devcert_exe), "-out", str(tls_dir), "-hosts", "127.0.0.1,localhost"],
            check=True, capture_output=True, text=True, encoding="utf-8", errors="replace",
        )
        pin_match = re.search(r"(?m)^pin=([0-9a-f]{64})\s*$", devcert.stdout)
        if not pin_match:
            raise RuntimeError(f"devcert did not emit issuer CA pin:\n{devcert.stdout}\n{devcert.stderr}")
        server_pin = pin_match.group(1)
        cert_path = tls_dir / "server.pem"
        key_path = tls_dir / "server.key"
        if not cert_path.is_file() or not key_path.is_file():
            raise RuntimeError("devcert did not create server.pem and server.key")

        server_stream = server_log.open("wb")
        server_proc = subprocess.Popen(
            [
                str(signaling_exe),
                "--listen", f"127.0.0.1:{server_port}",
                "--tls-cert", str(cert_path),
                "--tls-key", str(key_path),
                "--require-tls",
                "--identity-store", str(work_dir / "signaling-identities.json"),
            ],
            stdout=server_stream,
            stderr=subprocess.STDOUT,
        )
        wait_for_log(
            server_proc, server_log,
            rf"listen=127\.0\.0\.1:{server_port}\b.*tls=on",
            timeout=15.0, label="TLS signaling server",
        )
        print(f"PASS signaling server ready: 127.0.0.1:{server_port} (TLS 1.3)")

        stimulus = work_dir / "stimulus.bmp"
        write_stimulus_bmp(stimulus)
        host_stream = host_log.open("wb")
        host_proc = subprocess.Popen(
            [
                str(host_exe),
                "--listen", f"127.0.0.1:{host_port}",
                "--advertise", "127.0.0.1",
                "--via-signaling", f"127.0.0.1:{server_port}",
                "--tls-pin", server_pin,
                "--pair-code", PAIR_CODE,
                "--require-code", PAIR_CODE,
                "--profile", "test",
                "--identity-dir", str(work_dir / "host-device-identity"),
                "--instance-dir", str(work_dir / "host-instance"),
                "--echo-only",
                "--video",
                "--stimulus-bmp", str(stimulus),
                "--encoder", "mf_software",
                "--fps", "10",
                "--frames", "0",
                "--serve",
                "--print-port",
            ],
            stdout=host_stream,
            stderr=subprocess.STDOUT,
        )
        host_text = wait_for_log(
            host_proc, host_log,
            rf"pair_code=<redacted>\s+pair_code_len={len(PAIR_CODE)}\s+device_id=",
            timeout=30.0, label="controlled host signaling registration",
        )
        if "session_tls=on" not in host_text:
            raise RuntimeError(
                "controlled host did not enable session TLS:\n" + host_text
            )
        print("PASS controlled host registered with preset pair code and session TLS")

        command = [
            sys.executable,
            str(client_test),
            "--dll", str(client_dll),
            "--server", f"127.0.0.1:{server_port}",
            "--code", PAIR_CODE,
            "--server-pin", server_pin,
            "--timeout", str(args.timeout),
            "--hold-after-frame", str(args.hold_after_frame),
        ]
        result = subprocess.run(
            command, capture_output=True, text=True, encoding="utf-8", errors="replace",
            timeout=args.timeout + args.hold_after_frame + 20,
        )
        print(result.stdout, end="")
        if result.stderr:
            print(result.stderr, file=sys.stderr, end="")
        if result.returncode != 0:
            raise RuntimeError(f"Windows FFI signaling client failed with exit code {result.returncode}")

        print(
            "PASS Windows→Windows local signaling E2E: "
            "register → lookup → TLS/session pin verification → decoded frame → "
            f"{args.hold_after_frame:.0f}s persistent session"
        )
        return 0
    except Exception as exc:
        print(f"FAIL Windows local signaling E2E: {exc}", file=sys.stderr)
        print("--- signaling server log ---", file=sys.stderr)
        print(read_log(server_log), file=sys.stderr)
        print("--- controlled host log ---", file=sys.stderr)
        print(read_log(host_log), file=sys.stderr)
        return 1
    finally:
        stop_process(host_proc)
        stop_process(server_proc)
        if host_stream is not None:
            host_stream.close()
        if server_stream is not None:
            server_stream.close()


if __name__ == "__main__":
    sys.exit(main())
