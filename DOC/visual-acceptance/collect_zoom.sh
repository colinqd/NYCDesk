#!/usr/bin/env bash
# 一次会话内切换缩放档位（fit/fill/actual）并各截一张。
#
# 为什么要单独一个脚本：切档位必须在「会话仍存活」时点 UI，而本项目后台进程
# 不跨 Bash 调用存活，所以 connect→切档→截图→断开 必须同一个进程里做完。
#
# 用法: collect_zoom.sh <标签前缀> <stimulus.bmp> <端口> <client_wxH>
set -u

LABEL="$1"; STIM="$2"; PORT="$3"; CLIENT="${4:-1240x940}"
HOST=/d/MyProg/NYCDesk/build/win_media/nycdesk_host.exe
APP=/d/MyProg/NYCDesk/apps/desktop_ui/build/windows/x64/runner/Debug/nycdesk_desktop_ui.exe

CALLER=$(pwd -W 2>/dev/null) || CALLER=$(pwd)
SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd -W 2>/dev/null)" || SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
cd "$SCRIPT_DIR" || exit 1
mkdir -p "$CALLER/img"

case "$STIM" in /*|[A-Za-z]:*) : ;; *) STIM="$CALLER/$STIM" ;; esac

taskkill //F //IM nycdesk_host.exe >/dev/null 2>&1
taskkill //F //IM nycdesk_desktop_ui.exe >/dev/null 2>&1
sleep 1

"$HOST" --video --capture gdi --fps 30 --listen "0.0.0.0:$PORT" \
        --stimulus-bmp "$STIM" --echo-input > "$CALLER/$LABEL-host.log" 2>&1 &
HPID=$!
for _ in $(seq 1 40); do
  netstat -ano 2>/dev/null | grep -q ":$PORT .*LISTENING" && break
  sleep 0.25
done

env -u HTTPS_PROXY -u https_proxy -u HTTP_PROXY -u http_proxy \
    NYCDESK_AUTOCONNECT="127.0.0.1:$PORT" "$APP" \
    > "$CALLER/$LABEL-app.out" 2> "$CALLER/$LABEL-app.err" &
APID=$!

for _ in $(seq 1 60); do
  grep -qE "video_tx" "$CALLER/$LABEL-host.log" 2>/dev/null && break
  sleep 0.5
done
sleep 3

# 先把窗口定到目标客户区尺寸（capture_window 会 MoveWindow）
python "$SCRIPT_DIR/capture_window.py" --out "$CALLER/img/$LABEL-fit.png" --client "$CLIENT"

# 工具条按钮的**客户区相对坐标**，从 fit 截图逐像素量得（整窗 1256x979 / 客户区 1240x940，
# 左边框 8、标题栏 31，故 客户区 = 整窗坐标 - (8,31)）。整窗 y=262 那一行：
#   「适应窗口」胶囊 x 894–957 → 中心 925 → 客户区 917
#   「1:1」     x 973–983    → 中心 978 → 客户区 970
#   「铺满」    x 1006–1028  → 中心 1017 → 客户区 1009
#   「100%」(重置) x 1045–1067 → 中心 1051 → 客户区 1043
# 换窗口尺寸/DPI 后这些坐标失效，按新 fit 图重量。
CLICK_FIT="917,231"; CLICK_FILL="1009,231"; CLICK_ACTUAL="970,231"; CLICK_RESET="1043,231"

python "$SCRIPT_DIR/click_window.py" --rel "$CLICK_FILL" --shot-after "$CALLER/img/$LABEL-fill.png"
python "$SCRIPT_DIR/click_window.py" --rel "$CLICK_ACTUAL" --shot-after "$CALLER/img/$LABEL-actual.png"
python "$SCRIPT_DIR/click_window.py" --rel "$CLICK_FIT" --shot-after "$CALLER/img/$LABEL-fit-back.png"

kill "$APID" 2>/dev/null; kill "$HPID" 2>/dev/null
sleep 0.5
taskkill //F //IM nycdesk_desktop_ui.exe >/dev/null 2>&1
taskkill //F //IM nycdesk_host.exe >/dev/null 2>&1
ls -la "$CALLER"/img/$LABEL-*.png 2>/dev/null
