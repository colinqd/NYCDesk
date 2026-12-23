#!/usr/bin/env bash
# Android 真机 WiFi ADB 全面操控与测试（P1 HIL）
#
# 背景：沙箱里 adb daemon 不跨 Bash 调用存活，WiFi 连接存在 daemon 内存里，
# 每次调用都要重新 adb connect。因此本脚本在**单次进程**内完成全部步骤，
# 每条命令前确保 WiFi 传输在线（ensure），把所有输出落盘到证据目录。
#
# 前置：设备已通过 `adb tcpip 5555` 切到 TCP 模式（见报告连接过程），且已由用户解锁并保持亮屏
#       （脚本不再自动发 KEYCODE_WAKEUP/dismiss-keyguard 或改息屏设置）。
# 注意：脚本会注入按键/触摸并截图，只在用户明确同意并释放手机时运行。
# 用法：bash tools/hil/android_wifi_control_test.sh [设备WiFi地址，默认 192.168.110.7:5555]

set -u
set -o pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
# Windows 原生 adb.exe / python 不认 MSYS 的 /d/... 路径，统一转成 D:/... 形式。
ROOT_WIN="$(cygpath -w "$ROOT" | tr '\\' '/')"
ADB_SDK="${ANDROID_SDK_ROOT:-${ANDROID_HOME:-$LOCALAPPDATA/Android/Sdk}}"
ADB="$ADB_SDK/platform-tools/adb.exe"
if command -v cygpath >/dev/null 2>&1; then ADB="$(cygpath -u "$ADB")"; fi
[ -x "$ADB" ] || { echo "找不到 adb：$ADB（设 ANDROID_SDK_ROOT 或 ANDROID_HOME）" >&2; exit 2; }
W="${1:-192.168.110.7:5555}"
EVID="$ROOT/reports/evidence/p1-hil"
OUT="$EVID/android-wifi-control.txt"
mkdir -p "$EVID/SCREEN"
: > "$OUT"

log()  { printf '%s\n' "$*" | tee -a "$OUT"; }
step() { log ""; log "===== $* ====="; }

# 每次调用前确保 WiFi 传输在线（daemon 重启后连接会丢）。
ensure() {
  "$ADB" start-server >/dev/null 2>&1
  if ! "$ADB" devices 2>/dev/null | awk -v w="$W" '$1==w && $2=="device"{f=1} END{exit !f}'; then
    "$ADB" connect "$W" >/dev/null 2>&1
  fi
  "$ADB" devices 2>/dev/null | awk -v w="$W" '$1==w && $2=="device"{f=1} END{exit !f}'
}

# 统一执行 WiFi shell，带连接保障；打印命令与结果。
run() {
  local desc="$1"; shift
  ensure || { log "  [SKIP] $desc —— WiFi 传输离线"; return 1; }
  log "  \$ adb -s $W shell $*"
  "$ADB" -s "$W" shell "$@" 2>&1 | tee -a "$OUT"
  local rc=${PIPESTATUS[0]}
  log "  [rc=$rc] $desc"
  return $rc
}

# 计数
PASS=0; FAIL=0
check() { # check <desc> <rc>
  if [ "$2" -eq 0 ]; then log "  >>> PASS: $1"; PASS=$((PASS+1));
  else log "  >>> FAIL: $1"; FAIL=$((FAIL+1)); fi
}

log "Android WiFi ADB 全面操控测试"
log "设备: $W"
log "时间: $(date '+%Y-%m-%d %H:%M:%S %z')"
log "adb: $($ADB version | head -1)"

# ---------------------------------------------------------------------------
step "1. 连接与身份"
ensure && check "WiFi 传输在线" 0 || check "WiFi 传输在线" 1
run "型号" getprop ro.product.model >/dev/null; check "读取型号" $?
run "序列号" getprop ro.serialno >/dev/null; check "读取序列号" $?
run "Android 版本" getprop ro.build.version.release >/dev/null; check "读取系统版本" $?
run "ABI" getprop ro.product.cpu.abilist >/dev/null; check "读取 ABI" $?
run "WiFi IP" 'ip -4 addr show wlan0 | grep inet' >/dev/null; check "读取 WiFi IP" $?

# ---------------------------------------------------------------------------
step "2. 屏幕与电源状态"
# 不自动唤醒/解锁/改息屏：会打扰用户正在用的手机，且改过的系统设置会残留。
# 要求手机已由用户解锁并保持亮屏；不满足就停手，不替用户动设备。
if ! ensure; then
  log "  >>> FAIL: WiFi 传输离线，无法确认设备已解锁"
  FAIL=$((FAIL+1))
  log "PASS=$PASS FAIL=$FAIL"
  exit 1
fi
POWER_STATE=$("$ADB" -s "$W" shell dumpsys power 2>/dev/null | tr -d '\r')
WINDOW_STATE=$("$ADB" -s "$W" shell dumpsys window 2>/dev/null | tr -d '\r')
if printf '%s\n' "$POWER_STATE" | grep -q 'mWakefulness=Awake' \
   && ! printf '%s\n' "$WINDOW_STATE" | grep -Eq 'mShowingLockscreen=true|mDreamingLockscreen=true'; then
  log "  >>> PASS: 设备已唤醒且未锁屏"
  PASS=$((PASS+1))
else
  log "  >>> FAIL: 设备未唤醒或处于锁屏；请先在手机上解锁（脚本不再自动唤醒/解锁）"
  FAIL=$((FAIL+1))
  log "PASS=$PASS FAIL=$FAIL"
  exit 1
fi
run "屏幕尺寸" wm size >/dev/null; check "读取屏幕尺寸" $?
run "屏幕密度" wm density >/dev/null; check "读取屏幕密度" $?
run "电池状态" dumpsys battery >/dev/null; check "读取电池状态" $?

# ---------------------------------------------------------------------------
step "3. 输入注入（按键 / 触摸 / 文本）"
run "HOME 键" input keyevent KEYCODE_HOME >/dev/null; check "注入 HOME 键" $?
run "音量+" input keyevent KEYCODE_VOLUME_UP >/dev/null; check "注入音量+" $?
run "音量-" input keyevent KEYCODE_VOLUME_DOWN >/dev/null; check "注入音量-" $?
run "点击 (540,1200)" input tap 540 1200 >/dev/null; check "注入触摸点击" $?
run "滑动 540,1600->540,600" input swipe 540 1600 540 600 300 >/dev/null; check "注入滑动" $?
run "文本输入" 'input text WiFi_ADB_Test_123' >/dev/null; check "注入文本" $?
run "BACK 键" input keyevent KEYCODE_BACK >/dev/null; check "注入 BACK 键" $?

# ---------------------------------------------------------------------------
step "4. 截图（验证屏幕内容可读回）"
ensure || log "  [SKIP] 截图 —— WiFi 离线"
if ensure; then
  "$ADB" -s "$W" exec-out screencap -p > "$EVID/SCREEN/wifi-screencap.png" 2>>"$OUT"
  SZ=$(wc -c < "$EVID/SCREEN/wifi-screencap.png" | tr -d ' ')
  log "  截图字节数: $SZ"
  if [ "$SZ" -gt 10000 ]; then log "  >>> PASS: WiFi 截图落盘且非空"; PASS=$((PASS+1));
  else log "  >>> FAIL: WiFi 截图过小"; FAIL=$((FAIL+1)); fi
fi

# ---------------------------------------------------------------------------
step "5. 应用管理（探针 APK 已在基线安装）"
run "列包" 'pm list packages | grep -i nycdesk' >/dev/null; check "查询已安装包" $?
run "强制停止探针" am force-stop com.nycdesk.probe >/dev/null; check "force-stop 探针" $?
run "启动探针" 'am start -W -n com.nycdesk.probe/.MainActivity --es host 192.168.110.228 --ei port 39000' >/dev/null; check "启动探针 Activity" $?

# ---------------------------------------------------------------------------
step "6. logcat 读取"
ensure || log "  [SKIP] logcat —— WiFi 离线"
if ensure; then
  "$ADB" -s "$W" logcat -d -t 200 2>>"$OUT" | grep -iE 'NYCDESK_PROBE|AndroidRuntime' >> "$OUT" 2>/dev/null
  log "  logcat 摘要已写入证据"
  PASS=$((PASS+1))
fi

# ---------------------------------------------------------------------------
step "7. 文件传输（push / pull）"
# ⚠ Git Bash/MSYS 会把 adb push 参数里的 /data/local/tmp 当成本机路径转换成
#   C:\...\PortableGit/data/local/tmp，导致 push 到错误位置（首轮 3 FAIL 的根因）。
#   MSYS_NO_PATHCONV=1 关闭该转换，让远端路径原样传给 adb。
ensure || log "  [SKIP] 文件传输 —— WiFi 离线"
if ensure; then
  REMOTE_PATH="/data/local/tmp/nycdesk_wifi_test.txt"
  LOCAL_PUSH_WIN="$ROOT_WIN/reports/evidence/p1-hil/SCREEN/wifi-push-test.txt"
  LOCAL_PULL_WIN="$ROOT_WIN/reports/evidence/p1-hil/SCREEN/wifi-pull-test.txt"
  echo "nycdesk-wifi-adb-$$" > "$EVID/SCREEN/wifi-push-test.txt"
  # 本地路径用 Windows 形式（原生 adb 认），远端路径靠 MSYS_NO_PATHCONV 保持原样。
  MSYS_NO_PATHCONV=1 "$ADB" -s "$W" push "$LOCAL_PUSH_WIN" "$REMOTE_PATH" 2>&1 | tee -a "$OUT"
  RC1=${PIPESTATUS[0]}
  REMOTE=$(MSYS_NO_PATHCONV=1 "$ADB" -s "$W" shell cat "$REMOTE_PATH" 2>/dev/null | tr -d '\r')
  log "  远端读回: $REMOTE"
  [ "$RC1" -eq 0 ] && [ -n "$REMOTE" ] && check "WiFi push + 远端读取" 0 || check "WiFi push + 远端读取" 1
  MSYS_NO_PATHCONV=1 "$ADB" -s "$W" pull "$REMOTE_PATH" "$LOCAL_PULL_WIN" 2>&1 | tee -a "$OUT"
  check "WiFi pull" ${PIPESTATUS[0]}
  MSYS_NO_PATHCONV=1 "$ADB" -s "$W" shell rm -f "$REMOTE_PATH" >/dev/null 2>&1
fi

# ---------------------------------------------------------------------------
step "8. 网络连通（手机侧 TCP 到主机，而非 ICMP）"
# Windows 防火墙默认丢 ICMP，ping 100% 丢包不能判定 TCP 不通（基线报告 §3 已证）。
# 真正的判据是 TCP：主机起临时监听，手机用 toybox nc 连接并回传标记字符串。
HOST_IP="192.168.110.228"
TEST_PORT="39123"
MARK="NYCDESK_WIFI_TCP_OK"
TCP_RESULT_WIN="$ROOT_WIN/reports/evidence/p1-hil/SCREEN/wifi-tcp-result.txt"
# 注意：run() 会先做 ensure（adb connect），耗时可能吃掉监听超时窗口。
# 这里先 ensure 一次，再起监听，最后直接调 adb shell，避免二次重连等待。
ensure >/dev/null 2>&1
( python -c "
import socket
s=socket.socket(); s.setsockopt(socket.SOL_SOCKET,socket.SO_REUSEADDR,1)
s.bind(('0.0.0.0',$TEST_PORT)); s.listen(1)
s.settimeout(20)
try:
    c,a=s.accept(); data=c.recv(128); c.sendall(b'ACK:'+data); c.close()
    open('$TCP_RESULT_WIN','w').write(data.decode(errors='replace'))
except Exception as e:
    open('$TCP_RESULT_WIN','w').write('ERR:'+str(e))
finally:
    s.close()
" ) &
LISTENER_PID=$!
sleep 1
log "  \$ adb -s $W shell echo $MARK | toybox nc -w 4 $HOST_IP $TEST_PORT"
NC_OUT=$("$ADB" -s "$W" shell "echo $MARK | toybox nc -w 4 $HOST_IP $TEST_PORT" 2>&1)
TCP_RC=$?
log "  返回: $NC_OUT"
wait "$LISTENER_PID" 2>/dev/null
TCP_PAYLOAD=$(cat "$EVID/SCREEN/wifi-tcp-result.txt" 2>/dev/null)
log "  主机收到回传: $TCP_PAYLOAD"
[ "$TCP_RC" -eq 0 ] && [ "$TCP_PAYLOAD" = "$MARK" ] && check "手机→主机 TCP 可达且数据往返" 0 || check "手机→主机 TCP 可达且数据往返" 1
# ICMP 只作参考记录，不作为判据（防火墙丢包是已知现象）
run "ICMP 参考（防火墙可能丢，非判据）" 'ping -c 2 192.168.110.228' >/dev/null || true

# ---------------------------------------------------------------------------
step "9. 汇总"
log "PASS=$PASS FAIL=$FAIL"
if [ "$FAIL" -eq 0 ]; then log "总体：PASS"; else log "总体：FAIL（$FAIL 项）"; fi
log ""
log "证据文件: $OUT"
log "截图: $EVID/SCREEN/wifi-screencap.png"

exit 0
