#!/usr/bin/env bash
# 「装完给出的连接串与二维码」的回归测试：不需要解码器、不需要 root、不碰本机配置。
#
# 用法：bash tools/deploy/aws-ubuntu22/test-connect-string.sh
#
# 为什么要这份测试：`install-signaling.sh` 的 dry-run 与 `--print-connect` 是**唯一**会
# 把服务器地址告诉客户端的路径，而在它之前没有任何测试盯着它。这里钉四件事：
#   1. dry-run 退出 0，且同时给出服务器串、连接串、二维码块；
#   2. 二维码块的内容与服务器串一致（用 --digest 比对矩阵 SHA-256，不需要扫码器）；
#   3. `--print-connect` 的端口跟单元的 -listen 走、主机名跟证书 SAN 走（换配置就换串）；
#   4. 配置读不出来时**拒绝打印**而不是猜一个默认值。
#
# 证书是每次运行现生成的临时 CA + 叶子，全部落在 mktemp 目录里并在退出时删除
# （不在用户机器上留持久密钥：见 CREW「测试不许在用户机器上留持久状态」）。
set -uo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
INSTALLER="$HERE/install-signaling.sh"
QR="$HERE/connect-qr.py"
PASS=0
FAIL=0

ok() { PASS=$((PASS + 1)); printf 'PASS  %s\n' "$1"; }
bad() { FAIL=$((FAIL + 1)); printf 'FAIL  %s%s\n' "$1" "${2:+  ($2)}"; }

# Windows 上的 openssl / python 是原生程序，不认 /c/... 这种 POSIX 路径；转换成原生形式
# （tools/lib/native_path.sh）。
# shellcheck source=../../../lib/native_path.sh
. "$HERE/../../../tools/lib/native_path.sh"

# 去掉首尾的空白行（静默区）：安装脚本打印的块被后续文字截断，直接编码的输出带着尾部空行，
# 两边只有在「去掉静默区」后才可比 —— 比的是码的内容，不是排版留白。
normalize_qr() {
  awk '{ line[NR] = $0 }
       END { first = 1; while (first <= NR && line[first] ~ /^[[:space:]]*$/) first++
             last = NR; while (last >= first && line[last] ~ /^[[:space:]]*$/) last--
             for (i = first; i <= last; i++) print line[i] }'
}

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT INT TERM

command -v openssl >/dev/null 2>&1 || { echo "SKIP: 需要 openssl 生成测试证书" >&2; exit 0; }

# ---- 临时 PKI（叶子 + 签发 CA，与部署包同构：server.pem 第一张是叶子） ----
HOST="p3-test.example.com"
(
  cd "$TMP" || exit 1
  openssl req -x509 -newkey rsa:2048 -nodes -keyout ca.key -out ca.pem -days 1 \
    -subj "/CN=NYCDesk connect-string test CA" \
    -addext "basicConstraints=critical,CA:TRUE" -addext "keyUsage=critical,keyCertSign,cRLSign" >/dev/null 2>&1
  openssl req -newkey rsa:2048 -nodes -keyout server.key -out leaf.csr -subj "/CN=$HOST" >/dev/null 2>&1
  printf '%s\n' \
    "basicConstraints=critical,CA:FALSE" \
    "keyUsage=critical,digitalSignature,keyEncipherment" \
    "extendedKeyUsage=serverAuth" \
    "subjectAltName=DNS:$HOST,IP:127.0.0.1,DNS:localhost" > leaf.ext
  openssl x509 -req -in leaf.csr -CA ca.pem -CAkey ca.key -CAcreateserial -out leaf.pem -days 1 \
    -extfile leaf.ext >/dev/null 2>&1
  cat leaf.pem ca.pem > server.pem
) || { echo "SKIP: 临时证书生成失败" >&2; exit 0; }

for f in ca.pem server.key server.pem; do
  [ -s "$TMP/$f" ] || { echo "SKIP: 临时证书不完整（$f）" >&2; exit 0; }
done

# ---- 1/2. dry-run 的三样东西，且二维码内容 = 服务器串 ----
PORT=18443
DRY="$TMP/dry-run.out"
bash "$INSTALLER" "$HOST" "$PORT" --cert "$(native_path "$TMP/server.pem")" --key "$(native_path "$TMP/server.key")" --ca "$(native_path "$TMP/ca.pem")" \
  --dry-run > "$DRY" 2>"$TMP/dry-run.err"
RC=$?
if [ "$RC" -eq 0 ]; then ok "dry-run 退出码 0"; else bad "dry-run 退出码 $RC" "$(tail -n 2 "$TMP/dry-run.err")"; fi

if grep -qF "服务器串:  $HOST:$PORT" "$DRY"; then
  ok "dry-run 打印服务器串 $HOST:$PORT"
else
  bad "dry-run 没有服务器串 $HOST:$PORT" "$(grep -c '' "$DRY") 行输出"
fi
if grep -qF "<配对码>@$HOST:$PORT" "$DRY"; then
  ok "dry-run 打印连接串模板 <配对码>@$HOST:$PORT"
else
  bad "dry-run 没有连接串模板"
fi

# 二维码块：从「二维码（内容 = …）」下一行起到第一个空行为止。
QR_DECLARED="$(sed -n 's/^  二维码（内容 = \(.*\)）：$/\1/p' "$DRY" | head -n 1)"
if [ "$QR_DECLARED" = "$HOST:$PORT" ]; then
  ok "二维码标注的内容与服务器串一致"
else
  bad "二维码标注的内容是 '$QR_DECLARED'，期望 '$HOST:$PORT'"
fi
# 图的第一行是静默区（整行空白），所以「遇到空行就停」必须等到见过内容之后才生效。
QR_ROWS="$(awk '/^  二维码（内容 = /{inside=1; next}
                inside && NF>0 {seen=1; print; next}
                inside && seen && NF==0 {exit}' "$DRY" | wc -l)"
if [ "${QR_ROWS:-0}" -ge 9 ]; then
  ok "二维码块非空（$QR_ROWS 行）"
else
  bad "二维码块只有 ${QR_ROWS:-0} 行（渲染器没跑起来？）" "$(tail -n 2 "$TMP/dry-run.err")"
fi

# 安装脚本打出来的那张图，必须与「直接对同一个串编码」的结果逐字符相同。
# 用文本比对而不是扫码器：这条测试要在没有 zbar/zxing 的机器上也能跑；真正的解码验证
# 见 docs/signaling-deploy-runbook.md §13（用 zxing-cpp 把终端图还原成位图后解码）。
QR_PY=""
for cand in python3 python; do
  command -v "$cand" >/dev/null 2>&1 || continue
  "$cand" -c 'import sys; sys.exit(0 if sys.version_info >= (3, 6) else 1)' >/dev/null 2>&1 || continue
  QR_PY="$cand"
  break
done
if [ -n "$QR_PY" ]; then
  QR_FROM_INSTALL="$(awk '/^  二维码（内容 = /{inside=1; next}
                          inside && NF>0 {seen=1}
                          inside && seen && NF==0 {exit}
                          inside {sub(/^    /, ""); print}' "$DRY" | normalize_qr)"
  # 喂给 python 的路径要转成原生形式：Windows 的 python 不认 /c/...（与 install-signaling.sh 的
  # native_path 同一个坑）。
  # 不设 PYTHONIOENCODING：安装脚本继承的是本进程的环境，两边必须同一种渲染
  # （半块 vs ASCII 取决于控制台编码），否则比的是两种图的形状而不是码的内容。
  QR_DIRECT="$("$QR_PY" "$(native_path "$QR")" --text "$HOST:$PORT" 2>/dev/null | normalize_qr)"
  if [ -n "$QR_FROM_INSTALL" ] && [ "$QR_FROM_INSTALL" = "$QR_DIRECT" ]; then
    ok "安装脚本打的图 = 直接编码同一个串的结果"
  else
    bad "安装脚本打的图与直接编码不一致" "install=$(printf '%s' "$QR_FROM_INSTALL" | wc -l) 行 / direct=$(printf '%s' "$QR_DIRECT" | wc -l) 行"
  fi
  if "$QR_PY" "$(native_path "$QR")" --selftest >/dev/null 2>&1; then
    ok "connect-qr.py --selftest"
  else
    bad "connect-qr.py --selftest"
  fi
  # 编码器必须能拒绝超长输入，而不是画一张解不出来的图。
  LONG="$(printf 'a%.0s' $(seq 1 300))"
  if "$QR_PY" "$(native_path "$QR")" --text "$LONG" >/dev/null 2>&1; then
    bad "超长内容（300 字节）没有被拒绝"
  else
    ok "超长内容被拒绝（退出码非 0）"
  fi
else
  bad "找不到可用的 python，二维码相关断言无法执行"
fi

# ---- 3. --print-connect 跟配置走 ----
write_unit() {  # <path> <listen>
  cat > "$1" <<UNIT
[Unit]
Description=NYCDesk Signaling Server (test)

[Service]
ExecStart=/opt/nycdesk/signaling/bin/signaling-linux-amd64 -listen $2 -transport ndjson -require-tls
Restart=always
UNIT
}

write_unit "$TMP/unit-9443.service" "0.0.0.0:9443"
OUT="$(bash "$INSTALLER" --print-connect --unit "$TMP/unit-9443.service" --cert "$TMP/server.pem" 2>&1)"
if printf '%s' "$OUT" | grep -qF "服务器串:  $HOST:9443"; then
  ok "--print-connect 端口取自单元（9443），主机名取自证书 SAN"
else
  bad "--print-connect 没有按单元给出 $HOST:9443" "$(printf '%s' "$OUT" | head -n 4)"
fi

write_unit "$TMP/unit-6443.service" "0.0.0.0:6443"
OUT="$(bash "$INSTALLER" --print-connect --unit "$TMP/unit-6443.service" --cert "$TMP/server.pem" 2>&1)"
if printf '%s' "$OUT" | grep -qF "服务器串:  $HOST:6443"; then
  ok "换单元里的端口，打印的串跟着变（6443）"
else
  bad "端口没有跟着配置变"
fi

write_unit "$TMP/unit-v6.service" "[::]:7443"
OUT="$(bash "$INSTALLER" --print-connect --unit "$TMP/unit-v6.service" --cert "$TMP/server.pem" 2>&1)"
if printf '%s' "$OUT" | grep -qF "服务器串:  $HOST:7443"; then
  ok "IPv6 监听地址也能剥出端口（[::]:7443）"
else
  bad "IPv6 监听地址解析失败" "$(printf '%s' "$OUT" | head -n 3)"
fi

# ---- 4. 读不出配置时必须拒绝 ----
printf '[Service]\nExecStart=/opt/nycdesk/signaling/bin/signaling-linux-amd64 -transport ndjson\n' > "$TMP/unit-no-listen.service"
bash "$INSTALLER" --print-connect --unit "$TMP/unit-no-listen.service" --cert "$TMP/server.pem" >/dev/null 2>&1
if [ $? -eq 1 ]; then ok "单元里没有 -listen 时退出 1（不猜默认端口）"; else bad "单元里没有 -listen 时没有拒绝"; fi

bash "$INSTALLER" --print-connect "$HOST" 8443 --unit "$TMP/unit-9443.service" >/dev/null 2>&1
if [ $? -eq 2 ]; then ok "带位置参数时退出 2（必须以配置为准）"; else bad "带位置参数时没有拒绝"; fi

bash "$INSTALLER" --print-connect --unit "$TMP/nope.service" --cert "$TMP/server.pem" >/dev/null 2>&1
if [ $? -eq 1 ]; then ok "单元不存在时退出 1"; else bad "单元不存在时没有拒绝"; fi

echo
if [ "$FAIL" -eq 0 ]; then
  echo "test-connect-string: PASS（$PASS 项）"
  exit 0
fi
echo "test-connect-string: FAIL（$PASS 通过 / $FAIL 失败）"
exit 1
