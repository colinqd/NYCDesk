#!/usr/bin/env python3
"""一条可随时掐断的 TCP 转发器：只给 e2e 故障注入用。

为什么要它：信令掉线的故障注入不能用防火墙（要管理员、会改用户机器的状态），也不能杀
服务端（注册表在内存里，一杀就没有"设备被 Sweep 删掉"这个要复现的事实）。在宿主与
服务器之间插一层本地转发、然后杀掉它，得到的是**恰好**现场那件事：连接断了，服务器
还活着，注册记录还在，过了窗口才被 Sweep 删掉。

用法：
    python tcp_forwarder.py --listen-port 0 --target 127.0.0.1:8443
就绪后打印一行 `forwarder listen=127.0.0.1:<port> -> <target>`（脚本据此取端口）。
SIGTERM / Ctrl-C 退出；进程一死，已建立的连接随之断开（对端看到 RST/FIN）。
"""

import argparse
import socket
import sys
import threading


def pump(src: socket.socket, dst: socket.socket) -> None:
    try:
        while True:
            chunk = src.recv(65536)
            if not chunk:
                break
            dst.sendall(chunk)
    except OSError:
        pass
    finally:
        for sock in (src, dst):
            try:
                sock.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass


def handle(client: socket.socket, target_host: str, target_port: int) -> None:
    try:
        upstream = socket.create_connection((target_host, target_port), timeout=5)
    except OSError:
        client.close()
        return
    threading.Thread(target=pump, args=(client, upstream), daemon=True).start()
    threading.Thread(target=pump, args=(upstream, client), daemon=True).start()


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--listen-host", default="127.0.0.1")
    parser.add_argument("--listen-port", type=int, default=0)
    parser.add_argument("--target", required=True, help="host:port")
    args = parser.parse_args()

    host, _, port_text = args.target.rpartition(":")
    if not host or not port_text.isdigit():
        print(f"target 必须是 host:port，收到 {args.target}", file=sys.stderr)
        return 2
    target_port = int(port_text)

    listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    listener.bind((args.listen_host, args.listen_port))
    listener.listen(16)
    bound = listener.getsockname()
    print(f"forwarder listen={bound[0]}:{bound[1]} -> {args.target}", flush=True)

    try:
        while True:
            client, _ = listener.accept()
            threading.Thread(target=handle, args=(client, host, target_port), daemon=True).start()
    except KeyboardInterrupt:
        pass
    finally:
        listener.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
