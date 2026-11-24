# W1.1 / W1.2 证据（schema v3 + 契约门禁 28 项）

- 日期：2026-11-24
- 范围：协议 schema v3（双向互控 W1）、codegen 常量与生成物、契约门禁 21→28、C++ 消费方适配
- 未提交（等待指令）

## 变更口径

| 项 | 旧 | 新 |
|---|---|---|
| `protocol_version` | 1 | **2** |
| `schema_rev`（三份 TOML 与 rules 上限） | 2 | **3** |
| 会话消息 | 10（id 1..10） | **11**（id 1..11，+`grant`） |
| 消息总数 | 22 | **23** |
| 错误码 | 13 | **17**（+ROLE_CONFLICT/GRANT_DENIED/CAPABILITY_UNSUPPORTED/LEASE_EXPIRED） |
| 媒体包头 | 16 B | **20 B**（+`stream_id`@16、`reserved`@17、`display_id`@18） |
| `session.input.direction` | client_to_server | **both**（+`direction_hint`/`x_norm`/`y_norm`；`x`/`y` 标 DEPRECATED） |
| `session.keyframe_request.direction` | client_to_server | **both**（+`stream_id`） |
| `session.start` | — | +`roles`/`active_direction`/`coord_space` |
| `[constants].capability_prefixes` | — | role: / codec: / render: / input: / tls: |

## 验证结果

```
python protocol/codegen/gen.py --check
codegen check: 12 file(s) up to date (schema_rev=3, messages=23, errors=17)   -> exit 0

python tools/ci/contract_check.py
PASS contract checks=28 files=11 schema_rev=3 messages=23×112字段 enums=11 constants=11 errors=17  -> exit 0

python tools/ci/contract_check.py --selftest
contract selftest: 11/11 DETECTED -> OK   -> exit 0

python tools/ci/runall.py
PASS dup ratio=0.015652 threshold=0.03 files=168 tokens=3750/239589 blocks=10
PASS contract checks=28 files=11 schema_rev=3
PASS secret files=194 leaks=0
PASS metrics reuse=0.8276 (min 0.6)   -> exit 0

python tools/ci/runall.py --selftest
17/17 DETECTED   -> exit 0

cmake --build build/native && ctest --test-dir build/native
100% tests passed, 0 tests failed out of 25   -> exit 0

cd server/signaling && go build ./... && go test ./...
全部通过（含 test/e2e、test/qa）   -> exit 0
```

`flutter analyze` 未执行：本机 `flutter` 不可用（命令返回 -1）。生成物 Dart 侧仅新增常量/字段，已由 `contract_check` 的 dart_* 断言覆盖结构一致性。

## 新增契约检查（7 项，各配违规夹具）

| 检查 | 夹具 |
|---|---|
| `grant_message` | `grant_missing_revoked.hpp` |
| `capability_prefixes` | `capability_prefix_missing.go` |
| `media_header_ext` | `media_header_offset_missing.hpp` |
| `input_norm_fields` | `input_norm_doc_missing.toml` |
| `deprecated_fields_not_written` | `deprecated_input_coordinates.json` |
| `start_roles` | `start_roles_wrong_type.toml` |
| `new_errors` | `lease_expired_id_swapped.hpp` |

## 消费方适配（不改变业务语义）

- `LooksLikeMediaPacket`：首字节判据由字面量 1 改为 `kProtocolVersion`（现为 2）。
- `SendEncodedFrame`：`display_id` 参数不再丢弃，写入包头 offset 18。
- `protocol_header_test.cpp` / `types_test.cpp` / `codec_compile_check.cpp`：20 字节、10 个 offset、23 消息、17 错误码。
- `protocol_codec_test.cpp`：Input 精确编码串补 `x_norm`/`y_norm`；用例名 22→23。
