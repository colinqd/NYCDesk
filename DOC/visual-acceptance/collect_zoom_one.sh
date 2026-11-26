#!/usr/bin/env bash
# 一次会话内切到**指定一个**缩放档位并截图。
#
# 为什么每次只切一档：工具条在 fill/actual 档会多出「中键拖动」提示文字，导致
# 后续按钮整体左移 —— 同一会话里连点三次时，第二次起坐标就失效了（实测：点「铺满」
# 却落在「1:1」上）。每次重新起会话，按钮回到初始布局，坐标才稳定。
#
# 用法: collect_zoom_one.sh <标签> <stimulus.bmp> <端口> <fit|fill|actual>
set -u

LABEL="$1"; STIM="$2"; PORT="$3"; MODE="$4"
HOST=/d/MyProg/NYCDesk/build/win_media/nycdesk_host.exe
APP=/d/MyProg/NYCDesk/apps/desktop_ui/build/windows/x64/runner/Debug/nycdesk_desktop_ui.exe

CALLER=$(pwd -W 2>/dev/null) || CALLER=$(pwd)
SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd -W 2>/dev/null)" || SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
cd "$SCRIPT_DIR" || exit 1
mkdir -p "$CALLER/img"
case "$STIM" in /*|[A-Za-z]:*) : ;; *) STIM="$CALLER/$STIM" ;; esac

# 初始(fit)布局下的按钮客户区坐标（整窗坐标 - (8,31)，逐像素量得）
case "$MODE" in
  fit)    CLICK="917,227" ;;   # 「适应窗口」胶囊中心
  fill)   CLICK="1008,227" ;;  # 「铺满」文字中心
  actual) CLICK="968,227" ;;   # 「1:1」文字中心
  *) echo "MODE 必须是 fit|fill|actual"; exit 2 ;;
esac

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

# 定客户区尺寸（不做这一步 MoveWindow 的话窗口大小随上一次会话残留）
python "$SCRIPT_DIR/capture_window.py" --out "$CALLER/img/$LABEL-offscreen.png" --client "${CLIENT:-1240x940}" >/dev/null 2>&1

if [ "$MODE" != "fit" ]; then
  python "$SCRIPT_DIR/click_window.py" --rel "$CLICK" --shot-after "$CALLER/img/$LABEL-$MODE.png"
  # 关闭时点一次 fit 复位，避免下次会话工具条带着「中键拖动」提示
  python "$SCRIPT_DIR/click_window.py" --rel "917,227" >/dev/null 2>&1
else
  python "$SCRIPT_DIR/capture_window.py" --out "$CALLER/img/$LABEL-fit.png" --client "${CLIENT:-1240x940}"
fi

kill "$APID" 2>/dev/null; kill "$HPID" 2>/dev/null
sleep 0.5
taskkill //F //IM nycdesk_desktop_ui.exe >/dev/null 2>&1
taskkill //F //IM nycdesk_host.exe >/dev/null 2>&1
ls -la "$CALLER/img/$LABEL-$MODE.png" 2>/dev/null
