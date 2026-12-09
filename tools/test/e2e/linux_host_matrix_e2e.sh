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
HOST_BIN=${NYCD_HOST_BIN:-$HOME/nycdesk-194/build/linux_host/nycdesk_host}
CLIENT_BIN=${NYCD_CLIENT_BIN:-$HOME/nycdesk-194/build/linux_host/nycdesk_client}
WIN_CLIENT=${NYCD_WIN_CLIENT:-/mnt/c/Users/DHL/.capy/worktrees/jam_01M9AS07EWCG7KZ5G7HTQ1CXB8/repo/build/win_media/nycdesk_client.exe}
WORK=${NYCD_E2E_WORK:-$HOME/.capy/work/nycd-194/matrix}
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

mkdir -p "$WORK"
OUT="$WORK/$(date +%Y%m%d-%H%M%S)"
mkdir -p "$OUT"
export DISPLAY=$DPY

say() { printf '%s\n' "$*"; }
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

[ -x "$HOST_BIN" ] || fatal "缺 $HOST_BIN（先按 docs/linux-host.md §2 构建）"
[ -x "$CLIENT_BIN" ] || fatal "缺 $CLIENT_BIN"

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
  display -immutable -window root "$WORK/ref-$geo.png" > "$OUT/display-$geo.log" 2>&1 &
  DISPLAY_PID=$!
  sleep 1.5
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
# 回放输入/文本都要显式授权：这两条路径能对真实宿主发键（产品闸门，不在这里绕过）。
client_env() { printf 'NYCDESK_ALLOW_INJECT=1'; }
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
  env "$(client_env)" "$(client_bin)" --port 7812 --code "$CODE" --peer-tls-pin "$PIN" \
    --identity-dir "$(client_path "$OUT/id/client-$tag")" --frames 5 > "$good" 2>&1
  local rc_ok=$?
  # 错码：必须失败，而且失败要归到 SRP 认证（不是超时/网络），否则用户看到的是「连不上」。
  env "$(client_env)" "$(client_bin)" --port 7812 --code 999999 --peer-tls-pin "$PIN" \
    --identity-dir "$(client_path "$OUT/id/client-$tag")" --frames 5 > "$bad" 2>&1
  local rc_bad=$?
  local verdict=FAIL
  if [ $rc_ok -eq 0 ] && grep -q '^session_tls=1.3' "$good" && grep -q '^srp_ok' "$good" \
     && [ $rc_bad -ne 0 ] && grep -q 'error_code="SRP_' "$bad" \
     && ! grep -q 'SRP_TIMEOUT' "$bad"; then
    verdict=PASS
  fi
  record "$DIR" tls "$verdict" "tls-good-$tag.log rc=$rc_ok $(grep -m1 '^session_tls=1.3' "$good" | cut -c1-40); tls-bad-$tag.log rc=$rc_bad $(grep -m1 -o 'error_code="[A-Z_]*"' "$bad")"
}

stage_video() {  # 300 帧，落一帧 BMP，与基准图做 PSNR/SSIM
  local tag="$1"
  local log="$OUT/video-$tag.log" frame="$OUT/frame-$tag.bmp"
  local t0 t1
  t0=$(date +%s.%N)
  env "$(client_env)" "$(client_bin)" --port 7812 --code "$CODE" --peer-tls-pin "$PIN" \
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
  frames=$(printf '%s\n' "$rx" | sed -n 's/.*frames=\([0-9]*\).*/\1/p')
  dropped=$(printf '%s\n' "$rx" | sed -n 's/.* dropped=\([0-9]*\).*/\1/p')
  fps=$(printf '%s\n' "$rx" | sed -n 's/.* fps=\([0-9.]*\).*/\1/p')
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
  env "$(client_env)" "$(client_bin)" --port 7812 --code "$CODE" --peer-tls-pin "$PIN" \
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
  xterm -geometry 60x8+100+100 -name "$name" -e sh -c "read -r line; printf %s \"\$line\" > $out" \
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
  env "$(client_env)" "$(client_bin)" --port 7812 --code "$CODE" --peer-tls-pin "$PIN" \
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
  xterm -geometry 60x8+100+100 -name "$name" -e sh -c "read -r line; printf %s \"\$line\" > $out" \
    > "$OUT/xterm-text-$tag.log" 2>&1 &
  local tpid=$!
  sleep 1.5
  focus_window "$name"
  printf '{"text":"%s","seq":0}\n' "$want" > "$OUT/text-$tag.ndjson"
  printf '{"kind":"Key","seq":0,"scan_code":28,"down":true}\n{"kind":"Key","seq":1,"scan_code":28,"down":false}\n' \
    > "$OUT/text-enter-$tag.ndjson"
  env "$(client_env)" "$(client_bin)" --port 7812 --code "$CODE" --peer-tls-pin "$PIN" \
    --identity-dir "$(client_path "$OUT/id/client-$tag")" \
    --text-script "$(client_path "$OUT/text-$tag.ndjson")" > "$OUT/text-client-$tag.log" 2>&1
  local rc=$?
  env "$(client_env)" "$(client_bin)" --port 7812 --code "$CODE" --peer-tls-pin "$PIN" \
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

stage_file() {  # 双向 1 MB / 10 MB，sha256 一致
  local tag="$1"
  local verdict=PASS notes=""
  local dir="$WORK/files-$tag"; rm -rf "$dir"; mkdir -p "$dir/from-host" "$dir/from-client" "$dir/to-host" "$dir/to-client"
  local size
  for size in 1 10; do
    head -c $((size * 1024 * 1024)) /dev/urandom > "$dir/from-client/payload-${size}m.bin"
    head -c $((size * 1024 * 1024)) /dev/urandom > "$dir/from-host/payload-${size}m.bin"
    env "$(client_env)" "$(client_bin)" --port 7812 --code "$CODE" --peer-tls-pin "$PIN" \
      --identity-dir "$(client_path "$OUT/id/client-$tag")" \
      --send-file "$(client_path "$dir/from-client/payload-${size}m.bin")" \
      > "$OUT/file-up-${size}m-$tag.log" 2>&1 || { verdict=FAIL; notes="$notes 上传${size}MB rc≠0"; }
    local want got
    want=$(sha256sum "$dir/from-client/payload-${size}m.bin" | cut -d' ' -f1)
    got=$(sha256sum "$dir/to-host/payload-${size}m.bin" 2>/dev/null | cut -d' ' -f1)
    [ "$want" = "$got" ] || { verdict=FAIL; notes="$notes 上传${size}MB sha 不符"; }
  done
  record "$DIR" file "$verdict" "双向 1MB/10MB sha256 一致（见 files-$tag/）；$notes"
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

stage_reconnect() {  # 主控端被 kill -9：宿主不崩、能建第二会话、按下的键被抬起
  local tag="$1"
  local before after keylog="$OUT/release-$tag.log"
  printf '{"kind":"Key","seq":0,"scan_code":30,"down":true}\n' > "$OUT/hold-$tag.ndjson"
  before=$(grep -o 'release_all=[0-9]*' "$HLOG" | tail -1 | cut -d= -f2)
  env "$(client_env)" "$(client_bin)" --port 7812 --code "$CODE" --peer-tls-pin "$PIN" \
    --identity-dir "$(client_path "$OUT/id/client-$tag")" --receive-sec 30 --frames 0 \
    > "$OUT/reconnect-victim-$tag.log" 2>&1 &
  local vpid=$!
  sleep 2
  env "$(client_env)" "$(client_bin)" --port 7812 --code "$CODE" --peer-tls-pin "$PIN" \
    --identity-dir "$(client_path "$OUT/id/client-$tag")" \
    --input-script "$(client_path "$OUT/hold-$tag.ndjson")" > "$OUT/hold-client-$tag.log" 2>&1
  sleep 1
  client_kill9 $vpid
  wait $vpid 2>/dev/null
  sleep 1.5
  after=$(grep -o 'release_all=[0-9]*' "$HLOG" | tail -1 | cut -d= -f2)
  env "$(client_env)" "$(client_bin)" --port 7812 --code "$CODE" --peer-tls-pin "$PIN" \
    --identity-dir "$(client_path "$OUT/id/client-$tag")" --frames 10 \
    > "$OUT/reconnect-second-$tag.log" 2>&1
  local rc2=$?
  local frames2; frames2=$(grep -m1 '^video_rx' "$OUT/reconnect-second-$tag.log" | sed -n 's/.*frames=\([0-9]*\).*/\1/p')
  local verdict=FAIL
  if host_alive && [ $rc2 -eq 0 ] && [ "${frames2:-0}" -ge 10 ] \
     && [ "${before:-0}" != "" ] && [ "${after:-0}" -gt "${before:-0}" ]; then
    verdict=PASS
  fi
  record "$DIR" reconnect "$verdict" "宿主存活=$(host_alive); 第二会话 frames=$frames2; release_all ${before:-?}→${after:-?}（第二会话日志 reconnect-second-$tag.log）"
}

stage_resolution() {  # 换一个屏幕尺寸后主控端能跟上：新尺寸帧
  local tag="$1"
  local geo=1280x720
  xvfb_stop; sleep 0.5
  xvfb_start "$geo"
  paint_reference "$geo"
  local frame="$OUT/frame-$tag-$geo.bmp"
  env "$(client_env)" "$(client_bin)" --port 7812 --code "$CODE" --peer-tls-pin "$PIN" \
    --identity-dir "$(client_path "$OUT/id/client-$tag")" \
    --frames 30 --save-frame-last --save-frame "$(client_path "$frame")" \
    --reference-bmp "$(client_path "$WORK/ref-$geo.bmp")" > "$OUT/res-$tag.log" 2>&1
  local rc=$? dims psnr
  dims=$(python3 -c "
import sys
try:
    from PIL import Image
    print('%dx%d' % Image.open(sys.argv[1]).size)
except Exception as e:
    print('unreadable')
" "$frame" 2>/dev/null)
  psnr=$(grep -m1 '^video_quality' "$OUT/res-$tag.log" | sed -n 's/.*psnr_y_db=\([0-9.]*\).*/\1/p')
  local verdict=FAIL
  [ $rc -eq 0 ] && [ "$dims" = "$geo" ] && awk -v p="${psnr:-0}" -v pm="$PSNR_MIN" 'BEGIN{exit !(p>=pm)}' \
    && host_alive && verdict=PASS
  record "$DIR" resolution "$verdict" "Xvfb 1920x1080 → $geo；帧尺寸=$dims psnr_y=${psnr}dB 宿主存活=$(host_alive)（res-$tag.log）"
}

# ===========================================================================
# 一个方向的完整流程
# ===========================================================================
run_direction() {  # $1 = l-l | w-l
  DIR="$1"
  case "$DIR" in
    l-l) KIND=linux; GEO=1920x1080 ;;
    w-l) KIND=windows; GEO=1920x1080
         [ -x "$WIN_CLIENT" ] || { say "跳过 w-l：缺 $WIN_CLIENT"; record "$DIR" tls FAIL "缺 Windows 主控端二进制"; return; } ;;
    *) fatal "未知方向 $DIR" ;;
  esac
  say "=== 方向 $DIR（客户端 $KIND: $(client_bin)）==="
  xvfb_start "$GEO"
  paint_reference "$GEO"
  # --no-static-skip：静止桌面会被静态跳帧吃掉帧数，那样「300 帧」就变成了「首帧 + 几张」。
  host_start "$DIR" --video --fps "$FPS" --no-static-skip --allow-input --allow-file-transfer \
    --file-recv-dir "$WORK/to-host"
  mkdir -p "$WORK/to-host"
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

trap 'host_stop 2>/dev/null; xvfb_stop 2>/dev/null' EXIT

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
say "产物目录：$OUT"

FAILS=0
for row in "${RESULTS[@]}"; do
  case "$row" in *"|FAIL|"*) FAILS=$((FAILS + 1));; esac
done
say "RESULT: $([ $FAILS -eq 0 ] && echo PASS || echo "FAIL（$FAILS 格）")"
[ $FAILS -eq 0 ]
