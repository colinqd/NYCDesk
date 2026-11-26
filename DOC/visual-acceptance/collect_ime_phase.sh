#!/usr/bin/env bash
# V-A-05 中文输入法上屏（I4）采集 —— 分阶段版。
#
# 为什么要有阶段参数：受控端 host 是前台进程，Bash 调用结束即被回收（项目已知约束），
# 而「唤起输入法 → 敲拼音 → 选词 → 看是否上屏」需要多轮看图才能决定下一步坐标。
# 因此每个阶段都在**单次调用内**完成「建链 → 手机操作 → 截图 → 拆链」，
# 阶段之间只靠磁盘上的 png 与记事本里已注入的文字衔接。
#
# 用法: collect_ime_phase.sh <标签> <阶段>
#   阶段 probe : 连接后 dump UI，找出「键盘输入」框与输入法键位坐标
#   A         : 连接后点输入框唤起键盘，截图（看键盘是否弹出、覆盖多少）
#   B         : 连接后点输入框、敲拼音 n i h a o，截图（看候选词）
#   C         : 连接后点输入框、敲拼音、点第一个候选，截图手机 + 截记事本（看是否上屏）
set -u

LABEL="$1"; PHASE="$2"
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
taskkill //F //IM signaling-visual.exe >/dev/null 2>&1
sleep 1
adb connect "$DEV" >/dev/null 2>&1

"$SIG" --listen "0.0.0.0:$SIGPORT" --tls-cert "$TLS/server.pem" --tls-key "$TLS/server.key" \
       --log-level info > "$CALLER/$LABEL-sig.log" 2>&1 &
SIGPID=$!
for _ in $(seq 1 40); do
  netstat -ano 2>/dev/null | grep -q ":$SIGPORT .*LISTENING" && break
  sleep 0.25
done

# 无 --stimulus-bmp → 采真实桌面（host main.cpp:313）；无 --require-code → 不做会话 SRP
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
  echo "!! 未取到 pair_code"; cat "$CALLER/$LABEL-host.log"
  kill "$HPID" 2>/dev/null; kill "$SIGPID" 2>/dev/null; exit 1
fi
echo "[$PHASE] pair_code=$PAIRCODE"

adb -s "$DEV" shell am force-stop com.nycdesk.app >/dev/null 2>&1
sleep 0.5
adb -s "$DEV" shell am start -n com.nycdesk.app/.MainActivity \
  --es host "$LANIP" --ei port "$SIGPORT" --es code "$PAIRCODE" --es pin "$PIN" >/dev/null 2>&1
sleep 3
adb -s "$DEV" shell input tap 314 1630 >/dev/null 2>&1     # 「连接」

# 等首帧：host 侧出现 video_tx 或 capture 已就绪
for _ in $(seq 1 60); do
  grep -qE "video_tx|capture_level=gdi" "$CALLER/$LABEL-host.log" 2>/dev/null && break
  sleep 0.5
done
sleep 4
adb -s "$DEV" exec-out screencap -p > "$CALLER/img/$LABEL-$PHASE-0conn.png" 2>/dev/null

case "$PHASE" in
  probe)
    adb -s "$DEV" shell uiautomator dump /sdcard/ui.xml >/dev/null 2>&1
    adb -s "$DEV" shell cat /sdcard/ui.xml > "$CALLER/$LABEL-ui.xml" 2>/dev/null
    echo "ui bytes: $(wc -c < "$CALLER/$LABEL-ui.xml")"
    ;;
  A)
    adb -s "$DEV" shell input tap "${KBFIELD_X:-540}" "${KBFIELD_Y:-1820}" >/dev/null 2>&1
    sleep 2
    adb -s "$DEV" exec-out screencap -p > "$CALLER/img/$LABEL-A-kb.png" 2>/dev/null
    ;;
  B)
    adb -s "$DEV" shell input tap "${KBFIELD_X:-540}" "${KBFIELD_Y:-1820}" >/dev/null 2>&1
    sleep 2
    for k in $KEYS; do
      adb -s "$DEV" shell input tap $k >/dev/null 2>&1
      sleep 0.4
    done
    sleep 1
    adb -s "$DEV" exec-out screencap -p > "$CALLER/img/$LABEL-B-pinyin.png" 2>/dev/null
    ;;
  C)
    adb -s "$DEV" shell input tap "${KBFIELD_X:-540}" "${KBFIELD_Y:-1820}" >/dev/null 2>&1
    sleep 2
    for k in $KEYS; do
      adb -s "$DEV" shell input tap $k >/dev/null 2>&1
      sleep 0.4
    done
    sleep 1
    adb -s "$DEV" exec-out screencap -p > "$CALLER/img/$LABEL-C-cand.png" 2>/dev/null
    adb -s "$DEV" shell input tap "${CAND_X:-200}" "${CAND_Y:-1600}" >/dev/null 2>&1
    sleep 2
    adb -s "$DEV" exec-out screencap -p > "$CALLER/img/$LABEL-C-after.png" 2>/dev/null
    echo "--- text_rx ---"; grep -E "text_rx|input_rx" "$CALLER/$LABEL-host.log" | tail -20
    ;;
  D)
    # 先把页面滚到底：输入框在整页最下方，不滚动的话它被截在屏幕外（band 直接顶到 2399）。
    # 在右侧空白区滑动（x=1020），避免落在中间那块输入采集板上——那会触发远端点击/拖动。
    for _ in 1 2 3; do
      adb -s "$DEV" shell input swipe 1020 2200 1020 900 300 >/dev/null 2>&1
      sleep 0.6
    done
    sleep 1
    # 动态定位输入框：页面滚动位置每次不同，固定坐标会点在把手上。
    adb -s "$DEV" exec-out screencap -p > "$CALLER/img/$LABEL-D-locate.png" 2>/dev/null
    FIELD=$(python "$SCRIPT_DIR/find_ime_field.py" "$CALLER/img/$LABEL-D-locate.png" 2>/dev/null)
    echo "[D] field=$FIELD"
    FX=$(echo "$FIELD" | python -c "import json,sys;print(json.load(sys.stdin).get('x',540))" 2>/dev/null)
    FY=$(echo "$FIELD" | python -c "import json,sys;print(json.load(sys.stdin).get('y',2331))" 2>/dev/null)
    adb -s "$DEV" shell input tap "${FX:-540}" "${FY:-2331}" >/dev/null 2>&1
    sleep 2
    echo "[D] servedView=$(adb -s "$DEV" shell dumpsys input_method 2>/dev/null | grep -oE 'mServedView=android.widget.EditText' | head -1)"
    adb -s "$DEV" exec-out screencap -p > "$CALLER/img/$LABEL-D-kb.png" 2>/dev/null
    # 拼音走 input text：合成按键事件先进 IME，由 IME 组词，与真人敲键盘同一条路径
    adb -s "$DEV" shell input text "$PINYIN" >/dev/null 2>&1
    sleep 2
    adb -s "$DEV" exec-out screencap -p > "$CALLER/img/$LABEL-D-pinyin.png" 2>/dev/null
    echo "--- text_rx ---"; grep -E "text_rx" "$CALLER/$LABEL-host.log" | tail -10
    ;;
  H)
    # V-A-05 完整一轮：记事本作输入目标 + 真点九宫格 + 桌面侧取证。
    for _ in 1 2 3; do
      adb -s "$DEV" shell input swipe 1020 2200 1020 900 300 >/dev/null 2>&1
      sleep 0.6
    done
    sleep 1
    adb -s "$DEV" exec-out screencap -p > "$CALLER/img/$LABEL-H-locate.png" 2>/dev/null
    FIELD=$(python "$SCRIPT_DIR/find_ime_field.py" "$CALLER/img/$LABEL-H-locate.png" 2>/dev/null)
    FY=$(echo "$FIELD" | python -c "import json,sys;print(json.load(sys.stdin).get('y',1860))" 2>/dev/null)
    adb -s "$DEV" shell input tap 540 "${FY:-1860}" >/dev/null 2>&1
    sleep 2
    for _ in 1 2 3 4 5 6; do adb -s "$DEV" shell input tap 985 1833 >/dev/null 2>&1; sleep 0.2; done
    sleep 1
    # 必须在**点候选之前**聚焦记事本：host 的中文走 SendInput，是全局注入（打到当前
    # 前台窗口），不是"发给某个窗口"。两处踩过的坑：
    #   ① 把 focus 放在注入之后 → text_rx len=6 到了 host，记事本仍「0 个字符」；
    #   ② 用精确标题 "无标题 - Notepad" 匹配 → 记事本写过一次后标题变
    #      "*你好世界 - Notepad"，FindWindowW 永久失配，聚焦静默失败。
    # 所以按**类名**匹配（标题会随内容变），并且失败必须显式报错而不是 `|| true`。
    for k in "777 1833" "301 1833" "301 1833" "539 1674" "777 1833"; do
      adb -s "$DEV" shell input tap $k >/dev/null 2>&1
      sleep 0.45
    done
    sleep 2
    adb -s "$DEV" exec-out screencap -p > "$CALLER/img/$LABEL-H-cand.png" 2>/dev/null
    # 聚焦必须紧贴「点候选」这一刻：注入是在候选上屏的瞬间发生的。
    # 之前把 focus 放在敲拼音之前，中间隔了 4 秒多（5 次 adb tap + 截图），
    # 到真正注入时前台已经不是记事本 —— 表现是 text_rx 有、记事本 0 个字符。
    if ! python "$SCRIPT_DIR/focus_window.py" --class-name Notepad; then
      echo "[H] !! 无法把记事本置前台，本轮的中文注入结果不可信"
    fi
    sleep 0.4
    adb -s "$DEV" shell input tap "${CAND_X:-145}" "${CAND_Y:-1536}" >/dev/null 2>&1
    sleep 2
    adb -s "$DEV" exec-out screencap -p > "$CALLER/img/$LABEL-H-after.png" 2>/dev/null
    # 桌面侧取证：把记事本拉到前台，再截它的客户区（中文若注入成功就出现在这里）
    python "$SCRIPT_DIR/focus_window.py" --class-name Notepad >/dev/null 2>&1 || true
    sleep 1
    python "$SCRIPT_DIR/capture_window.py" --class-name Notepad --client 900x600 \
            --out "$CALLER/img/$LABEL-H-notepad.png" >/dev/null 2>&1 || true
    echo "--- text_rx/section ---"
    ;;
  G)
    # 中文拼音真机一轮（T9 九宫格）。
    #
    # 为什么不能用 input text：那是把字母**当成硬件按键事件**塞进去的，T9 输入法不把它
    # 当拼音串组词，于是输入框里留下裸 "nihao"、候选栏不出现中文（实测：已发送 10 /
    # 回显 10，说明全部走了 ASCII 按键通道，与方案要求的「中文走文本通道」不是一条路）。
    # 必须真的点九宫格按键，让 IME 组词，选词后才产生中文，从而触发 session.text。
    for _ in 1 2 3; do
      adb -s "$DEV" shell input swipe 1020 2200 1020 900 300 >/dev/null 2>&1
      sleep 0.6
    done
    sleep 1
    adb -s "$DEV" exec-out screencap -p > "$CALLER/img/$LABEL-G-locate.png" 2>/dev/null
    FIELD=$(python "$SCRIPT_DIR/find_ime_field.py" "$CALLER/img/$LABEL-G-locate.png" 2>/dev/null)
    FY=$(echo "$FIELD" | python -c "import json,sys;print(json.load(sys.stdin).get('y',1860))" 2>/dev/null)
    adb -s "$DEV" shell input tap 540 "${FY:-1860}" >/dev/null 2>&1
    sleep 2
    echo "[G] served=$(adb -s "$DEV" shell dumpsys input_method 2>/dev/null | grep -oE 'mServedView=android.widget.EditText' | head -1)"
    # 清空可能残留（退格键在第二行最右）
    for _ in 1 2 3 4 5 6; do adb -s "$DEV" shell input tap 985 1833 >/dev/null 2>&1; sleep 0.2; done
    sleep 1
    # n i h a o 的 T9 码是 6-4-4-2-6。键位由截图连通域实测量得（1080x2400）：
    #   第一行 y1603..1745: (301,1674)=1分词 (539,1674)=2ABC (777,1674)=3DEF
    #   第二行 y1762..1904: (301,1833)=4GHI (539,1833)=5JKL (777,1833)=6MNO
    #   第三行 y1921..2063: (301,1992)=7PQRS(539,1992)=8TUV (777,1992)=9WXYZ
    # 上一版误把首末键点在第一行 → 得到 3-4-4-2-3，输入法组出 "di'had"。
    for k in "777 1833" "301 1833" "301 1833" "539 1674" "777 1833"; do
      adb -s "$DEV" shell input tap $k >/dev/null 2>&1
      sleep 0.45
    done
    sleep 2
    adb -s "$DEV" exec-out screencap -p > "$CALLER/img/$LABEL-G-cand.png" 2>/dev/null
    # 第一个候选：候选栏实测 y1472..1600，首项文字在 x≈145
    adb -s "$DEV" shell input tap "${CAND_X:-145}" "${CAND_Y:-1536}" >/dev/null 2>&1
    sleep 3
    adb -s "$DEV" exec-out screencap -p > "$CALLER/img/$LABEL-G-after.png" 2>/dev/null
    echo "--- text_rx ---"; grep -E "text_rx" "$CALLER/$LABEL-host.log" | tail -10
    echo "--- input_stats ---"; grep -E "input_stats" "$CALLER/$LABEL-host.log" | tail -3
    ;;
  F)
    # 中文拼音一轮：滚到底 → 定位并聚焦 EditText → input text 送拼音字母 → 截候选
    # → 点第一个候选 → 截手机 + 等 host 的 text_rx。
    for _ in 1 2 3; do
      adb -s "$DEV" shell input swipe 1020 2200 1020 900 300 >/dev/null 2>&1
      sleep 0.6
    done
    sleep 1
    adb -s "$DEV" exec-out screencap -p > "$CALLER/img/$LABEL-F-locate.png" 2>/dev/null
    FIELD=$(python "$SCRIPT_DIR/find_ime_field.py" "$CALLER/img/$LABEL-F-locate.png" 2>/dev/null)
    FX=$(echo "$FIELD" | python -c "import json,sys;print(json.load(sys.stdin).get('x',540))" 2>/dev/null)
    FY=$(echo "$FIELD" | python -c "import json,sys;print(json.load(sys.stdin).get('y',1860))" 2>/dev/null)
    echo "[F] field=$FIELD -> tap $FX,$FY"
    adb -s "$DEV" shell input tap "${FX:-540}" "${FY:-1860}" >/dev/null 2>&1
    sleep 2
    echo "[F] served=$(adb -s "$DEV" shell dumpsys input_method 2>/dev/null | grep -oE 'mServedView=android.widget.EditText' | head -1)"
    adb -s "$DEV" shell input text "$PINYIN" >/dev/null 2>&1
    sleep 2
    adb -s "$DEV" exec-out screencap -p > "$CALLER/img/$LABEL-F-cand.png" 2>/dev/null
    if [ -n "${CAND_X:-}" ]; then
      adb -s "$DEV" shell input tap "$CAND_X" "$CAND_Y" >/dev/null 2>&1
      sleep 3
      adb -s "$DEV" exec-out screencap -p > "$CALLER/img/$LABEL-F-after.png" 2>/dev/null
    fi
    echo "--- text_rx ---"; grep -E "text_rx" "$CALLER/$LABEL-host.log" | tail -10
    echo "--- input_stats ---"; grep -E "input_stats" "$CALLER/$LABEL-host.log" | tail -3
    ;;
  K)
    # 后端身份判别：看鼠标注入是否真的动了本机光标。
    #
    # 已经确认：input_rx 收到了、Apply 返回 Ok、没有任何「输入被策略层拒绝」日志，
    # 但记事本 0 个字符。这两种情况的重合点是「后端返回 Ok 却什么也没干」，最可能是
    # host_runner.cpp:102 落到了 NullInputBackend（它的每个方法都直接 return Ok）。
    # 鼠标是最好的判据：真注入会让**本机光标**跳到映射后的坐标，Null 则原地不动。
    CUR="import ctypes,ctypes.wintypes as wt;p=wt.POINT();ctypes.windll.user32.GetCursorPos(ctypes.byref(p));print('cursor',p.x,p.y)"
    echo "[K] before: $(python -c "$CUR")"
    # 采​集板默认只发「按下」，不发移动；要发移动得先按上面那颗
    # 「按住左键（拖动窗口/拖选前按一下）」把左键按住，再在板上滑动。
    # 这样才有 MouseMove —— 鼠标移动是唯一能**在本机直接看到**的注入效果
    # （光标位置 GetCursorPos 可读），比"记事本有没有字"更靠下层。
    adb -s "$DEV" shell input tap 540 1255 >/dev/null 2>&1
    sleep 1
    echo "[K] after hold-left(540,1255): $(python -c "$CUR")"
    adb -s "$DEV" shell input swipe 300 1550 850 1800 700 >/dev/null 2>&1
    sleep 1
    echo "[K] after drag(300,1550->850,1800): $(python -c "$CUR")"
    adb -s "$DEV" exec-out screencap -p > "$CALLER/img/$LABEL-K-drag.png" 2>/dev/null
    adb -s "$DEV" exec-out screencap -p > "$CALLER/img/$LABEL-K-after.png" 2>/dev/null
    echo "--- input_rx kinds ---"
    grep -oE '"kind":"[A-Za-z]+"' "$CALLER/$LABEL-host.log" 2>/dev/null | sort | uniq -c
    echo "--- 拒绝日志 ---"
    grep -E "拒绝|失败" "$CALLER/$LABEL-host.log" 2>/dev/null | head -5
    ;;
  I)
    # ASCII 按键通道对照实验（判别 host 的 SendInput 是否整体失效）。
    #
    # 背景：中文一轮下来 text_rx len=6 到了 host、记事本却是「0 个字符」，而同样的
    # KEYEVENTF_UNICODE 事件由 python 手工发就能写进同一个记事本窗口。所以必须把
    # 「文本通道(Text)」和「按键通道(Key)」分开测：
    #   · 本阶段输入 "abc" —— TextDiffPlanner 对 ASCII 走**按键**（Key action），
    #     host 侧是 WinInput::Key 而非 WinInput::Text。
    #   · 若记事本出现 abc → host 的 SendInput 通路本身是好的，问题只在 Text 分支；
    #   · 若 abc 也不出现 → host 进程根本无法向该窗口注入，属 UIPI/桌面隔离一类。
    for _ in 1 2 3; do
      adb -s "$DEV" shell input swipe 1020 2200 1020 900 300 >/dev/null 2>&1
      sleep 0.6
    done
    sleep 1
    adb -s "$DEV" exec-out screencap -p > "$CALLER/img/$LABEL-I-locate.png" 2>/dev/null
    FIELD=$(python "$SCRIPT_DIR/find_ime_field.py" "$CALLER/img/$LABEL-I-locate.png" 2>/dev/null)
    FY=$(echo "$FIELD" | python -c "import json,sys;print(json.load(sys.stdin).get('y',1860))" 2>/dev/null)
    adb -s "$DEV" shell input tap 540 "${FY:-1860}" >/dev/null 2>&1
    sleep 2
    echo "[I] served=$(adb -s "$DEV" shell dumpsys input_method 2>/dev/null | grep -oE 'mServedView=android.widget.EditText' | head -1)"
    for _ in 1 2 3 4 5 6; do adb -s "$DEV" shell input tap 985 1833 >/dev/null 2>&1; sleep 0.2; done
    sleep 1
    if ! python "$SCRIPT_DIR/focus_window.py" --class-name Notepad; then
      echo "[I] !! 无法把记事本置前台，本轮结果不可信"
    fi
    sleep 0.4
    adb -s "$DEV" shell input text "abc" >/dev/null 2>&1
    sleep 2
    adb -s "$DEV" exec-out screencap -p > "$CALLER/img/$LABEL-I-after.png" 2>/dev/null
    python "$SCRIPT_DIR/focus_window.py" --class-name Notepad >/dev/null 2>&1 || true
    sleep 1
    python "$SCRIPT_DIR/capture_window.py" --class-name Notepad --client 900x600 \
            --out "$CALLER/img/$LABEL-I-notepad.png" >/dev/null 2>&1 || true
    echo "--- text_rx ---"; grep -E "text_rx" "$CALLER/$LABEL-host.log" | tail -5
    echo "--- input_rx (按键通道) ---"; grep -cE "input_rx" "$CALLER/$LABEL-host.log" 2>/dev/null
    ;;
  E)
    for _ in 1 2 3; do
      adb -s "$DEV" shell input swipe 1020 2200 1020 900 300 >/dev/null 2>&1
      sleep 0.6
    done
    sleep 1
    adb -s "$DEV" exec-out screencap -p > "$CALLER/img/$LABEL-E-locate.png" 2>/dev/null
    FIELD=$(python "$SCRIPT_DIR/find_ime_field.py" "$CALLER/img/$LABEL-E-locate.png" 2>/dev/null)
    FX=$(echo "$FIELD" | python -c "import json,sys;print(json.load(sys.stdin).get('x',540))" 2>/dev/null)
    FY=$(echo "$FIELD" | python -c "import json,sys;print(json.load(sys.stdin).get('y',2331))" 2>/dev/null)
    adb -s "$DEV" shell input tap "${FX:-540}" "${FY:-2331}" >/dev/null 2>&1
    sleep 2
    adb -s "$DEV" shell input text "$PINYIN" >/dev/null 2>&1
    sleep 2
    adb -s "$DEV" exec-out screencap -p > "$CALLER/img/$LABEL-E-cand.png" 2>/dev/null
    adb -s "$DEV" shell input tap "${CAND_X:-120}" "${CAND_Y:-1250}" >/dev/null 2>&1
    sleep 3
    adb -s "$DEV" exec-out screencap -p > "$CALLER/img/$LABEL-E-after.png" 2>/dev/null
    echo "--- text_rx ---"; grep -E "text_rx" "$CALLER/$LABEL-host.log" | tail -10
    echo "--- input_stats ---"; grep -E "input_stats" "$CALLER/$LABEL-host.log" | tail -3
    ;;
esac

echo "--- host tail ---"; tail -8 "$CALLER/$LABEL-host.log"
ls -la "$CALLER/img/$LABEL-$PHASE"*.png 2>/dev/null

kill "$HPID" 2>/dev/null; kill "$SIGPID" 2>/dev/null
sleep 0.5
taskkill //F //IM nycdesk_host.exe >/dev/null 2>&1
taskkill //F //IM signaling-visual.exe >/dev/null 2>&1
