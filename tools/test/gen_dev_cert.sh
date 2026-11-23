#!/usr/bin/env bash
# 生成**开发/测试专用**的自签证书，并打印客户端要用的 SPKI pin（P1-1）。
#
# 用法：
#   bash tools/test/gen_dev_cert.sh                       # 输出到 build/dev-tls
#   bash tools/test/gen_dev_cert.sh build/dev-tls         # 指定目录
#   bash tools/test/gen_dev_cert.sh reports/evidence/dev-tls
#
# 产出（目录内）：
#   ca.pem        自签 CA（客户端 --tls-ca 用）
#   server.pem    服务端叶子证书（服务端 --tls-cert）
#   server.key    叶子私钥（服务端 --tls-key）
#   server.pin    叶子证书 SPKI SHA-256（64 位小写 hex；客户端 --tls-pin）
#
# ⚠ 纪律：
#   1. **私钥不得入库**。默认目录 build/ 已在 .gitignore 里；不要在仓库里手建
#      "certs/" 之类的目录再忘了加忽略规则。
#   2. pin 的对象是**叶子证书的 SubjectPublicKeyInfo**，不是整张证书：
#      续期只换签名/有效期时公钥不变，pin 依然有效（见 internal/secure/spki.go）。
#   3. 这套证书只用于本机联调与自动化测试；生产证书由运维 PKI 签发。
#
# 实现走 `go run ./cmd/devcert`（而不是 openssl）：openssl 的版本/参数在不同平台
# 差异很大（LibreSSL、OpenSSL 3 的 -addext），而 pin 的算法必须与
# internal/secure 完全一致——由一份 Go 代码算出来，测试才能交叉核对。

set -eu -o pipefail

SCRIPT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO_ROOT=$(cd "$SCRIPT_DIR/../.." && pwd)
SIGNALING_DIR="$REPO_ROOT/server/signaling"

OUT_DIR="${1:-$REPO_ROOT/build/dev-tls}"
HOSTS="${2:-127.0.0.1,localhost}"

if [ ! -d "$SIGNALING_DIR" ]; then
  echo "FAIL: 找不到信令源码目录 $SIGNALING_DIR" >&2
  exit 1
fi

mkdir -p "$OUT_DIR"

echo "gen_dev_cert: 生成证书到 $OUT_DIR（hosts=$HOSTS）"
OUTPUT=$(cd "$SIGNALING_DIR" && go run ./cmd/devcert -out "$OUT_DIR" -hosts "$HOSTS") || {
  echo "FAIL: go run ./cmd/devcert 失败" >&2
  exit 1
}
printf '%s\n' "$OUTPUT"

PIN=$(sed -n 's/^pin=//p' <<<"$OUTPUT")
if [ -z "$PIN" ]; then
  echo "FAIL: devcert 没有输出 pin" >&2
  exit 1
fi

CA_PATH=$(sed -n 's/^ca=//p' <<<"$OUTPUT")
CERT_PATH=$(sed -n 's/^cert=//p' <<<"$OUTPUT")
KEY_PATH=$(sed -n 's/^key=//p' <<<"$OUTPUT")

# 提示里用的路径直接来自 devcert 的输出（而不是拼接 $OUT_DIR）：Windows 上
# Git Bash 的 /d/... 风格路径喂给原生 Go 二进制是无效的，混用会得到一个
# "证书加载失败"的假故障。
echo
echo "生成完毕。用这两条命令起服务端与客户端："
echo "  go run ./server/signaling/cmd/signaling-windows -listen 127.0.0.1:3000 \\"
echo "      -tls-cert \"$CERT_PATH\" -tls-key \"$KEY_PATH\" -require-tls"
echo "  go run ./server/signaling/cmd/signtool register -addr 127.0.0.1:3000 \\"
echo "      -tls-ca \"$CA_PATH\" -tls-pin $PIN"
echo
echo "pin=$PIN"
