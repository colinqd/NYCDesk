# P2-0.1 / P2-0.2 证据（2026-11-24 11:20）

对应方案：[DOC/NYCDesk-全面复核与优化方案-2026-11-24.md](../../../DOC/NYCDesk-全面复核与优化方案-2026-11-24.md) 与
[DOC/plan/P2-implementation-tasks.md](../../../DOC/plan/P2-implementation-tasks.md) 的 P2-0.1 / P2-0.2。

## P2-0.1 TLS 总超时与诊断

### 改动

- `tls_schannel.cpp` 的 `ReadExact` / `ReadRecord` / `ReadRaw` 由 `bool` 改为 `ReadOutcome{Ok, Timeout, Eof, Error}`；
  `select` 的 0（超时）与 -1（错误）、`recv` 的 0（有序关闭）与 SOCKET_ERROR 分别映射。
- `Handshake` 返回 `Status`（Timeout / IoError），`abort_connection` 携带失败码返回，不再把所有失败都报成 IoError。
- `DecryptLocked` 三条路径分别打印「等待记录超时 / 对端关闭 / socket error」，状态码对应 Timeout / IoError / IoError。
- 总 deadline 语义保持：`MakeDeadline(timeout_ms)` 只用一次，每次读记录/读明文都走同一个 deadline，慢分片不会重置预算。

### 证据

| 文件 | 内容 | 结果 |
|---|---|---|
| `tls_deadline_probe.log` | 本机假服务器三例：静默、立即关闭、逐字节发 3 字节记录头（800ms deadline） | **3/3 PASS**：静默/慢分片 → `Status::Timeout`（≤2.5s 上界内），立即关闭 → `Status::IoError` |
| `live-tls13.log` | 真 TLS 1.3 回显（Go `echotls -no-ticket`，SPKI pin 现场计算） | **PASS**：握手 + 发送 + 回显 13 B |
| `live-tls12.log`、`echotls-tls12.log` | Win11 上强制 TLS 1.2 服务端 | **未通过（预期）**：本机 Schannel 有 1.3 凭据，代码按 D-026 只走 1.3-only；1.2-legacy 仅在无 1.3 的 1809 触发，需 `.92` 复验 |
| `ctest.log` | `ctest --test-dir build/native` | **25/25** |
| MSVC 构建 | `build_win_media_lf.sh` | **零告警**（`/W4 /WX`） |

### 未覆盖

- **TLS 1.2 legacy 建连**：需 1809 实机（`.92`），本次未跑。
- **多 record 合并 / extra 明文**：现有实现用 `pending_`/`plain_` 缓冲且 `SECBUFFER_EXTRA` 走 `ReadRecord` 追读，本批未新增专门用例；
  `channel_test` 覆盖的是内存 socket 的边界，不等于 TLS 记录层。建议随 `.92` 复验一起补一条双 record 回显。
- `tls_deadline_probe` 只链接 `nycdesk_win_media`，由 `build_win_media.sh` 一并构建，未纳入 ctest。

## P2-0.2 门禁编码

### 改动

- `gatelib.py`：启动时把 stdout/stderr 重配为 UTF-8（`errors=replace`）。
- `runall.py`：子进程改为按字节捕获，显式 UTF-8 解码；`--json` 解析逻辑不变。
- 新增 `tools/test/ci_encoding_test.py`。

### 证据

`ci_encoding_test.log`：

```
[PASS] runall --json env=default exit=0 gates=5
[PASS] runall --json env=gbk exit=0 gates=5
[PASS] runall --json env=utf-8 exit=0 gates=5
[PASS] contract --json env=gbk exit=0
summary: PASS (0 failure(s))
```

Git Bash 未单独模拟（同一 Python 进程，无 Windows 控制台代码页参与）。

## 全量门禁

- `runall.log`：5/5；dup 3750/239208（0.015677）、secret 0、contract 21、boundary 0、metrics 0.8249。
- `selftest.log`：10/10。
- `gen_check.log`：12 个生成文件均为最新（schema_rev=2、messages=22、errors=13）。
