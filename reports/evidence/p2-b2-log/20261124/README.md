# B2 结构化日志证据（2026-11-24）

- 批次：P2-B / B2
- 证据目录：`reports/evidence/p2-b2-log/20261124/`
- 代码位置：`native/common/include/nycdesk/log/event.hpp`、`native/common/src/log/event.cpp`、`tests/native/log_event_test.cpp`

## 1. 结论

**B2 PASS。** 机器接口（单行 JSON）与人读摘要（`log_summary`）双写；8 个单测全绿；冒烟与 30 分钟长稳的判定全部改为读结构化事件，不再依赖自然语言正则。

- 固定字段：`event`、`timestamp`、`role`、`transport`、`tls_version`、`session_id_hash`、`error_code`、`capture_level`、`profile`（空值省略）。
- `session_id` 只接受原文，模块内部只保存 `SHA-256(raw)` 前 16 个十六进制字符，原文既不进 JSON 也不进摘要行。
- 附加字段若键名命中敏感词根，整条丢弃并置 `redacted()`，不是打码后带出。
- 每个事件写两行后立即 flush：JSON 行 + `log_summary event=... role=...`。

## 2. 对照（设计约束 vs 实现）

| 约束 | 实现 | 证据 |
|---|---|---|
| 固定字段顺序稳定 | `ToJson()` 按 `k*Field` 常量顺序写 | `log_event_fixed_fields_roundtrip` |
| 空可选字段不得写成 `""` | `add_string` 仅在非空时 `Set` | `log_event_omits_empty_optional_fields` |
| 时间戳 UTC ISO-8601 毫秒 | `NowUtcIso8601()`，形如 `2026-11-24T09:39:27.203Z` | `log_event_timestamp_is_utc_iso8601` |
| 会话标识只能以摘要出现 | `HashSessionId()` = SHA-256 前 16 hex | `log_event_session_id_is_hashed_only` |
| 敏感附加字段必须丢弃 | `IsSensitiveKey()` 词根：`pairing/proof/psk/password/passwd/token/secret/pin/key/verifier/credential` | `log_event_sensitive_extras_are_dropped` |
| 词根按标识符边界匹配 | `keyframes` 不算 `key`、`pairing_code` 算 | `log_event_sensitive_key_boundaries` |
| 人读摘要可扫 | `ToSummary()` 输出 `event=<name> role=<role> <extras>` | `log_event_summary_is_human_readable` |
| 双行落盘且即时 flush | `EventSink::Write` 先 JSON 后 summary | `log_event_sink_writes_json_then_summary` |

## 3. 原始输出

单测（`log-event-suite.log`）：

```text
[ RUN      ] log_event_fixed_fields_roundtrip
[       OK ] log_event_fixed_fields_roundtrip
[ RUN      ] log_event_omits_empty_optional_fields
[       OK ] log_event_omits_empty_optional_fields
[ RUN      ] log_event_timestamp_is_utc_iso8601
[       OK ] log_event_timestamp_is_utc_iso8601
[ RUN      ] log_event_session_id_is_hashed_only
[       OK ] log_event_session_id_is_hashed_only
[ RUN      ] log_event_sensitive_extras_are_dropped
[       OK ] log_event_sensitive_extras_are_dropped
[ RUN      ] log_event_sensitive_key_boundaries
[       OK ] log_event_sensitive_key_boundaries
[ RUN      ] log_event_summary_is_human_readable
[       OK ] log_event_summary_is_human_readable
[ RUN      ] log_event_sink_writes_json_then_summary
[       OK ] log_event_sink_writes_json_then_summary

用例 8 个，失败 0 个，断言失败 0 处
```

冒烟（`final-smoke-e2e-srp.log`，全量 13/13 PASS）：

```text
srp_ok method=srp6a group=rfc5054-2048 role=client
{"event":"session.start","timestamp":"2026-11-24T09:43:40.372Z","role":"client","transport":"tcp"}
log_summary event=session.start role=client transport=tcp
{"event":"auth.failed","timestamp":"2026-11-24T09:43:40.576Z","role":"client","transport":"tcp","error_code":"AUTH_FAILED"}
log_summary event=auth.failed role=client transport=tcp error_code=AUTH_FAILED
```

30 分钟长稳（`../p2-b5-longrun/20261124/client.out`、`host.out`）：

```text
{"event":"capture.state","timestamp":"2026-11-24T09:09:27.306Z","role":"host","capture_level":"gdi","degraded":1,"encoder":"mf_software"}
{"event":"video.tx","timestamp":"2026-11-24T09:39:27.203Z","role":"host","frames":53624,"bytes":306036682,"keyframes":1788}
{"event":"video.rx","timestamp":"2026-11-24T09:39:27.195Z","role":"client","transport":"tls","elapsed_s":1800.021,"frames":53622,...,"reconnects":0}
{"event":"session.done","timestamp":"2026-11-24T09:39:27.507Z","role":"client","transport":"tls","frames":53622,"decode_errors":0}
```

## 4. 未覆盖 / 已知边界

1. **host 侧没有 `session_id_hash`**：`host_runner.cpp` 只写 `role/capture_level` 等；`SessionId()` 目前只在 `client_runner.cpp` 调用。跨端排查会话对应关系时，host 日志无法直接关联。已在计划中记为后续项，不影响 B2 判据。
2. **`tls_version` 只出现在信令事件**：`native/client/main.cpp`、`native/host/main.cpp` 的信令/会话事件写 `TlsVersion`；媒体会话（`transport=tls`）本身不重复打印版本。长稳证据里 `transport=tls` 但无 `tls_version` 属预期。
3. **`profile` 字段已定义但未使用**：属预留字段，当前无任何调用点。
4. **敏感词只在键名上生效**：值域里的敏感内容不会被本模块拦截；那属于 `tools/ci` 的 secret 泄漏检查（`secret_leak_check`）职责。
5. **`log_summary` 与 JSON 是同一事件的两种表示**：旧脚本仍可用摘要行，但长稳/冒烟判定已只认 JSON 的 `event` 字段；自然语言行（如 `video_progress elapsed_s=...`）保留仅为兼容，不参与断言。

## 5. 复现命令

```powershell
cd d:\MyProg\NYCDesk
# 单测（log_event 含 8 例）
cd native; cmake --build --preset common-mingw-debug; ctest --preset common-mingw-debug -R log_event --output-on-failure
# 冒烟
cd ..; powershell -NoProfile -ExecutionPolicy Bypass -File tools\test\smoke-e2e-srp.ps1
```
