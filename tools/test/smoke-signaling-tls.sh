#!/usr/bin/env bash
# TLS 冒烟入口（P1-1 / G1 判据 E7）：起真 TLS 1.3 信令服务端 + 两客户端注册/查询/连接。
#
# 为什么只是一个薄壳：TLS 与明文的主链路断言必须**完全同一份**，否则两条断言
# 迟早漂移（漂移的通常是没人看的那条）。实现全部在 smoke-signaling.sh 的 `--tls` 分支：
#   - 用 cmd/devcert 现场生成自签 CA + 叶子证书（不把私钥进仓库）；
#   - 服务端 `-tls-cert/-tls-key/-tls-min 1.3/-require-tls`；
#   - 客户端 `-tls-ca/-tls-pin`（链校验 + SPKI 固定两道都过）；
#   - 反例：错误 pin → 退出码 3 + TLS_PIN_MISMATCH；明文客户端 → 连不上。
#
# 退出码 0 = 全部断言通过。

set -u -o pipefail

SCRIPT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
exec bash "$SCRIPT_DIR/smoke-signaling.sh" --tls
