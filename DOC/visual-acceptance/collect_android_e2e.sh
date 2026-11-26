#!/usr/bin/env bash
# Android 主控端**真实链路**视觉采集：
#   信令服务器（TLS1.3+pin） ← host 注册 → adb intent 预填 → 点连接 → 截手机屏
#
# 为什么必须起信令：Android 主控端走的是 lookup 流程（MainActivity:870-880 先
# SignalingClient.ping/lookup 拿到 candidate 才 P2P 连），只起裸 host 永远连不上。
#
# 用法: collect_android_e2e.sh <标签> <stimulus.bmp> [pair_code]
set -u

LABEL="$1"; STIM="$2"; CODE="${3:-123456}"
HOST=/d/MyProg/NYCDesk/build/win_media/nycdesk_host.exe
# 必须用**重新构建**的信令：build/lan-test/bundle 里那个是 Nov 23 13:12 的产物，
# 早于 wire/tls.go 加入 SessionTicketsDisabled 的时间（Nov 23 21:38），
# 于是 Go 服务端仍会发 TLS1.3 post-handshake NewSessionTicket，而 Windows
# Schannel 客户端（host 的 tls_schannel.cpp:567）把它当错误 → 0x80090317
# → host 报「注册信令失败（IoError）」→ 条目被 sweep 清掉 → 手机 lookup 落空
# → PAIR_CODE_INVALID。重建一次即可。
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
case "$STIM" in /*|[A-Za-z]:*) : ;; *) STIM="$CALLER/$STIM" ;; esac

PIN=$(cat "$TLS/server.pin" | tr -d '\r\n')

taskkill //F //IM nycdesk_host.exe >/dev/null 2>&1
taskkill //F //IM signaling-windows.exe >/dev/null 2>&1
sleep 1
adb connect "$DEV" >/dev/null 2>&1

# 1) 信令
"$SIG" --listen "0.0.0.0:$SIGPORT" --tls-cert "$TLS/server.pem" --tls-key "$TLS/server.key" \
       --log-level info > "$CALLER/$LABEL-sig.log" 2>&1 &
SIGPID=$!
for _ in $(seq 1 40); do
  netstat -ano 2>/dev/null | grep -q ":$SIGPORT .*LISTENING" && break
  sleep 0.25
done

# 2) host 注册到信令（注册后由**服务端**分配一次性 pair_code）
#
# 这里绝不能传 --require-code：Android 主控端的 `code` 只用于 lookup（MainActivity:865
# sig.lookup(code)），会话层 SRP 只有在 intent 额外带 srp_code 时才跑
# （MainActivity:875-877）。而 host 的 --require-code 会在 P2P 建立后强制 SRP
# （host_runner.cpp:264），两边不对称 → 会话直接卡死在握手。
#
# 另外 --require-code 的码和 lookup 用的码是**两个完全不同的东西**：
#   - --require-code：host 自己设定的 SRP 码（会话层）
#   - pair_code     ：信令服务注册时随机发放的一次性码（registry.go:284），
#                     手机必须用它来 lookup，10 分钟 TTL、用一次即销毁
# 之前脚本把 123456 同时当两者用，于是手机拿 123456 去查一张只登记了
# 879822 的表 → PAIR_CODE_INVALID。正确做法是从 host 日志里取回服务端发的码。
"$HOST" --video --capture gdi --fps 30 --listen "0.0.0.0:$HOSTPORT" \
        --stimulus-bmp "$STIM" --echo-input \
        --via-signaling "$LANIP:$SIGPORT" --tls-pin "$PIN" \
        --advertise "$LANIP" > "$CALLER/$LABEL-host.log" 2>&1 &
HPID=$!
for _ in $(seq 1 60); do
  grep -qE "pair_code=" "$CALLER/$LABEL-host.log" 2>/dev/null && break
  sleep 0.5
done

# 取服务端发放的一次性配对码（host 注册成功后打印 pair_code=XXXXXX ...）
PAIRCODE=$(grep -oE "pair_code=[0-9]{6}" "$CALLER/$LABEL-host.log" | head -1 | cut -d= -f2)
if [ -z "$PAIRCODE" ]; then
  echo "!! 未能从 host 日志取到服务端发放的 pair_code，注册可能失败："
  cat "$CALLER/$LABEL-host.log"
  kill "$HPID" 2>/dev/null; kill "$SIGPID" 2>/dev/null
  exit 1
fi
echo "pair_code(服务端发放)=$PAIRCODE"
sleep 1

# 3) 拉起 App 并点「连接」
adb -s "$DEV" shell am force-stop com.nycdesk.app >/dev/null 2>&1
sleep 0.5
adb -s "$DEV" shell am start -n com.nycdesk.app/.MainActivity \
  --es host "$LANIP" --ei port "$SIGPORT" --es code "$PAIRCODE" --es pin "$PIN" >/dev/null 2>&1
sleep 3
adb -s "$DEV" shell input tap 314 1630 >/dev/null 2>&1   # 「连接」按钮

for _ in $(seq 1 80); do
  grep -qE "video_tx" "$CALLER/$LABEL-host.log" 2>/dev/null && break
  sleep 0.5
done
sleep 5
adb -s "$DEV" exec-out screencap -p > "$CALLER/img/$LABEL.png" 2>/dev/null

echo "=== $LABEL ==="
echo "--- sig ---"; grep -iE "register|lookup|tls_session" "$CALLER/$LABEL-sig.log" | head -5
echo "--- host ---"; grep -E "video_tx|input_rx|register|srp" "$CALLER/$LABEL-host.log" | head -5
ls -la "$CALLER/img/$LABEL.png" 2>/dev/null

kill "$HPID" 2>/dev/null; kill "$SIGPID" 2>/dev/null
sleep 0.5
taskkill //F //IM nycdesk_host.exe >/dev/null 2>&1
taskkill //F //IM signaling-windows.exe >/dev/null 2>&1
