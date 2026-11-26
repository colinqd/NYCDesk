#!/usr/bin/env bash
# V-A-05 中文输入法上屏（I4）采集：Android 主控 → Windows 被控，真实桌面采集。
#
# 与 collect_android_e2e.sh 的区别只有一处：host **不带 --stimulus-bmp**，
# 于是采集真实桌面（host main.cpp:313 `need_capture = video && stimulus_bmp.empty()`），
# 这样才能看见中文有没有真的打进记事本。
#
# 用法: collect_android_ime.sh <标签>
set -u

LABEL="$1"
HOST=/d/MyProg/NYCDesk/build/win_media/nycdesk_host.exe
SIG=/d/MyProg/NYCDesk/build/visual-tls/signaling-visual.exe
TLS=/d/MyProg/NYCDesk/build/dev-tls
LANIP=192.168.110.228
SIGPORT=39000
HOSTPORT=47777
DEV=192.168.110.7:5555

CALLER=$(pwd -W 2>/dev/null) || CALLER=$(pwd)
SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd -W 2>/dev/null)" || SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
cd "$SCRIPT_DIR" || exit 1
mkdir -p "$CALLER/img"

PIN=$(cat "$TLS/server.pin" | tr -d '\r\n')

taskkill //F //IM nycdesk_host.exe >/dev/null 2>&1
taskkill //F //IM signaling-windows.exe >/dev/null 2>&1
taskkill //F //IM signaling-visual.exe >/dev/null 2>&1
taskkill //F //IM notepad.exe >/dev/null 2>&1
sleep 1
adb connect "$DEV" >/dev/null 2>&1

# 输入目标：切到中文输入法（搜狗），并开一个空白记事本
adb -s "$DEV" shell ime set com.sohu.inputmethod.sogou.xiaomi/.SogouIME >/dev/null 2>&1
start notepad.exe
sleep 1

# 1) 信令
"$SIG" --listen "0.0.0.0:$SIGPORT" --tls-cert "$TLS/server.pem" --tls-key "$TLS/server.key" \
       --log-level info > "$CALLER/$LABEL-sig.log" 2>&1 &
SIGPID=$!
for _ in $(seq 1 40); do
  netstat -ano 2>/dev/null | grep -q ":$SIGPORT .*LISTENING" && break
  sleep 0.25
done

# 2) host 注册（无 --stimulus-bmp = 采真实桌面；无 --require-code = 不做会话 SRP）
"$HOST" --video --capture gdi --fps 30 --listen "0.0.0.0:$HOSTPORT" --echo-input \
        --via-signaling "$LANIP:$SIGPORT" --tls-pin "$PIN" \
        --advertise "$LANIP" > "$CALLER/$LABEL-host.log" 2>&1 &
HPID=$!
for _ in $(seq 1 60); do
  grep -qE "pair_code=" "$CALLER/$LABEL-host.log" 2>/dev/null && break
  sleep 0.5
done

PAIRCODE=$(grep -oE "pair_code=[0-9]{6}" "$CALLER/$LABEL-host.log" | head -1 | cut -d= -f2)
if [ -z "$PAIRCODE" ]; then
  echo "!! 未取到 pair_code，注册失败："
  cat "$CALLER/$LABEL-host.log"
  kill "$HPID" 2>/dev/null; kill "$SIGPID" 2>/dev/null
  exit 1
fi
echo "pair_code(服务端发放)=$PAIRCODE"

# 3) 拉起 App、连接
adb -s "$DEV" shell am force-stop com.nycdesk.app >/dev/null 2>&1
sleep 0.5
adb -s "$DEV" shell am start -n com.nycdesk.app/.MainActivity \
  --es host "$LANIP" --ei port "$SIGPORT" --es code "$PAIRCODE" --es pin "$PIN" >/dev/null 2>&1
sleep 3
adb -s "$DEV" shell input tap 314 1630 >/dev/null 2>&1   # 「连接」按钮

for _ in $(seq 1 80); do
  grep -qE "video_tx|input_rx|text_rx" "$CALLER/$LABEL-host.log" 2>/dev/null && break
  sleep 0.5
done
sleep 4

# 4) 交回终端：保持 host/sig 存活直到本脚本退出（同一条命令内完成后续操作）
echo "READY pair_code=$PAIRCODE host_pid=$HPID sig_pid=$SIGPID"
