#!/usr/bin/env bash
# session.text（文本注入通道）端到端冒烟：真 host 进程 + 真 client 进程，loopback 闭环。
#
# 为什么需要这个脚本：`session.text` 此前只有单测覆盖，没有任何端到端手段——
# `--input-script` 走 DecodeInputEx，解不了 Text（字段集完全不同），所以 host 侧
# 虽然早有 `text_rx` 打印，却从来没有客户端能发出这条消息。I1/I2 因此只能算
# 「单测过、链路未验」。本脚本用 `--text-script` 把这条链路真正跑通。
#
# 验的四件事（每一件都是单测覆盖不到、只能靠真进程确认的）：
#   1. 协议编码/解码往返：client 编码的 JSON 被 host 的 DecodeText 接受；
#   2. **字节长度**：host 打印的 len 是 UTF-8 字节数而非字符数（"你好"=6，不是 2）；
#   3. seq 独立与单调：夹具里全写 seq=0，client 必须按出现顺序自动补 0/1/2/3，
#      而不是沿用 input 的 seq——共用会让文本把输入 seq 窗口推高，后续输入被判 stale；
#   4. replace_len 透传：回改用例必须原样抵达 host。
#
# 为什么必须 --echo-only：自动化绝不能劫持真实鼠标键盘。echo-only 下注入后端不存在，
# host 会打印「文本注入被拒绝（NotSupported）」——这不是失败，恰恰证明
# `InputBackend::Text` 的默认 NotSupported 兜底按设计工作（未实现的平台不会静默吞掉）。
#
# 用法（仓库根）：
#   bash tools/test/smoke-text-e2e.sh
# 退出码：0 = PASS；1 = FAIL；2 = 环境错误（缺 exe）。

set -u

REPO_ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
BUILD_DIR="${NYCDESK_WIN_MEDIA_BUILD_DIR:-$REPO_ROOT/build/win_media}"
HOST_EXE="$BUILD_DIR/nycdesk_host.exe"
CLIENT_EXE="$BUILD_DIR/nycdesk_client.exe"

if [[ ! -f "$HOST_EXE" ]]; then
  echo "FAIL: 找不到宿主编译产物 $HOST_EXE（先 bash tools/build/build_win_media.sh）" >&2
  exit 2
fi
if [[ ! -f "$CLIENT_EXE" ]]; then
  echo "FAIL: 找不到客户端编译产物 $CLIENT_EXE（先 bash tools/build/build_win_media.sh）" >&2
  exit 2
fi

LOG_DIR="${TMPDIR:-/tmp}/nycdesk-text-e2e-$$"
mkdir -p "$LOG_DIR"
HOST_LOG="$LOG_DIR/host.log"
CLIENT_LOG="$LOG_DIR/client.log"
FIXTURE="$LOG_DIR/text.ndjson"

cleanup() {
  if [[ -n "${HOST_PID:-}" ]] && kill -0 "$HOST_PID" 2>/dev/null; then
    kill "$HOST_PID" 2>/dev/null || true
    wait "$HOST_PID" 2>/dev/null || true
  fi
}
trap cleanup EXIT

# 夹具四行覆盖四类场景。seq 全写 0：client 必须自动补单调值（见脚本头 #3）。
# replace_len=1 那一行验证「输入法回改」字段透传（见 #4）。
cat > "$FIXTURE" <<'EOF'
# 纯 ASCII：len 应为 5（字节数）
{"text":"hello","seq":0}
# 纯中文：UTF-8 各 3 字节，len 应为 6 而不是 2
{"text":"你好","seq":0}
# 回改：replace_len 必须原样抵达 host
{"text":"世界","seq":0,"replace_len":1}
# 中英混合：len 应为 5（1 + 3 + 1）
{"text":"a你b","seq":0}
EOF

# 固定高位端口而不是 0：host 的 --print-port 需要读第一行，用后台 & + 轮询日志
# 比读管道简单，且端口冲突时立刻失败而不是静默挂住。
PORT=38261
while (echo > "/dev/tcp/127.0.0.1/$PORT") 2>/dev/null; do
  PORT=$((PORT + 1))
  if [[ $PORT -gt 38300 ]]; then
    echo "FAIL: 找不到空闲端口（38261..38300 全占）" >&2
    exit 2
  fi
done

"$HOST_EXE" --listen "127.0.0.1:$PORT" --echo-input --echo-only --max-messages 40 \
  --allow-unauthenticated \
  > "$HOST_LOG" 2>&1 &
HOST_PID=$!

# 等 host 真正开始监听：日志里出现 "port=" 即为就绪信号（会话 TLS 的 spki_pin 在 stderr，
# 同一份日志里也有，客户端拿它做 --peer-tls-pin）。
for _ in $(seq 1 100); do
  if grep -q '^port=' "$HOST_LOG" 2>/dev/null && grep -q 'spki_pin=' "$HOST_LOG" 2>/dev/null; then
    break
  fi
  if ! kill -0 "$HOST_PID" 2>/dev/null; then
    echo "FAIL: host 在就绪前退出" >&2
    cat "$HOST_LOG" >&2
    exit 1
  fi
  sleep 0.05
done
if ! grep -q '^port=' "$HOST_LOG" 2>/dev/null; then
  echo "FAIL: 5s 内 host 未打印 port=" >&2
  cat "$HOST_LOG" >&2
  exit 1
fi

HOST_PIN="$(grep -o 'spki_pin=[0-9a-f]*' "$HOST_LOG" | head -1 | cut -d= -f2)"
if [ -z "$HOST_PIN" ]; then
  echo "FAIL: host 没有打印会话 TLS pin（spki_pin=）" >&2
  cat "$HOST_LOG" >&2
  exit 1
fi

if ! "$CLIENT_EXE" --host 127.0.0.1 --port "$PORT" \
     --text-script "$FIXTURE" --timeout-ms 8000 --peer-tls-pin "$HOST_PIN" > "$CLIENT_LOG" 2>&1; then
  echo "FAIL: client 退出码非 0" >&2
  cat "$CLIENT_LOG" >&2
  exit 1
fi

# 等 host 处理完 Bye 自然退出（它收到 Bye 就会收尾）。
for _ in $(seq 1 200); do
  kill -0 "$HOST_PID" 2>/dev/null || break
  sleep 0.05
done

FAILURES=0
# ok 语义是「通过=1」。刻意不用 `check name $?` 直接传 shell 的返回值——shell 里
# 0 才是成功，1 是失败，与这里的语义正好相反，传错一次会让所有断言静默反转。
check() {
  local name="$1" ok="$2" detail="$3"
  if [[ "$ok" == "1" ]]; then
    echo "PASS $name"
  else
    echo "FAIL $name — $detail"
    FAILURES=$((FAILURES + 1))
  fi
}

# 把「命令成功」翻译成 check 的 1/0 语义。注意：调用方**不要**再追加
# `&& echo 1 || echo 0`——本函数本身就是干这个的，叠加会让输出变成两行，
# 使 "$ok" 永远不等于 "1"，所有断言静默失败（这个坑我踩过一次）。
ok_if() { if "$@" >/dev/null 2>&1; then echo 1; else echo 0; fi; }

# 1) client 自己认为四行都发出去了。
#    注意 lines 统计的是文件总行数（含 # 注释行），夹具是 4 条注释 + 4 条 JSON = 8。
#    断言只看 sent/failed：真正关心的是「四条都发出去了、一条没败」。
check "client 发出 4 条文本，0 条失败" \
  "$(ok_if grep -qF '"sent":4,"failed":0' "$CLIENT_LOG")" \
  "$(grep text_script "$CLIENT_LOG" || echo '(无 text_script 行)')"

# 2) host 收到 4 条 text_rx（这才是「链路真的通了」的证据）。
RX_COUNT=$(grep -c '^text_rx ' "$HOST_LOG" || true)
check "host 收到 4 条 text_rx" "$([[ "$RX_COUNT" == "4" ]] && echo 1 || echo 0)" "实际 $RX_COUNT 条"

# 3) 字节长度：中文是 3 字节/字，验证 len 不是字符数。
check "中文按 UTF-8 字节计长（你好=6）" \
  "$(ok_if grep -q '^text_rx seq=1 len=6 replace_len=0' "$HOST_LOG")" \
  "$(grep 'seq=1 ' "$HOST_LOG" || echo '(缺失)')"

check "中英混合计长（a你b=5）" \
  "$(ok_if grep -q '^text_rx seq=3 len=5 replace_len=0' "$HOST_LOG")" \
  "$(grep 'seq=3 ' "$HOST_LOG" || echo '(缺失)')"

# 4) replace_len 透传。
check "replace_len 透传" \
  "$(ok_if grep -q '^text_rx seq=2 len=6 replace_len=1' "$HOST_LOG")" \
  "$(grep 'seq=2 ' "$HOST_LOG" || echo '(缺失)')"

# 5) seq 自动补单调值：夹具全写 0，host 必须看到 0/1/2/3。
SEQ_OK=1
for expected in 0 1 2 3; do
  grep -q "^text_rx seq=$expected " "$HOST_LOG" || SEQ_OK=0
done
check "seq 自动补为 0/1/2/3 单调" "$SEQ_OK" "$(grep '^text_rx ' "$HOST_LOG" | head -4 | tr '\n' ' ')"

# 6) echo-only 下注入后端不存在，必须是 NotSupported 而不是静默吞掉或崩溃。
#    这条断言的是「未实现平台有明确回退」这个设计约束，不是失败。
check "echo-only 下文本注入显式回退 NotSupported" \
  "$(ok_if grep -q '文本注入被拒绝（NotSupported）' "$HOST_LOG")" \
  "$(grep -c 'NotSupported' "$HOST_LOG" || echo 0) 次"

# 7) 文本不得污染输入通道的统计：applied 只该算那 1 条收尾 ReleaseAll。
check "文本不占用 input 的 seq/applied" \
  "$(ok_if grep -q 'applied=1 dropped_stale=0' "$HOST_LOG")" \
  "$(grep 'input_stats' "$HOST_LOG" || echo '(缺失)')"

# 8) Q1 注入失败可观测：host 必须把 stats **推给主控端**（而不只是打日志），
#    client 必须真的收到并打印出来。这是这条新消息唯一的端到端证据。
STATS_COUNT=$(grep -c '^{"input_stats":' "$CLIENT_LOG" || true)
check "client 收到 host 推送的 input_stats" "$([[ "$STATS_COUNT" -ge 4 ]] && echo 1 || echo 0)" \
  "实际 $STATS_COUNT 条（4 条文本应各推一条）"

# 9) echo-only 下没有注入后端，文本必然被拒 → text_rejected 必须单调递增到 4。
#    这条断言证明 counter 语义正确：不是「有没有失败」而是「失败了几次」。
grep -q '"text_rejected":4' "$CLIENT_LOG"
check "text_rejected 递增到 4（echo-only 无注入后端）" \
  "$(ok_if grep -q '"text_rejected":4' "$CLIENT_LOG")" \
  "$(grep -o '"text_rejected":[0-9]*' "$CLIENT_LOG" | tail -1 || echo '(缺失)')"

# 10) 反证：stats 推送**不能**被 client 当成解码失败的 Input 计入 undecodable。
#     这个坑很隐蔽——SessionClient 的 DrainInputs 若不做 stats 识别，会把它们
#     算成 undecodable，让自检的 mismatches 断言假红。
grep -q '"undecodable"' "$CLIENT_LOG" && UNDECODABLE_FAIL=1 || UNDECODABLE_FAIL=0
check "stats 推送未被误计为 undecodable" "$([[ "$UNDECODABLE_FAIL" == "0" ]] && echo 1 || echo 0)" \
  "$(grep -o '"undecodable":[0-9]*' "$CLIENT_LOG" | head -1 || echo '(无 undecodable 输出，符合预期)')"

echo
if [[ "$FAILURES" == "0" ]]; then
  echo "PASS: session.text 端到端闭环（日志：$LOG_DIR）"
  exit 0
fi
echo "FAIL: $FAILURES 项断言失败（日志：$LOG_DIR）" >&2
echo "--- host ---" >&2
cat "$HOST_LOG" >&2
echo "--- client ---" >&2
cat "$CLIENT_LOG" >&2
exit 1
