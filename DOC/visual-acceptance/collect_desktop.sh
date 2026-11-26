#!/usr/bin/env bash
# 单次运行的视觉采集：host + 桌面客户端 + 整窗截图，全程在本进程内完成。
#
# 为什么必须一条命令跑完：本项目的后台进程不跨 Bash 调用存活（shell 退出即被杀），
# 分三步调用会出现「host 起来了、下一调用里就没了」。所以 start→wait→shot→stop 必须同进程。
#
# 用法: collect_desktop.sh <标签> <stimulus.bmp> <端口> [配对码]
#   给了配对码 host 就开 --require-code，客户端也带同一个；不给则两边都不启用 SRP。
set -u

LABEL="$1"; STIM="$2"; PORT="$3"; CODE="${4:-}"
HOST=/d/MyProg/NYCDesk/build/win_media/nycdesk_host.exe
APP=/d/MyProg/NYCDesk/apps/desktop_ui/build/windows/x64/runner/Debug/nycdesk_desktop_ui.exe
FF=/c/Users/DHL/AppData/Local/Microsoft/WinGet/Packages/Gyan.FFmpeg_Microsoft.Winget.Source_8wekyb3d8bbwe/ffmpeg-8.1.1-full_build/bin/ffmpeg.exe

CALLER=$(pwd -W 2>/dev/null) || CALLER=$(pwd)
SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd -W 2>/dev/null)" || SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
cd "$SCRIPT_DIR" || exit 1
# 日志与截图都落在**调用者目录**（即 results-<ts>/），脚本目录只放脚本本身。
OUTDIR="$CALLER"
mkdir -p "$OUTDIR/img"
cmd_out() { echo "$OUTDIR/$1"; }

# 激励图按**调用者工作目录**解析成绝对 Windows 路径：
# host 是独立进程，工作目录不是本脚本目录，相对路径会被解析到别处
# （实测报「读取激励图 失败（NotFound），视频降级」）。
case "$STIM" in
  /*|[A-Za-z]:*) : ;;
  *) STIM="$CALLER/$STIM" ;;
esac

# 清干净，避免上一条的 host 占端口
taskkill //F //IM nycdesk_host.exe >/dev/null 2>&1
taskkill //F //IM nycdesk_desktop_ui.exe >/dev/null 2>&1
sleep 1

HOST_ARGS=(--video --capture gdi --fps 30 --listen "0.0.0.0:$PORT" --stimulus-bmp "$STIM" --echo-input)
[ -n "$CODE" ] && HOST_ARGS+=(--require-code "$CODE")

"$HOST" "${HOST_ARGS[@]}" > "$OUTDIR/$LABEL-host.log" 2>&1 &
HPID=$!
# 等端口真的在听（最多 10s）
for _ in $(seq 1 40); do
  netstat -ano 2>/dev/null | grep -q ":$PORT .*LISTENING" && break
  sleep 0.25
done

if [ -n "$CODE" ]; then
  AC="127.0.0.1:$PORT:$CODE"
else
  AC="127.0.0.1:$PORT"          # 不带 code = 不启用 SRP
fi
env -u HTTPS_PROXY -u https_proxy -u HTTP_PROXY -u http_proxy \
    NYCDESK_AUTOCONNECT="$AC" "$APP" > "$OUTDIR/$LABEL-app.out" 2> "$OUTDIR/$LABEL-app.err" &
APID=$!

# 等会话建立：host 侧出现 srp_ok 或 video_tx，或 app 侧出现帧日志
for _ in $(seq 1 60); do
  if grep -qE "video_tx|srp_ok|frames=" "$OUTDIR/$LABEL-host.log" 2>/dev/null; then break; fi
  sleep 0.5
done
sleep 3   # 让纹理真的画出几帧再截

# 整窗截图：先定客户区尺寸（方案 V-D-01 要求 1240×940），再只截该窗口。
# 不用整屏：白角块会被浏览器白色区域污染，且客户区尺寸无法从整屏图上量。
python "$SCRIPT_DIR/capture_window.py" --out "$OUTDIR/img/$LABEL.png" --client "${CLIENT:-1240x940}" \
  > "$OUTDIR/$LABEL-window.txt" 2>&1
cat "$OUTDIR/$LABEL-window.txt"

echo "=== $LABEL ==="
echo "--- app.out ---"; sed -n '1,20p' "$OUTDIR/$LABEL-app.out"
echo "--- host.log (前 12 行) ---"; sed -n '1,12p' "$OUTDIR/$LABEL-host.log"

kill "$APID" 2>/dev/null; kill "$HPID" 2>/dev/null
sleep 0.5
taskkill //F //IM nycdesk_desktop_ui.exe >/dev/null 2>&1
taskkill //F //IM nycdesk_host.exe >/dev/null 2>&1
echo "--- shot: img/$LABEL.png ---"
ls -la "$OUTDIR/img/$LABEL.png" 2>/dev/null
