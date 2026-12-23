#!/usr/bin/env bash
# Linux 被控端 × 主控端的交叉验证矩阵（NYCD-194）：一条命令跑完 L↔L 与 W→L。
#
# 在 WSL2 的 Ubuntu 22.04 里跑（需要 Xvfb / xterm / xdotool / xev / ImageMagick 的 display 与
# import / python3-PIL，见 docs/linux-host.md 的依赖表）。
#
#   bash tools/test/e2e/linux_host_matrix_e2e.sh                 # 两个方向都跑
#   bash tools/test/e2e/linux_host_matrix_e2e.sh --directions l-l
#   NYCD_WIN_CLIENT=/mnt/c/.../build/win_media/nycdesk_client.exe ... --directions w-l
#
# 退出码 0 = 每一格都是 PASS 或**如实标注的** DEFERRED；1 = 有 FAIL。
#
# 三条硬约束（违反则整批重做，理由见 docs/test-injection-gate.md）：
#   1. 只在 Xvfb :99 上跑。WSLg 的 :0 是真实 Windows 桌面上的窗口，XTEST 会打进用户正在用的桌面。
#   2. Windows 侧只跑**主控端**（nycdesk_client.exe）。主控端不发本机输入，所以这条方向
#      不存在「往用户桌面注入」的可能；注入的终点始终是 Xvfb 里的 X 服务器。
#   3. 判据必须来自**目标那一侧的独立观察者**：鼠标落点读 xev 的 root 坐标与 xdotool，
#      键盘读 xterm 里 read 到的字节，视频读解码帧与基准图的 PSNR/SSIM。宿主的
#      `input_stats applied=` 只是旁证，单独不能算通过（NYCD-21 的假绿形态）。
set -u

REPO=$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)
HOST_BIN=${NYCD_HOST_BIN:-$REPO/build/linux_host/nycdesk_host}
CLIENT_BIN=${NYCD_CLIENT_BIN:-$REPO/build/linux_host/nycdesk_client}
WIN_CLIENT=${NYCD_WIN_CLIENT:-$REPO/build/win_media/nycdesk_client.exe}
WORK=${NYCD_E2E_WORK:-}
AUTO_WORK=0
DPY=:99
CODE=310002
FPS=30
FRAMES=300
# 视频判据：一张 1920x1080 的纯色方块 + 描边 + 文字。1:1 采集、openh264 默认码率下实测
# PSNR_Y ≥ 52 dB / SSIM_Y ≥ 0.9999（L↔L 56.27/0.9999、W→L 52.65/0.9999），
# 阈值取「能把编码退化与丢帧两种坏法都变红」的位置，不是实测值本身。
PSNR_MIN=40
SSIM_MIN=0.995
DIRECTIONS="l-l w-l"

while [ $# -gt 0 ]; do
  case "$1" in
    --directions) DIRECTIONS="$2"; shift 2 ;;
    --work) WORK="$2"; shift 2 ;;
    --host-bin) HOST_BIN="$2"; shift 2 ;;
    --client-bin) CLIENT_BIN="$2"; shift 2 ;;
    --win-client) WIN_CLIENT="$2"; shift 2 ;;
    --help) sed -n '2,20p' "${BASH_SOURCE[0]}"; exit 0 ;;
    *) echo "未知参数：$1" >&2; exit 2 ;;
  esac
done

# 默认工作目录：l-l 用 mktemp -d；w-l 需要 Windows 主控端能读写的路径，放在 Windows 的
# %TEMP% 下（从 cmd.exe 取，避免把用户名/旧任务路径写死在仓库里）。显式 --work 或
# NYCD_E2E_WORK 优先，且不会被自动清理。
if [ -z "$WORK" ]; then
  AUTO_WORK=1
  case " $DIRECTIONS " in *" w-l "*)
    WIN_TEMP_WIN=$(cmd.exe /c 'echo %TEMP%' 2>/dev/null | tr -d '\r' | tail -n 1)
    if [ -n "$WIN_TEMP_WIN" ] && command -v wslpath >/dev/null 2>&1; then
      WORK="$(wslpath -u "$WIN_TEMP_WIN")/nycdesk-matrix-$$"
    else
      WORK="$REPO/build/e2e/linux-host-matrix-$$"
    fi ;;
  *)
    WORK="$(mktemp -d "${TMPDIR:-/tmp}/nycdesk-matrix-XXXXXX")" ;;
  esac
fi
mkdir -p "$WORK"
# cmd.exe 不能以 UNC 路径（\wsl.localhost\...）为当前目录，所以 Windows 侧的启动器放在
# 工作目录下（w-l 默认在 Windows 盘上），调用时把当前目录切过去。
WIN_TMP=${NYCD_WIN_TMP:-$WORK/win-shell}
mkdir -p "$WIN_TMP"
OUT="$WORK/$(date +%Y%m%d-%H%M%S)"
mkdir -p "$OUT"
export DISPLAY=$DPY

say() { printf '%s\n' "$*"; }
# 从 "k=v k=v" 这类行里按字段名取值。不能用 `.*k=` 的 sed：greedy 会命中 keyframes= 这种后缀字段，
# 2026-12-09 第一次跑就这样把 300 帧读成了 5 帧。
field() { printf '%s\n' "$1" | tr ' ' '\n' | sed -n "s/^$2=//p" | head -1; }
have() { command -v "$1" >/dev/null 2>&1; }

# 结果表：方向|格|结论|证据
RESULTS=()
record() { RESULTS+=("$1|$2|$3|$4"); }
verdict_of() {  # direction stage → 已记录的结论（没记录 = 未跑）
  local want="$1|$2|"
  local row
  for row in "${RESULTS[@]}"; do
    case "$row" in "$want"*) printf '%s' "$(printf '%s' "$row" | cut -d'|' -f3)"; return;; esac
  done
  printf '未跑'
}

fatal() { say "FATAL: $*"; exit 1; }

# --- Xvfb ------------------------------------------------------------------
# 只有我们一个 :99。先证明它真的被换掉了：起之前查 lock，起之后查 xdpyinfo 的尺寸。
xvfb_start() {  # $1 = WxH
  local geo="$1"
  pkill -f "Xvfb $DPY " 2>/dev/null
  sleep 0.5
  Xvfb $DPY -screen 0 "${geo}x24" > "$OUT/xvfb.log" 2>&1 &
  XVFB_PID=$!
  local i
  for i in $(seq 1 100); do
    xdpyinfo >/dev/null 2>&1 && break
    sleep 0.1
  done
  xdpyinfo | grep -q "dimensions: *${geo%%x*}x" || fatal "Xvfb 没起来或尺寸不是 $geo"
}
xvfb_stop() { [ -n "${XVFB_PID:-}" ] && kill "$XVFB_PID" 2>/dev/null; wait "$XVFB_PID" 2>/dev/null; }

# 基准图：整屏铺在 root 上（display -window root 是唯一能做到「像素级等于基准」的出示方式；
# 普通窗口在没有 WM 时会带偏移，实测 PSNR 从 56 dB 掉到 21 dB）。
paint_reference() {  # $1 = WxH
  local geo="$1" w=${1%x*} h=${1#*x}
  python3 - "$w" "$h" "$WORK/ref-$geo.png" "$WORK/ref-$geo.bmp" <<'PY'
import sys
from PIL import Image, ImageDraw
w, h = int(sys.argv[1]), int(sys.argv[2])
im = Image.new("RGB", (w, h), (12, 18, 28))
d = ImageDraw.Draw(im)
cols = [(220, 32, 32), (32, 200, 72), (40, 96, 230), (240, 200, 40), (240, 240, 240), (20, 20, 20)]
bw = min(240, w // 8)
for i, c in enumerate(cols):
    x = w // 32 + i * (bw + 20)
    if x + bw >= w:
        break
    d.rectangle([x, h // 9, x + bw, h // 3], fill=c)
d.rectangle([w // 32, h * 2 // 5, w - w // 32, h * 3 // 5], fill=(30, 30, 40), outline=(250, 250, 250), width=4)
d.text((w // 20, h // 2), "NYCD-194 Xvfb reference %dx%d" % (w, h), fill=(255, 255, 255))
im.save(sys.argv[3])
im.save(sys.argv[4])
PY
  [ -f "$WORK/ref-$geo.bmp" ] || fatal "基准图没生成"
  [ -n "${DISPLAY_PID:-}" ] && kill "$DISPLAY_PID" 2>/dev/null
  display -immutable -window root "$WORK/ref-$geo.png" > "$OUT/display-$geo.log" 2>&1 &
  DISPLAY_PID=$!
  sleep 1.5
}

# 基准图有没有真的进到采集里，只能用**被测链路**自己确认：对 root 单独截图（ImageMagick 的
# import）会顺手把 root 的背景弄没了。2026-12-09 实测：`import -window root` 之后同一个
# Xvfb 上宿主的每一帧都是纯黑（non_black=0.0000），不截图则 normal；于是「用 import 校验」
# 既证明不了什么，还把要验的东西弄坏了。这里改成收 4 帧看 non_black_ratio，不足就重铺一次。
ensure_reference() {  # $1 = tag  $2 = WxH
  local tag="$1" geo="$2" i q
  for i in 1 2 3; do
    client_run --port 7812 --code "$CODE" --peer-tls-pin "$PIN"       --identity-dir "$(client_path "$OUT/id/client-$tag")" --frames 4       --reference-bmp "$(client_path "$WORK/ref-$geo.bmp")"       > "$OUT/preflight-$tag-$i.log" 2>&1
    q=$(field "$(grep -m1 '^video_quality' "$OUT/preflight-$tag-$i.log")" non_black_ratio)
    if awk -v q="${q:-0}" 'BEGIN{exit !(q >= 0.9)}'; then
      return 0
    fi
    say "  基准图没进采集（non_black=${q:-0}），重铺一次"
    kill "${DISPLAY_PID:-0}" 2>/dev/null
    sleep 0.5
    display -immutable -window root "$WORK/ref-$geo.png" > "$OUT/display-$geo.log" 2>&1 &
    DISPLAY_PID=$!
    sleep 1.5
  done
  return 1
}

host_start() {  # $1 = tag; $2.. = 额外参数
  local tag="$1"; shift
  HLOG="$OUT/host-$tag.log"
  "$HOST_BIN" --listen 127.0.0.1:7812 --serve --require-code "$CODE" --print-state \
    --identity-dir "$OUT/id/host-$tag" --instance-dir "$OUT/id/inst-$tag" "$@" > "$HLOG" 2>&1 &
  HOST_PID=$!
  local i
  for i in $(seq 1 200); do
    grep -q '^port=' "$HLOG" 2>/dev/null && break
    sleep 0.1
  done
  PIN=$(grep -m1 '^session_tls=on spki_pin=' "$HLOG" | sed 's/.*spki_pin=//')
  [ -n "${PIN:-}" ] || fatal "宿主没有打印 spki_pin（看 $HLOG）"
}

host_stop() { [ -n "${HOST_PID:-}" ] && kill "$HOST_PID" 2>/dev/null; wait "$HOST_PID" 2>/dev/null; }
host_alive() { kill -0 "${HOST_PID:-0}" 2>/dev/null; }

# --- 客户端抽象：两个方向只有「可执行文件 / 路径形态 / 怎么杀掉」这三处不同 --------------
client_path() {  # WSL 路径 → 客户端自己看得懂的路径
  if [ "$KIND" = windows ]; then wslpath -w "$1"; else printf '%s' "$1"; fi
}
client_bin() { if [ "$KIND" = windows ]; then printf '%s' "$WIN_CLIENT"; else printf '%s' "$CLIENT_BIN"; fi }
# 跑一次主控端。两个方向的差别只有两处：
#   * Linux 主控端：环境闸门 NYCDESK_ALLOW_INJECT=1 直接放在 env 里；
#   * Windows 主控端：WSL 启动的 interop 进程**拿不到** WSL 的环境变量（实测 2026-12-09：
#     不经过 .cmd 时客户端报「需要 NYCDESK_ALLOW_INJECT=1，已拒绝」，而命令里已经设了）。
#     所以走一个现场生成的 .cmd，在 Windows 侧 set 后再调用同目录的 exe。
# 闸门本身是产品的一部分（回放能对真实宿主发键），测试只是显式打开它，不绕过。
client_run() {
  if [ "$KIND" = windows ]; then
    ( cd "$WIN_TMP" && cmd.exe /c "$(wslpath -w "$WIN_LAUNCHER")" "$@" )
  else
    env NYCDESK_ALLOW_INJECT=1 "$CLIENT_BIN" "$@"
  fi
}
client_kill9() {  # $1 = pid
  if [ "$KIND" = windows ]; then
    # interop 进程的 Windows pid 在 /proc/<pid>/winpid；kill -9 对它的语义不可靠。
    local wp; wp=$(cat "/proc/$1/winpid" 2>/dev/null || true)
    [ -n "$wp" ] && taskkill.exe /F /PID "$wp" >/dev/null 2>&1
    kill -9 "$1" 2>/dev/null
  else
    kill -9 "$1" 2>/dev/null
  fi
}

# ===========================================================================
# 各格
# ===========================================================================

stage_tls() {  # TLS + 配对码 SRP：对码成功、错码被拒且错误码是 SRP 那一类
  local tag="$1"
  local good="$OUT/tls-good-$tag.log" bad="$OUT/tls-bad-$tag.log"
  client_run --port 7812 --code "$CODE" --peer-tls-pin "$PIN" \
    --identity-dir "$(client_path "$OUT/id/client-$tag")" --frames 5 > "$good" 2>&1
  local rc_ok=$?
  # 错码：必须失败，而且失败要归到 SRP 认证（不是超时/网络），否则用户看到的是「连不上」。
  client_run --port 7812 --code 999999 --peer-tls-pin "$PIN" \
    --identity-dir "$(client_path "$OUT/id/client-$tag")" --frames 5 > "$bad" 2>&1
  local rc_bad=$?
  local verdict=FAIL
  if [ $rc_ok -eq 0 ] && grep -q '^session_tls=1.3' "$good" && grep -q '^srp_ok' "$good" \
     && [ $rc_bad -ne 0 ] \
     && grep -qE 'srp_failed code=(AUTH_FAILED|SRP_[A-Z_]+)' "$bad" \
     && ! grep -q 'SRP_TIMEOUT' "$bad"; then
    verdict=PASS
  fi
  record "$DIR" tls "$verdict" "tls-good-$tag.log rc=$rc_ok $(grep -m1 '^session_tls=1.3' "$good" | cut -c1-40); tls-bad-$tag.log rc=$rc_bad $(grep -m1 -o 'srp_failed code=[A-Z_]*' "$bad")"
}

stage_video() {  # 300 帧，落一帧 BMP，与基准图做 PSNR/SSIM
  local tag="$1"
  local log="$OUT/video-$tag.log" frame="$OUT/frame-$tag.bmp"
  local t0 t1
  t0=$(date +%s.%N)
  client_run --port 7812 --code "$CODE" --peer-tls-pin "$PIN" \
    --identity-dir "$(client_path "$OUT/id/client-$tag")" \
    --frames "$FRAMES" --save-frame "$(client_path "$frame")" \
    --reference-bmp "$(client_path "$WORK/ref-$GEO.bmp")" > "$log" 2>&1
  local rc=$?
  t1=$(date +%s.%N)
  local rx q psnr ssim nonblack dropped frames fps
  rx=$(grep -m1 '^video_rx' "$log")
  q=$(grep -m1 '^video_quality' "$log")
  psnr=$(printf '%s\n' "$q" | sed -n 's/.*psnr_y_db=\([0-9.]*\).*/\1/p')
  ssim=$(printf '%s\n' "$q" | sed -n 's/.*ssim_y=\([0-9.]*\).*/\1/p')
  nonblack=$(printf '%s\n' "$q" | sed -n 's/.*non_black_ratio=\([0-9.]*\).*/\1/p')
  frames=$(field "$rx" frames)
  dropped=$(field "$rx" dropped)
  fps=$(field "$rx" fps)
  local verdict=FAIL
  if [ $rc -eq 0 ] && [ "${frames:-0}" -eq "$FRAMES" ] && [ "${dropped:-1}" -eq 0 ] \
     && awk -v p="${psnr:-0}" -v s="${ssim:-0}" -v nb="${nonblack:-0}" \
            -v pm="$PSNR_MIN" -v sm="$SSIM_MIN" \
            'BEGIN{exit !(p>=pm && s>=sm && nb>0.99)}' \
     && awk -v f="${fps:-0}" -v t="$FPS" 'BEGIN{exit !(f >= t*0.8 && f <= t*1.2)}'; then
    verdict=PASS
  fi
  local wall; wall=$(awk -v a="$t0" -v b="$t1" 'BEGIN{printf "%.1f", b-a}')
  record "$DIR" video "$verdict" "frame-$tag.bmp psnr_y=${psnr}dB ssim_y=${ssim} frames=${frames} dropped=${dropped} fps=${fps} wall=${wall}s non_black=${nonblack}; 阈值 psnr≥${PSNR_MIN} ssim≥${SSIM_MIN} 丢帧=0 fps=±20%"
}

# 鼠标：xev 是目标侧的独立观察者（它把 X 服务器真正收到的事件打到 stdout）。
stage_mouse() {
  local tag="$1"
  local name="nycd194-$tag-mouse"
  xev -geometry 400x300+100+100 -name "$name" > "$OUT/xev-$tag.log" 2>&1 &
  local xpid=$!
  sleep 1
  # 1920x1080 上 x_norm=2500 → 480，y_norm=2500 → 270；两个轴各自换算，原样透传会得到 2500。
  cat > "$OUT/mouse-$tag.ndjson" <<'JS'
{"kind":"MouseMove","seq":0,"x_norm":2500,"y_norm":2500}
{"kind":"MouseButton","seq":1,"button":"Left","down":true}
{"kind":"MouseButton","seq":2,"button":"Left","down":false}
JS
  client_run --port 7812 --code "$CODE" --peer-tls-pin "$PIN" \
    --identity-dir "$(client_path "$OUT/id/client-$tag")" \
    --input-script "$(client_path "$OUT/mouse-$tag.ndjson")" > "$OUT/mouse-$tag.log" 2>&1
  local rc=$?
  sleep 0.5
  local loc click verdict=FAIL
  loc=$(xdotool getmouselocation | sed 's/ screen.*//')
  click=$(awk '/^ButtonPress event/{f=1} f && /root:/{print; exit}' "$OUT/xev-$tag.log" | sed -n 's/.*root:(\([0-9]*\), *\([0-9]*\)).*/\1,\2/p')
  if [ $rc -eq 0 ] && [ "$loc" = "x:480 y:270" ] && [ "$click" = "480,270" ]; then
    verdict=PASS
  fi
  kill $xpid 2>/dev/null; wait $xpid 2>/dev/null
  record "$DIR" mouse "$verdict" "xev-$tag.log ClickPress root=($click)（x_norm=2500/1920 → 480）; xdotool: $loc"
}

# 键盘：扫描码 → evdev → X keycode → 目标程序 read 到的字节。判据是**目标程序读到的内容**。
stage_keyboard() {
  local tag="$1"
  local name="nycd194-$tag-kbd" out="$OUT/kbd-$tag.txt" want="nycd194"
  rm -f "$out"
  xterm -geometry 60x8+100+100 -T "$name" -e sh -c "read -r line; printf %s \"\$line\" > $out" \
    > "$OUT/xterm-kbd-$tag.log" 2>&1 &
  local tpid=$!
  sleep 1.5
  focus_window "$name"
  : > "$OUT/kbd-$tag.ndjson"
  local seq=0 ch sc
  # n y c d 1 9 4 的 set-1 扫描码：字母与数字都无修饰键，正好排除「修饰键没抬起来」的干扰。
  for pair in n:0x31 y:0x15 c:0x2E d:0x20 1:0x02 9:0x0A 4:0x05; do
    ch=${pair%%:*}; sc=${pair#*:}
    printf '{"kind":"Key","seq":%d,"scan_code":%d,"down":true}\n' "$seq" "$sc" >> "$OUT/kbd-$tag.ndjson"
    seq=$((seq+1))
    printf '{"kind":"Key","seq":%d,"scan_code":%d,"down":false}\n' "$seq" "$sc" >> "$OUT/kbd-$tag.ndjson"
    seq=$((seq+1))
  done
  printf '{"kind":"Key","seq":%d,"scan_code":28,"down":true}\n' "$seq" >> "$OUT/kbd-$tag.ndjson"
  seq=$((seq+1))
  printf '{"kind":"Key","seq":%d,"scan_code":28,"down":false}\n' "$seq" >> "$OUT/kbd-$tag.ndjson"
  client_run --port 7812 --code "$CODE" --peer-tls-pin "$PIN" \
    --identity-dir "$(client_path "$OUT/id/client-$tag")" \
    --input-script "$(client_path "$OUT/kbd-$tag.ndjson")" > "$OUT/kbd-client-$tag.log" 2>&1
  local rc=$?
  sleep 0.8
  local got; got=$(cat "$out" 2>/dev/null || true)
  local verdict=FAIL
  [ $rc -eq 0 ] && [ "$got" = "$want" ] && verdict=PASS
  kill $tpid 2>/dev/null; wait $tpid 2>/dev/null
  record "$DIR" keyboard "$verdict" "kbd-$tag.txt 读回 [$got]（期望 [$want]）；xterm-kbd-$tag.log"
}

# 上屏文字（session.text）：Linux 侧走「临时 keycode + keysym」注入，含一个非 ASCII 字符。
stage_text() {
  local tag="$1"
  local name="nycd194-$tag-text" out="$OUT/text-$tag.txt" want="nycd194-中文"
  rm -f "$out"
  xterm -geometry 60x8+100+100 -T "$name" -e sh -c "read -r line; printf %s \"\$line\" > $out" \
    > "$OUT/xterm-text-$tag.log" 2>&1 &
  local tpid=$!
  sleep 1.5
  focus_window "$name"
  printf '{"text":"%s","seq":0}\n' "$want" > "$OUT/text-$tag.ndjson"
  printf '{"kind":"Key","seq":0,"scan_code":28,"down":true}\n{"kind":"Key","seq":1,"scan_code":28,"down":false}\n' \
    > "$OUT/text-enter-$tag.ndjson"
  client_run --port 7812 --code "$CODE" --peer-tls-pin "$PIN" \
    --identity-dir "$(client_path "$OUT/id/client-$tag")" \
    --text-script "$(client_path "$OUT/text-$tag.ndjson")" > "$OUT/text-client-$tag.log" 2>&1
  local rc=$?
  client_run --port 7812 --code "$CODE" --peer-tls-pin "$PIN" \
    --identity-dir "$(client_path "$OUT/id/client-$tag")" \
    --input-script "$(client_path "$OUT/text-enter-$tag.ndjson")" > "$OUT/text-enter-client-$tag.log" 2>&1
  sleep 0.8
  local got; got=$(cat "$out" 2>/dev/null || true)
  local verdict=FAIL
  [ $rc -eq 0 ] && [ "$got" = "$want" ] && verdict=PASS
  kill $tpid 2>/dev/null; wait $tpid 2>/dev/null
  record "$DIR" text "$verdict" "text-$tag.txt 读回 [$got]（期望 [$want]）；text-client-$tag.log"
}

# 无 WM 时 X 的焦点不是「指针在哪就是谁」那么可靠（实测同一个 xterm，指针在其内部时
# 按键也能一个都不落地）。窗口管理器在真实桌面上做的就是这件事，所以测试显式给焦点，
# 再断言**字符**到位——不是断言「焦点设成功了」。
focus_window() {
  local name="$1" wid=""
  local i
  for i in $(seq 1 50); do
    wid=$(xdotool search --name "^$name\$" 2>/dev/null | head -1)
    [ -n "$wid" ] && break
    sleep 0.1
  done
  [ -n "$wid" ] || { say "找不到窗口 $name"; return 1; }
  xdotool windowfocus "$wid"
  sleep 0.4
}

stage_file() {  # 双向 1 MB / 10 MB：判据是两端 sha256 相同（大小一致不算）
  local tag="$1"
  local verdict=PASS notes="" size
  local up="$OUT/recv-$tag" down="$OUT/send-$tag" back="$OUT/back-$tag"
  rm -rf "$up" "$down" "$back"; mkdir -p "$up" "$down" "$back"
  for size in 1 10; do
    head -c $((size * 1024 * 1024)) /dev/urandom > "$OUT/up-$size.bin"
    client_run --port 7812 --code "$CODE" --peer-tls-pin "$PIN" \
      --identity-dir "$(client_path "$OUT/id/client-$tag")" \
      --send-file "$(client_path "$OUT/up-$size.bin")" > "$OUT/file-up-$tag-$size.log" 2>&1 \
      || { verdict=FAIL; notes="$notes up${size}MB rc≠0"; }
    if [ "$(sha256sum "$OUT/up-$size.bin" | cut -d' ' -f1)" != \
         "$(sha256sum "$up/up-$size.bin" 2>/dev/null | cut -d' ' -f1)" ]; then
      verdict=FAIL; notes="$notes up${size}MB sha≠"
    fi
  done
  # 下行要宿主自己发（--send-file 是启动参数），所以每个尺寸重起一次宿主——这也是部署侧的真实形态。
  for size in 1 10; do
    head -c $((size * 1024 * 1024)) /dev/urandom > "$down/down-$size.bin"
    host_stop
    host_start "$tag-dl$size" --video --fps "$FPS" --no-static-skip --allow-input \
      --allow-file-transfer --file-recv-dir "$up" --send-file "$down/down-$size.bin"
    client_run --port 7812 --code "$CODE" --peer-tls-pin "$PIN" \
      --identity-dir "$(client_path "$OUT/id/client-$tag")" \
      --recv-dir "$(client_path "$back")" > "$OUT/file-down-$tag-$size.log" 2>&1 \
      || { verdict=FAIL; notes="$notes down${size}MB rc≠0"; }
    if [ "$(sha256sum "$down/down-$size.bin" | cut -d' ' -f1)" != \
         "$(sha256sum "$back/down-$size.bin" 2>/dev/null | cut -d' ' -f1)" ]; then
      verdict=FAIL; notes="$notes down${size}MB sha≠"
    fi
  done
  record "$DIR" file "$verdict" "双向 1MB/10MB sha256 一致（recv-$tag/ 与 back-$tag/）；$notes"
}


stage_clipboard() {  # 协议里没有剪贴板消息：如实 DEFERRED，并给出「确实没有」的证据
  local hits
  hits=$(grep -rciI "session\.clipboard\|clipboard_set\|clipboard_get" "$REPO/protocol/schema" 2>/dev/null | awk -F: '{s+=$2} END{print s+0}')
  record "$DIR" clipboard DEFERRED "协议无实现：protocol/schema 里剪贴板消息命中 ${hits} 处（真值应为 0），能力位只有 capabilities 里的字符串 \"clipboard\""
}

stage_audio() {  # WSL2 没有 PulseAudio/PipeWire：如实 DEFERRED，不假装通过
  local ev="$OUT/audio-$1.log"
  {
    say "# 设备探测"
    (command -v pactl >/dev/null && pactl info) 2>&1 | head -3
    ls /dev/snd 2>&1 | head -3
    grep -m1 '^audio_backend' "$HLOG" || say "audio_backend 未打印"
  } > "$ev" 2>&1
  local reason="无设备"
  grep -q 'pipewire_not_implemented' "$ev" && reason="平台层未接（pipewire_not_implemented）+ WSL2 无 PulseAudio"
  record "$DIR" audio DEFERRED "$reason；证据 audio-$1.log"
}

stage_reconnect() {  # 主控端被 kill -9：宿主不崩、按住不放的键被抬起、第二会话可建
  local tag="$1"
  local name="nycd194-$tag-rel" before after
  xev -geometry 400x300+700+100 -name "$name" > "$OUT/xev-rel-$tag.log" 2>&1 &
  local xpid=$!
  sleep 1
  focus_window "$name"
  # 先把一个键按下去不放，再让脚本继续跑一串移动：会话被杀时这个键仍在「按着」的状态。
  {
    printf '{"kind":"Key","seq":0,"scan_code":29,"down":true}\n'
    local i
    for i in $(seq 1 400); do
      printf '{"kind":"MouseMove","seq":%d,"x_norm":%d,"y_norm":%d}\n' "$i" $((200 + i * 10)) $((200 + i * 9))
    done
  } > "$OUT/hold-$tag.ndjson"
  before=$(grep -o 'release_all=[0-9]*' "$HLOG" | tail -1 | cut -d= -f2)
  client_run --port 7812 --code "$CODE" --peer-tls-pin "$PIN" \
    --identity-dir "$(client_path "$OUT/id/client-$tag")" \
    --input-script "$(client_path "$OUT/hold-$tag.ndjson")" > "$OUT/reconnect-victim-$tag.log" 2>&1 &
  local vpid=$!
  sleep 1.2
  client_kill9 $vpid
  wait $vpid 2>/dev/null
  sleep 1.5
  local press release
  press=$(grep -c '^KeyPress event' "$OUT/xev-rel-$tag.log" 2>/dev/null)
  release=$(grep -c '^KeyRelease event' "$OUT/xev-rel-$tag.log" 2>/dev/null)
  client_run --port 7812 --code "$CODE" --peer-tls-pin "$PIN" \
    --identity-dir "$(client_path "$OUT/id/client-$tag")" --frames 10 \
    > "$OUT/reconnect-second-$tag.log" 2>&1
  local rc2=$?
  local frames2 alive
  frames2=$(field "$(grep -m1 '^video_rx' "$OUT/reconnect-second-$tag.log")" frames)
  # input_stats 是**每会话**的统计（pipeline 在会话里建），所以不能跨会话比大小；
  # 「归零」的判据是 X 服务器真的看到了那个键被抬起（下面 xev 的 1/1），这里只确认
  # 收尾那条 input_stats 真的打出来了（release_all ≥ 1 = 走了 ReleaseAll 出口）。
  after=$(grep -o 'release_all=[0-9]*' "$HLOG" | tail -1 | cut -d= -f2)
  alive=$(kill -0 "${HOST_PID:-0}" 2>/dev/null && echo yes || echo no)
  local verdict=FAIL
  if [ "$alive" = yes ] && [ $rc2 -eq 0 ] && [ "${frames2:-0}" -ge 10 ] \
     && [ "${press:-0}" -ge 1 ] && [ "${release:-0}" -ge 1 ] && [ "${after:-0}" -ge 1 ]; then
    verdict=PASS
  fi
  kill $xpid 2>/dev/null; wait $xpid 2>/dev/null
  record "$DIR" reconnect "$verdict" "宿主存活=$alive；第二会话 frames=$frames2；被杀前按住的 Ctrl 在 xev 里按下/抬起各 $press/$release 次；收尾 input_stats release_all=${after:-?}（会话级计数，kill 前打印的是 ${before:-?}）"
}

stage_resolution() {  # Xvfb 中途换成另一尺寸：宿主不崩、新会话给新尺寸帧、注入落点按新屏换算
  local tag="$1"
  local geo=1280x720 alive dims psnr loc verdict=FAIL
  xvfb_stop; sleep 0.5
  xvfb_start "$geo"
  paint_reference "$geo"
  ensure_reference "$tag-res" "$geo"
  alive=$(kill -0 "${HOST_PID:-0}" 2>/dev/null && echo yes || echo no)
  local frame="$OUT/frame-$tag-$geo.bmp" rc=1 attempt nonblack
  # X server 换尺寸之后，root 上的基准图有一次「看起来铺好了、采集里全是黑」，所以量完
  # 一帧要看 non_black：不足就重铺再量一次（最多两次），不拿黑帧当通过。
  for attempt in 1 2; do
    client_run --port 7812 --code "$CODE" --peer-tls-pin "$PIN" \
      --identity-dir "$(client_path "$OUT/id/client-$tag")" \
      --frames 30 --save-frame-last --save-frame "$(client_path "$frame")" \
      --reference-bmp "$(client_path "$WORK/ref-$geo.bmp")" > "$OUT/res-$tag.log" 2>&1
    rc=$?
    nonblack=$(field "$(grep -m1 '^video_quality' "$OUT/res-$tag.log")" non_black_ratio)
    awk -v q="${nonblack:-0}" 'BEGIN{exit !(q >= 0.9)}' && break
    say "  换尺寸后采到黑帧（non_black=${nonblack:-0}），重铺基准图再量一次"
    kill "${DISPLAY_PID:-0}" 2>/dev/null
    sleep 0.5
    display -immutable -window root "$WORK/ref-$geo.png" > "$OUT/display-$geo.log" 2>&1 &
    DISPLAY_PID=$!
    sleep 1.5
  done
  dims=$(python3 -c "
import sys
try:
    from PIL import Image
    print('%dx%d' % Image.open(sys.argv[1]).size)
except Exception:
    print('unreadable')
" "$frame" 2>/dev/null)
  psnr=$(grep -m1 '^video_quality' "$OUT/res-$tag.log" | sed -n 's/.*psnr_y_db=\([0-9.]*\).*/\1/p')
  # 注入也要跟着重开：x_norm=2500 在 1280x720 上应落在 (320,180)，原样透传会得到 2500。
  printf '{"kind":"MouseMove","seq":0,"x_norm":2500,"y_norm":2500}\n' > "$OUT/res-$tag.ndjson"
  client_run --port 7812 --code "$CODE" --peer-tls-pin "$PIN" \
    --identity-dir "$(client_path "$OUT/id/client-$tag")" \
    --input-script "$(client_path "$OUT/res-$tag.ndjson")" > "$OUT/res-input-$tag.log" 2>&1
  loc=$(xdotool getmouselocation 2>/dev/null | sed 's/ screen.*//')
  [ "$alive" = yes ] && [ $rc -eq 0 ] && [ "$dims" = "$geo" ] && [ "$loc" = "x:320 y:180" ] \
    && awk -v p="${psnr:-0}" -v pm="$PSNR_MIN" 'BEGIN{exit !(p>=pm)}' && verdict=PASS
  record "$DIR" resolution "$verdict" "Xvfb 1920x1080 → $geo（X server 重启）；宿主存活=$alive；帧尺寸=$dims psnr_y=${psnr}dB；注入 x_norm=2500 落在 ($loc)（res-$tag.log / res-input-$tag.log）"
}

# ===========================================================================
# 一个方向的完整流程
# ===========================================================================
run_direction() {  # $1 = l-l | w-l
  DIR="$1"
  case "$DIR" in
    l-l) KIND=linux; GEO=1920x1080 ;;
    w-l) KIND=windows; GEO=1920x1080
         [ -x "$WIN_CLIENT" ] || { say "跳过 w-l：缺 $WIN_CLIENT"; record "$DIR" tls FAIL "缺 Windows 主控端二进制"; return; }
         case "$WIN_TMP" in
           /mnt/[a-z]/*) ;;
           *) say "跳过 w-l：WIN_TMP=$WIN_TMP 不在 Windows 可访问的盘上（用 --work 指到 /mnt/c 或 /mnt/d）"
              record "$DIR" tls FAIL "WIN_TMP 不在 Windows 盘"; return ;;
         esac
         WIN_LAUNCHER="$WIN_TMP/win-client-$DIR.cmd"
         printf '@echo off\r\nset NYCDESK_ALLOW_INJECT=1\r\n"%s" %%*\r\n' \
           "$(wslpath -w "$WIN_CLIENT")" > "$WIN_LAUNCHER" ;;
    *) fatal "未知方向 $DIR" ;;
  esac
  say "=== 方向 $DIR（客户端 $KIND: $(client_bin)）==="
  xvfb_start "$GEO"
  paint_reference "$GEO"
  # --no-static-skip：静止桌面会被静态跳帧吃掉帧数，那样「300 帧」就变成了「首帧 + 几张」。
  # 文件上传落在本方向自己的目录（stage_file 用同一个路径）：两个方向之间不串文件。
  mkdir -p "$OUT/recv-$DIR"
  host_start "$DIR" --video --fps "$FPS" --no-static-skip --allow-input --allow-file-transfer \
    --file-recv-dir "$OUT/recv-$DIR"
  ensure_reference "$DIR" "$GEO"
  local stage
  for stage in tls video mouse keyboard text file; do
    "stage_$stage" "$DIR"
    say "  [$(verdict_of "$DIR" "$stage")] $stage"
  done
  # 文件：确认宿主收到的两份与源逐字节相同（上面 stage_file 已经断言过一遍，这里只在
  # 客户端方向换了发送方，双向的 sha 都在 stage_file 里算）
  stage_audio "$DIR"; say "  [$(verdict_of "$DIR" audio)] audio"
  stage_clipboard; say "  [$(verdict_of "$DIR" clipboard)] clipboard"
  stage_reconnect "$DIR"; say "  [$(verdict_of "$DIR" reconnect)] reconnect"
  stage_resolution "$DIR"; say "  [$(verdict_of "$DIR" resolution)] resolution"
  host_stop
  [ -n "${DISPLAY_PID:-}" ] && kill "$DISPLAY_PID" 2>/dev/null
  xvfb_stop
}

cleanup() {
  host_stop 2>/dev/null
  xvfb_stop 2>/dev/null
  [ -n "${DISPLAY_PID:-}" ] && kill "$DISPLAY_PID" 2>/dev/null
  if [ "$AUTO_WORK" = 1 ] && [ "${KEEP_WORK_DIR:-0}" != 1 ]; then
    rm -rf "$WORK"
  fi
}
trap cleanup EXIT

[ -x "$HOST_BIN" ] || fatal "缺 $HOST_BIN（先按 docs/linux-host.md §2 构建）"
[ -x "$CLIENT_BIN" ] || fatal "缺 $CLIENT_BIN"

for want in $DIRECTIONS; do
  run_direction "$want"
done

# --- 摘要 ------------------------------------------------------------------
say ""
say "方向 | TLS | 视频 | 鼠标 | 键盘 | 音频 | 文件 | 剪贴板 | 重连 | 分辨率"
for d in $DIRECTIONS; do
  say "$d | $(verdict_of "$d" tls) | $(verdict_of "$d" video) | $(verdict_of "$d" mouse) | $(verdict_of "$d" keyboard) | $(verdict_of "$d" audio) | $(verdict_of "$d" file) | $(verdict_of "$d" clipboard) | $(verdict_of "$d" reconnect) | $(verdict_of "$d" resolution)"
done
say ""
say "逐格证据："
for row in "${RESULTS[@]}"; do
  say "  $row"
done
if [ "$AUTO_WORK" = 1 ] && [ "${KEEP_WORK_DIR:-0}" != 1 ]; then
  say "产物目录：$OUT（临时目录，退出时清理；KEEP_WORK_DIR=1 可保留）"
else
  say "产物目录：$OUT"
fi

FAILS=0
for row in "${RESULTS[@]}"; do
  case "$row" in *"|FAIL|"*) FAILS=$((FAILS + 1));; esac
done
say "RESULT: $([ $FAILS -eq 0 ] && echo PASS || echo "FAIL（$FAILS 格）")"
[ $FAILS -eq 0 ]
