#!/usr/bin/env bash
# V-D-06 采集：一次会话内 fit → 铺满 → 1:1 → 适应窗口，每档截一张。
#
# 为什么要一条命令跑完：后台进程不跨 Bash 调用存活（shell 退出即被杀），
# 分四次调用会出现「host 起来了、下一次调用里就没了」。
# 为什么四张图必须由一个 Python 进程连做：桌面壳的常驻会话只有 15 秒接收预算
# （FfiPairingGateway.timeout=15s → nycdesk_ffi.cpp:342 receive_sec），到点会话自毁退回连接页。
# 四次独立调用光启动开销就超预算，V-D-06 上次就是这么没采成的。
#
# 用法: collect_switch.sh <标签> <stimulus.bmp> <端口>
set -u

LABEL="${1:-V-D-06}"
STIM="$2"
PORT="${3:-47881}"

HOST=/d/MyProg/NYCDesk/build/win_media/nycdesk_host.exe
APP=/d/MyProg/NYCDesk/apps/desktop_ui/build/windows/x64/runner/Debug/nycdesk_desktop_ui.exe

CALLER=$(pwd -W 2>/dev/null) || CALLER=$(pwd)
SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd -W 2>/dev/null)" || SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
cd "$SCRIPT_DIR" || exit 1
OUTDIR="$CALLER"
mkdir -p "$OUTDIR/img"

case "$STIM" in
  /*|[A-Za-z]:*) : ;;
  *) STIM="$CALLER/$STIM" ;;
esac

taskkill //F //IM nycdesk_host.exe >/dev/null 2>&1
taskkill //F //IM nycdesk_desktop_ui.exe >/dev/null 2>&1
sleep 1

"$HOST" --video --capture gdi --fps 30 --listen "0.0.0.0:$PORT" \
        --stimulus-bmp "$STIM" --echo-input > "$OUTDIR/$LABEL-host.log" 2>&1 &
HPID=$!
for _ in $(seq 1 40); do
  netstat -ano 2>/dev/null | grep -q ":$PORT .*LISTENING" && break
  sleep 0.25
done

env -u HTTPS_PROXY -u https_proxy -u HTTP_PROXY -u http_proxy \
    NYCDESK_AUTOCONNECT="127.0.0.1:$PORT" "$APP" \
    > "$OUTDIR/$LABEL-app.out" 2> "$OUTDIR/$LABEL-app.err" &
APID=$!

# 会话一建立就开抓：整个切换序列必须在 15s 接收预算内跑完
for _ in $(seq 1 60); do
  if grep -q "video_tx frames" "$OUTDIR/$LABEL-host.log" 2>/dev/null; then break; fi
  sleep 0.2
done
sleep 0.6

python "$SCRIPT_DIR/drive_switch.py" --label "$LABEL" --outdir "$OUTDIR/img" --client 1240x940 \
  2>&1 | tee "$OUTDIR/$LABEL-switch.txt"

kill "$APID" 2>/dev/null; kill "$HPID" 2>/dev/null
sleep 0.5
taskkill //F //IM nycdesk_desktop_ui.exe >/dev/null 2>&1
taskkill //F //IM nycdesk_host.exe >/dev/null 2>&1
echo "--- 收尾检查：残留进程/监听 ---"
tasklist //FI "IMAGENAME eq nycdesk_host.exe" 2>/dev/null | tail -1
tasklist //FI "IMAGENAME eq nycdesk_desktop_ui.exe" 2>/dev/null | tail -1
netstat -ano 2>/dev/null | grep -E ":$PORT .*LISTENING" || echo "端口 $PORT 已释放"
ls -la "$OUTDIR"/img/"$LABEL"-*.png
