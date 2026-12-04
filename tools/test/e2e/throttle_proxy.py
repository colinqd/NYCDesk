#!/usr/bin/env python3
"""限速 TCP 代理：只有 e2e 拥塞复现用它，不是产品代码。

为什么要它：`--max-recv-kbps` 实测不咬（NYCD-125：预算 2 Mbps、实收 3.8 Mbps），
`--drop-video-rate` 是发送前丢帧（tx==rx，客户端 lost=0）——两者都造不出"链路上真的走不动"
这件事，于是"真拥塞会降档"只有单测证据。在宿主与客户端之间插一层**真的按字节限速**的转发，
宿主那边的 TCP 发送缓冲与发送队列才会真的积压，feedback 里的队列/丢帧证据才会真的出现。

限速只作用于宿主→客户端方向（下行视频）；客户端→宿主（feedback、输入）不设限，
因为真实链路里上行几十字节/秒从来不是瓶颈，给它限速只会引入与现场无关的干扰。

带宽可以在运行中改：`--rate-file` 每 200ms 读一次，文件里写一个整数 kbps，0 = 不限。
这就是"停手"（链路变好）的那一步——不用重启进程，也不用杀连接，否则恢复路径根本测不到。

用法：
    python tools/test/e2e/throttle_proxy.py --target 127.0.0.1:9000 --rate-kbps 1200 \
        --rate-file C:\\tmp\\rate.txt
就绪后打印一行 `throttle listen=127.0.0.1:<port> rate_kbps=<n> -> <target>`（脚本据此取端口）。
"""

import argparse
import os
import socket
import sys
import threading
import time

READ_CHUNK = 16384


class RateGate:
    """令牌桶：bytes/s + burst 上限（= rate × buffer_ms）。rate<=0 表示不限。"""

    def __init__(self, rate_kbps: int, buffer_ms: int):
        self.lock = threading.Lock()
        # buffer_ms 必须先落地：set_rate 里要按它算突发额度（顺序错了就是 AttributeError）。
        self.buffer_ms = buffer_ms
        self.set_rate(rate_kbps)

    def set_rate(self, rate_kbps: int) -> None:
        with self.lock:
            self.bytes_per_second = max(0.0, rate_kbps * 1000.0 / 8.0)
            self.burst = (self.bytes_per_second * self.buffer_ms / 1000.0
                          if self.bytes_per_second else 0.0)
            self.tokens = self.burst
            self.last = time.monotonic()

    def take_up_to(self, size: int) -> int:
        """现在最多能发多少字节（可能少于 size，0 = 先等一会儿）。扣掉已发的额度。"""
        with self.lock:
            if self.bytes_per_second <= 0.0:
                return size
            now = time.monotonic()
            self.tokens = min(self.burst, self.tokens + (now - self.last) * self.bytes_per_second)
            self.last = now
            allow = int(min(float(size), max(0.0, self.tokens)))
            self.tokens -= allow
            return allow


def pump_limited(src: socket.socket, dst: socket.socket, gate: RateGate) -> None:
    try:
        while True:
            chunk = src.recv(READ_CHUNK)
            if not chunk:
                break
            offset = 0
            while offset < len(chunk):
                # 关键：令牌桶的突发额度可能比一块小，所以**按额度切着发**。
                # 早先写成"整块扣不够就整块不发"，600 kbps（突发 15 KB）配 16 KB 的读块
                # 就永远发不出一个字节 —— 客户端一个视频帧都收不到，而宿主还照常发。
                allow = gate.take_up_to(len(chunk) - offset)
                if allow == 0:
                    time.sleep(0.01)
                    continue
                dst.sendall(chunk[offset:offset + allow])
                offset += allow
    except OSError:
        pass
    finally:
        for sock in (src, dst):
            try:
                sock.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass


def _wall_us() -> int:
    return int(time.time() * 1_000_000)


def pump_plain(src: socket.socket, dst: socket.socket, tag: str = "up") -> None:
    """不限速方向的转发，**每块打一行**墙钟时刻。

    为什么这一列必须单独有：宿主与主控端是两个进程，各自的 `fb_tx` / `fb_rx` 之间还有很多
    可能被堵的地方（客户端的写、内核、代理、宿主的读）。代理是这条通路上唯一"在中间"的证据源，
    它的转发时刻把"客户端发出了"与"宿主收到了"之间的空白填上。
    """
    try:
        while True:
            chunk = src.recv(READ_CHUNK)
            if not chunk:
                break
            dst.sendall(chunk)
            print(f"fwd dir={tag} wall_us={_wall_us()} bytes={len(chunk)}", flush=True)
    except OSError:
        pass
    finally:
        for sock in (src, dst):
            try:
                sock.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass


def watch_rate_file(path: str, gate: RateGate) -> None:
    last = None
    while True:
        try:
            with open(path, encoding="utf-8") as handle:
                value = int(handle.read().strip() or "0")
        except (OSError, ValueError):
            value = last
        if value is not None and value != last:
            gate.set_rate(value)
            last = value
            # 带墙钟：三个时刻表（客户端发出 / 代理转发 / 宿主处理）里，
            # "链路什么时候被放开"是第四个锚点，抖动窗口要从它开始数（NYCD-132）。
            print(f"throttle rate_kbps={value} wall_us={_wall_us()}", flush=True)
        time.sleep(0.2)


def handle(client: socket.socket, host: str, port: int, gate: RateGate) -> None:
    try:
        upstream = socket.create_connection((host, port), timeout=5)
    except OSError:
        client.close()
        return
    # 建链之后必须切回**阻塞**：create_connection 的 5s 超时会留在 socket 上，
    # 而限速时上游完全可能 5 秒没有新字节 —— 那一拍 recv 抛 timeout，被当成断链，
    # 两端一起 shutdown，客户端一个视频帧都收不到（实测：限速 600 kbps 时 frames=0，
    # 不限速时 423 帧）。
    upstream.settimeout(None)
    client.settimeout(None)
    threading.Thread(target=pump_limited, args=(upstream, client, gate), daemon=True).start()
    threading.Thread(target=pump_plain, args=(client, upstream), daemon=True).start()


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--listen-host", default="127.0.0.1")
    parser.add_argument("--listen-port", type=int, default=0)
    parser.add_argument("--target", required=True, help="host:port（宿主）")
    parser.add_argument("--rate-kbps", type=int, default=1200)
    parser.add_argument("--buffer-ms", type=int, default=200)
    parser.add_argument("--rate-file", default="")
    args = parser.parse_args()

    host, _, port_text = args.target.rpartition(":")
    if args.rate_file:
        try:
            # 变量名避开 handle：main 里叫 handle 会遮蔽模块级的转发函数 handle()，
            # 报错是 UnboundLocalError（名字已在函数内被赋值），看起来像线程没起。
            with open(args.rate_file, encoding="utf-8") as rate_handle:
                seed = int(rate_handle.read().strip() or str(args.rate_kbps))
        except (OSError, ValueError):
            seed = args.rate_kbps
    else:
        seed = args.rate_kbps
    gate = RateGate(seed, args.buffer_ms)
    if args.rate_file:
        with open(args.rate_file, "w", encoding="utf-8") as rate_handle:
            rate_handle.write(str(seed))
        threading.Thread(target=watch_rate_file, args=(args.rate_file, gate), daemon=True).start()

    listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    listener.bind((args.listen_host, args.listen_port))
    listener.listen(8)
    bound = listener.getsockname()
    print(f"throttle listen={bound[0]}:{bound[1]} rate_kbps={seed} -> {args.target}", flush=True)
    try:
        while True:
            client, _ = listener.accept()
            threading.Thread(target=handle, args=(client, host, int(port_text), gate), daemon=True).start()
    except KeyboardInterrupt:
        pass
    finally:
        listener.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
