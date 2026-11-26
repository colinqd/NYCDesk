#!/usr/bin/env bash
# Android 主控端视觉采集：起 host（激励图）→ adb 用 intent 预填地址自动连 → 截手机屏。
#
# 必须一条命令跑完：本项目的后台进程不跨 Bash 调用存活（host 会随 shell 退出被回收）。
#
# 用法: collect_android.sh <标签> <stimulus.bmp> <host_port> [lan_ip]
#   host_port 必须是 47777 —— 防火墙只放行这个端口（见测试方案 C 组前置）。
set -u

LABEL="$1"; STIM="$2"; PORT="${3:-47777}"; LANIP="${4:-}"
HOST=/d/MyProg/NYCDesk/build/win_media/nycdesk_host.exe
DEV=192.168.110.7:5555

CALLER=$(pwd -W 2>/dev/null) || CALLER=$(pwd)
SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd -W 2>/dev/null)" || SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
cd "$SCRIPT_DIR" || exit 1
mkdir -p "$CALLER/img"
case "$STIM" in /*|[A-Za-z]:*) : ;; *) STIM="$CALLER/$STIM" ;; esac

if [ -z "$LANIP" ]; then
  # 取 WLAN 网卡的 IPv4。不能用 `netstat -rn` 的默认网关列：本机装有
  # Todesk 虚拟显示器与 Hyper-V 虚拟交换机，网关列会先命中 172.18.x.x 这类
  # 不可路由到手机的地址（实测取到空值，host --advertise 也随之为空）。
  LANIP=$(ipconfig 2>/dev/null | tr -d '\r' | awk '
    /WLAN|Wireless|以太网|Ethernet/ {gsub(/\r/,""); iface=$0}
    /IPv4/ && iface ~ /WLAN|Wireless/ {
      for (i=1;i<=NF;i++) if ($i ~ /^[0-9]+\.[0-9]+\.[0-9]+\.[0-9]+$/) {print $i; exit}
    }')
  # 兜底：任何 192.168.x.x 的地址（本项目测试网段）
  [ -z "$LANIP" ] && LANIP=$(ipconfig 2>/dev/null | tr -d '\r' | grep -oE '192\.168\.[0-9]+\.[0-9]+' | head -1)
fi

taskkill //F //IM nycdesk_host.exe >/dev/null 2>&1
sleep 1
adb connect "$DEV" >/dev/null 2>&1

"$HOST" --video --capture gdi --fps 30 --listen "0.0.0.0:$PORT" \
        --stimulus-bmp "$STIM" --echo-input --advertise "$LANIP" \
        > "$CALLER/$LABEL-host.log" 2>&1 &
HPID=$!
for _ in $(seq 1 40); do
  netstat -ano 2>/dev/null | grep -q ":$PORT .*LISTENING" && break
  sleep 0.25
done

adb -s "$DEV" shell am force-stop com.nycdesk.app >/dev/null 2>&1
sleep 0.5
# intent 预填 host/port 后自动连（MainActivity:134 读同名 extra）
adb -s "$DEV" shell am start -n com.nycdesk.app/.MainActivity \
  --es host "$LANIP" --ei port "$PORT" >/dev/null 2>&1
sleep 2

# 预填只填输入框，仍要点「连接」才发起会话（实测：只 start 不点，界面停在连接页）。
# 坐标按 1080x2400 屏幕量得（「连接」按钮中心 ≈ 313,2041）；换机型/换分辨率要重量。
if [ "${AUTOCLICK:-1}" = "1" ]; then
  adb -s "$DEV" shell input tap 313 2041 >/dev/null 2>&1
fi

# 等 host 真的把帧发出去
for _ in $(seq 1 60); do
  grep -qE "video_tx" "$CALLER/$LABEL-host.log" 2>/dev/null && break
  sleep 0.5
done
sleep 4

adb -s "$DEV" exec-out screencap -p > "$CALLER/img/$LABEL.png" 2>/dev/null

echo "=== $LABEL (lan=$LANIP port=$PORT) ==="
grep -E "video_tx|input_rx" "$CALLER/$LABEL-host.log" | head -5
ls -la "$CALLER/img/$LABEL.png" 2>/dev/null

kill "$HPID" 2>/dev/null
sleep 0.5
taskkill //F //IM nycdesk_host.exe >/dev/null 2>&1
