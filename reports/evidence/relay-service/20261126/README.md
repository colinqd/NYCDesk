# 中继服务（W2.3 授权 + W2.4 中继）端到端证据

- 日期：2026-11-26
- 分支：`feat/relay-service`
- 复现命令（仓库根）：

```bash
bash tools/build/build_win_media.sh          # host/client/mf_encode_probe
bash tools/test/smoke-relay-e2e.sh           # 四进程端到端 + 拒绝三例
```

脚本自建：真信令服务（TLS 1.3 + devcert）、真中继（`cmd/relay`）、真 host、真 client，
全部经 `--via-relay` 强制中继路径；密钥只走环境变量，脚本断言日志里没有密钥明文。

## 本目录的日志

| 文件 | 说明 |
|---|---|
| `signaling.log` | 信令服务（`-log-level debug`）：签发中继授权、会话期间心跳 ping |
| `relay.log` | 中继：`relay_authed` / `relay_paired` / `relay_closed` / `relay_rejected` |
| `relay-probe.log` | 拒绝三例的探针输出（伪造 / 过期 / 重放） |
| `host-a.log` / `client-a.log` | 会话 A：输入往返 + 文本注入（`input_echo ok:true`、4 条 `text_rx`） |
| `host-b.log` / `client-b.log` | 会话 B：媒体（`video_tx` / `video_rx`） |

## 判定要点（与脚本断言一一对应）

- 会话 A/B 两端各自打印 `relay_grant role=host|viewer`，且 `session_tls=on spki_pin=` 仍在
  —— 中继没有终止 TLS，会话通道是端到端加密（中继只搬字节）。
- 两端都打印 `relay_prelude=pairing_done`，中继侧对应两条 `relay_authed` + 一条 `relay_paired`。
- 会话 A：`input_echo ok:true received=15`（请求-回复往返全收）、4 条 `text_rx`（中文按 UTF-8 字节计长）。
- 会话 B：`video_tx frames>0` 且 `video_rx frames>0`。
- 拒绝：`ERR bad_token` / `ERR expired` / `ERR replay`，并在 `relay.log` 与 `/metrics` 计数。
- `/metrics`：`relay_sessions_total 2`、`relay_bytes_total{direction=...}` 双向非零。

## 注意

这些日志里**没有**票据原文（一次性凭据不落盘）：只保留 role / session / addr:port / expires_at_ms。
`build/relay-e2e-<pid>/` 下还有当次运行的临时目录（gitignored），排障时按脚本输出的路径去看。
