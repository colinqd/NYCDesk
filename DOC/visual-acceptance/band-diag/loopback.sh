#!/usr/bin/env bash
# host(激励图) → 本机 client 解码落盘：把 Android 从链路里去掉，只看「编码前 vs 解码后」。
#
# 为什么不用 collect_android.sh 的 taskkill //IM：那会按镜像名杀掉**整机**上任何
# nycdesk_host，包括别的线程正在跑的会话。这里只负责自己起的那一个 PID。
#
# 用法: loopback.sh <标签> <stimulus.bmp> [port] [frames] [last]
#   DUMP=<目录>      打开编码前落盘（NVCDESK_DUMP_ENCODE_DIR，见 encoder_mf.cpp）
#   DUMP_FRAMES=<n>  落盘前 n 帧（默认 2）
set -u
LABEL="$1"; STIM="$2"; PORT="${3:-47811}"; FRAMES="${4:-4}"; LAST="${5:-0}"
REPO=/c/Users/DHL/.capy/worktrees/jam_01M8BHA71MT34HHZPRF2CW3V19/repo
HOST="${HOST_BIN:-$REPO/build/win_media/nycdesk_host.exe}"
CLIENT="${CLIENT_BIN:-$REPO/build/win_media/nycdesk_client.exe}"
DIR="$(cd "$(dirname "$0")" && pwd -W 2>/dev/null || pwd)"
cd "$DIR" || exit 1
case "$STIM" in /*|[A-Za-z]:*) : ;; *) STIM="$DIR/$STIM" ;; esac

HOST_WRAP=()
if [ -n "${DUMP:-}" ]; then
  mkdir -p "$DUMP"
  HOST_WRAP=(env "NYCDESK_DUMP_ENCODE_DIR=$(cd "$DUMP" && pwd -W)" \
                 "NYCDESK_DUMP_ENCODE_FRAMES=${DUMP_FRAMES:-2}")
fi

"${HOST_WRAP[@]}" "$HOST" --video --capture gdi --fps 2 --listen "127.0.0.1:$PORT" \
        --stimulus-bmp "$STIM" --advertise 127.0.0.1 \
        > "$LABEL-host.log" 2>&1 &
HPID=$!
for _ in $(seq 1 40); do netstat -ano 2>/dev/null | grep -q ":$PORT .*LISTENING" && break; sleep 0.25; done

EXTRA=""
[ "$LAST" = "1" ] && EXTRA="--save-frame-last"
"$CLIENT" --host 127.0.0.1 --port "$PORT" --frames "$FRAMES" \
          --save-frame "$LABEL-decoded.bmp" $EXTRA \
          --reference-bmp "$STIM" > "$LABEL-client.log" 2>&1
RC=$?
sleep 0.4
kill "$HPID" 2>/dev/null
wait "$HPID" 2>/dev/null

echo "=== $LABEL (client rc=$RC) ==="
grep -E "video_rx |video_quality|host_state" "$LABEL-client.log" "$LABEL-host.log" 2>/dev/null | head -10
ls -la "$LABEL-decoded.bmp" 2>/dev/null | awk '{print $5, $9}'
