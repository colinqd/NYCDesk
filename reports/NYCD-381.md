# NYCD-381 —— 修 NYCD-355 剩余 P2/P3（Go 信令 + protocol：S-13 / S-14 / S-15）

## Outcome

**已完成（PR #180，待 Captain 整合分支合并）。** 对 NYCD-355 报告（`reports/NYCD-355.md`）的 S-02…S-15 逐条核对 main `e7fabd8b`：
S-02…S-12 已由 #157（schema_rev 35）与 #165（批次4）修掉，代码与回归测试均在；本次只修仍未修的
**S-13、S-14（①–⑥）、S-15（①–③）**，每条都先写反例测试看红再修绿。

### 逐条核对（main `e7fabd8b`）

| 编号 | 级别 | 状态 | 证据 |
|---|---|---|---|
| S-02 | P1 | **已修**（#165 批次4） | `registry.go` `registerMu` 串行化「内存预检 → bindIdentity → 提交」；`registerLimiter`/`registerGlobal` 限流；`limits_test.go:24/78/122` 三条回归 |
| S-03 | P1 | **已修**（#165 批次4） | `MaxSessions=4096` / `MaxSessionsPerDevice=64` / `MaxCandidatesPerSession=32` / `SessionTTL=5m`；relay `MaxGenSessions=4096` + 30s 清扫；`limits_test.go:161/227`、`relay_test.go:709` |
| S-04 | P1 | **已修**（#165 批次4） | `upgradehttp.go` 去掉整连接 deadline，改 `writeDeadlineWriter` 按块续期；`upgradehttp_internal_test.go` `TestUpgradeDownloadSurvivesSlowBody` |
| S-05 | P2 | **已修**（#165 批次4） | `PreRegisterTimeout=30s` / `IdleTimeout=90s` / `writeTimeout=10s` / WS 握手 deadline；`server_test.go:260/290`。备注：sweep 不主动关底层连接，由 90s 空闲超时兜底 |
| S-06 | P2 | **已修**（#165 批次4） | pending 顶替摘槽 + `cancel` 唤醒；`enqueue` 校验 live 归属；`!accepted` 释放 live；`relay_test.go:642` |
| S-07 | P2 | **已修**（#165 批次4） | PAIRED 写失败关闭先到方并清表；`relay_test.go:670` |
| S-08 | P2 | **已修**（#157 schema_rev 35） | `file_move.mode` 取消 `required`，请求可省略；Go/Dart/native 用例与 wire 夹具 `missing_key` 覆盖 |
| S-09 | P2 | **已修**（#165 批次4） | `--allow-downgrade` 已删除；`upgradecmd/main_test.go:255` |
| S-10 | P2 | **已修**（#165 批次4） | 下载 `LimitReader(Size+1)`；解包单成员/总量上限；`apply_test.go:412/434` |
| S-11 | P2 | **已修**（#165 批次4） | `readLineLimited` + relay `LimitReader`；`ws_test.go:167`、`relay_test.go:751` |
| S-12 | P2 | **已修**（#165 批次4） | `/metrics` 输出 `relay_superseded_total`、`/healthz` 补 `superseded`；`relay_test.go:388` |
| S-13 | P3 | **部分已修（#165）→ 本次补齐** | 批次4 已改 register/lookup/connect/ping 主文档；本次补 `connect_reply`/`session.start`/`PAIR_CODE_EXPIRED` 文档、`registry.go` 过时注释，并把 `lookup_reply.device` 的 required 结构体校验落到三端生成物 |
| S-14① | P3 | **未修→本次修** | `emit_go.py` doc 字符串改用 `json.dumps` 转义 |
| S-14② | P3 | **未修→本次修** | `model._check_type` 在 `depth>=1` 的 list 节点拒绝嵌套 list |
| S-14③ | P3 | **未修→本次修** | `Endpoint.PinSet()` 空 pins 返回 `secure.ErrNoPin` |
| S-14④ | P3 | **未修→本次修** | `identity.load()` 拒绝缺 `entries` 与尾随垃圾 |
| S-14⑤ | P3 | **未修→本次修** | `gen-key` 用 `O_EXCL` 拒绝覆盖私钥；`upgrade-sign` 强制 `--key-id` |
| S-14⑥ | P3 | **未修→本次修** | 作废线还原成 `Version` 后用 `Version.Compare` |
| S-15① | P3 | **未修→本次修** | `--transport ws` 下禁用 `/upgrade/` 并打印 `event=upgrade_disabled` |
| S-15② | P3 | **未修→本次修** | `RelayTo` 每张 viewer 票的 `ViewerDevice` 用各自 `target.Device` |
| S-15③ | P3 | **未修→本次修** | `ProbeHealth.Timeout` 传进 HTTP client 与 `dialOnce` deadline |

### 改了什么（file:line）

- **S-13**
  - `protocol/codegen/model.py:458`：`required_fields()` 纳入 `struct`（`allow_empty` 仍只用于 list）。
  - `protocol/codegen/model.py:823-840`：新增 `_check_required_struct`——required 结构体必须至少有一个 required 字段，否则 Go/Dart 无法区分缺键与零值（防止未来新增结构体让 required 退化成装饰）。
  - `protocol/codegen/emit_go.py:467-512`：`_validate_body` 对 required 结构体调用 `m.X.Validate()`；新增 `_struct_validate_lines` 为每个公共结构体生成 `Validate()`（`DeviceInfo` 校验 `device_id` 非空）。
  - `protocol/codegen/emit_dart.py:223-229`：required 结构体调用 `x.validate()`。
  - `protocol/codegen/emit_cpp.py:630`：`non_empty` 过滤 `struct`（C++ 解码器已查键存在并解出结构体）。
  - `protocol/schema/protocol.toml:760,1512,1637,1648`：`session.start.session_id` / `connect_reply` 改为「客户端生成并携带」；`lookup_reply.device` 去掉 `generator TODO` 并写明三端校验；pair_code 注释去掉「一次性语义」。
  - `protocol/schema/errors.toml:114-118`：`PAIR_CODE_EXPIRED` 改为历史错误码说明（rev 19 起不再产生）。
  - `server/signaling/internal/registry/registry.go:164,241,544`：去掉「默认 TTL」「3s × 3 次」「PAIR_CODE_EXPIRED 例外」过时注释。
  - `protocol/README.md` §7 删除 `lookup_reply.device` 已知缺口行；`protocol/codegen/README.md`、`tools/ci/contract/{model,fixtures}.py` 同步口径。
  - `tools/ci/contract/selftest.py:171-215`：`required_missing.json` 反例改为同时抹掉三端生成物的 `device` 引用（三端都校验后仍能证明门禁会红）。
- **S-14**
  - ① `protocol/codegen/emit_go.py:65-73,267,375`：新增 `_go_string()`（`json.dumps(..., ensure_ascii=False)`），用于 `errorMessages` 与 `messageTable.Doc`。
  - ② `protocol/codegen/model.py:782-803`：嵌套 list 判据从入口 `depth > 1` 改为 `kind == "list"` 且 `depth >= 1` 时拒绝。
  - ③ `server/signaling/internal/endpointconfig/config.go:51-56`：空 `Pins` 返回 `secure.ErrNoPin`。
  - ④ `server/signaling/internal/identity/store.go:251-266`：`Decode` 后检查尾随必须 `io.EOF`，且 `payload.Entries != nil`。
  - ⑤ `server/signaling/cmd/manifesttool/main.go:117-136,540-570`：`gen-key` 用 `O_WRONLY|O_CREATE|O_EXCL`（已存在报错且不覆盖）；`upgrade-sign` 必填 `--key-id` 并始终核对 `signing_key_id`。
  - ⑥ `server/signaling/internal/upgrademanifest/manifest.go:518-540`：删除 `versionKey`，改 `revokedVersion()` 还原 `Version` 后 `Version.Compare(...) >= 0`。
- **S-15**
  - ① `server/signaling/internal/app/server.go:301-315`：仅 ndjson 构造 upgrade handler；ws 下打印 `event=upgrade_disabled transport=ws dir=… reason=ws_handshake_uses_get`。
  - ② `server/signaling/internal/registry/peer.go:353-365`：每张票 `viewerDevice := string(target.Device)`，host 票置空。
  - ③ `server/signaling/internal/upgradeapply/apply.go:705-790`：新增 `ProbeHealth.timeout()`（默认 5s），`client()` 与 `dialOnce` 都使用它。
- **测试**
  - `server/signaling/internal/protocol/messages_test.go:34`（Go 缺 device 被拒）
  - `apps/desktop_ui/test/protocol_gen_required_empty_test.dart:48`（Dart 缺 device 被拒）
  - `tests/native/protocol_codec_test.cpp:708`（C++ 缺 device 键被拒）
  - `server/signaling/internal/endpointconfig/config_test.go:235`
  - `server/signaling/internal/identity/store_test.go:113-115,145`
  - `server/signaling/cmd/manifesttool/main_test.go:11,51,60,70`
  - `server/signaling/internal/upgrademanifest/manifest_test.go:210`
  - `server/signaling/internal/app/upgradehttp_internal_test.go:288`
  - `server/signaling/internal/registry/w16_test.go:263`
  - `server/signaling/internal/upgradeapply/apply_test.go:480`
- **生成物与门禁基线**
  - `python protocol/codegen/gen.py` 重生成 8 个文件（Go/Dart/C++ 生成物 + `protocol/gen/manifest.json`）。
  - `reports/stage-b-metrics.md` 由 metrics 门禁自动刷新；`tools/ci/dup_baseline.json` 刷新为 `dup=29619 cap=30056 headroom=437 input_digest=0e65ed96b2df`，`tools/ci/rules.lock.json` 重签（why：NYCD-381 刷新 dup 基线）。

### 先证伪看红再恢复

- **S-13**：把旧 `messages_gen.go`（`git show HEAD:…`）与新的 `messages_test.go` 放进临时模块跑
  `go test -run TestValidateRequiredStructField` → `FAIL: lookup_reply 缺 device 必须被 Validate 拒`；
  换入新生成物后同一条 → `PASS`。
- **S-14①**：修复前用带 `\`、`"`、换行的 doc 调 `emit_go.emit_errors`，生成物里出现裸换行与未转义反斜杠；
  修复后 `gofmt -l` 退出 0（合法 Go 字面量）。
- **S-14②**：修复前 `_check_type("list<list<string>>", …)` → `problems=[]`（放行）；修复后返回
  `不支持嵌套 list`，且 `list<enum:ClipboardFormat>` 仍为 `[]`。
- **S-14③**：先加空 pins 断言 → `FAIL: 空 pins 必须报 ErrNoPin，实际 <nil>`；修后 `PASS`。
- **S-14④**：先加 `缺 entries` / `尾随垃圾` 两条 → 两条均 `FAIL`；修后全 PASS（含显式空 `entries` 正对照）。
- **S-14⑤**：先加测试 → `TestGenKeyRefusesToOverwriteExistingKey` `FAIL`（实际 exit 0 且覆盖）、
  `TestUpgradeSignRequiresKeyID` `FAIL`（实际 exit 0 并签出）；修后 4 条全 PASS。
- **S-14⑥**：先加 `0.5.0-rc1` 对作废线 `5000` 的断言 → `FAIL: … 已作废`；修后 PASS（`0.5.0` 仍被拒）。
- **S-15①**：先加日志断言 → `FAIL: ws 下应打印 upgrade_disabled`（旧日志打出 `upgrade_dir=… path=/upgrade/`）；修后 PASS（ndjson 正对照仍打出 `upgrade_dir=`）。
- **S-15②**：先加双 viewer 断言 → `FAIL: viewer2 票的 ViewerDevice = "dev-view-1"，期望 "dev-view-2"`；修后 PASS。
- **S-15③**：先加 `Timeout=50ms` 断言 → `FAIL: HTTP client 超时 = 5s，期望 50ms`；修后 PASS（僵死服务 50ms 内失败）。

### 验证（本机在 head `9a65bfb22` 上复跑）

- `python tools/ci/runall.py` → **11/11 PASS**；dup `29619/2003757` ratio `0.014782` cap `30056` headroom `437` input_digest `0e65ed96b2df`；boundary violations=0（`native/win_media` 16588/16600、`native/linux_media` 7975/15100、`apps/android/app/src/main` 18263/18400）；contract 31 项 / 93 文件 / schema_rev=35（`required_struct_fields: cpp,go,dart`）；semantic 44 组 0 drift；secret 0；trustpin 0；authgate 52/52；rules_guard changed=0。
- `python tools/ci/runall.py --selftest` → **72/72 DETECTED -> OK**。
- `python protocol/codegen/gen.py --check` → `94 file(s) up to date (schema_rev=35, messages=82, errors=53)`。
- `python tools/ci/docs_drift.py` → `docs_drift: 0 drift(s) in 0 file(s), 39 file(s) checked (schema_rev=35, VERSION=0.6.2)`。
- `ruff check tools/ci` → `All checks passed!`。
- `cd server/signaling && go vet ./... && go test ./... -race -count=1` → 全部包 PASS（含 `cmd/manifesttool`、`internal/{app,endpointconfig,identity,protocol,registry,relay,upgradeapply,upgrademanifest,wire}`、`test/{e2e,qa}`）。
- `cd apps/desktop_ui && flutter analyze` → `No issues found!`；`flutter test -j 1 test/protocol_gen_required_empty_test.dart` → 3 passed。

## PR

- **colinqd/NYCDesk#180** `https://github.com/colinqd/NYCDesk/pull/180`（base `main`，head `fix/NYCD-381-signaling-protocol-p2p3`）
  - 提交：`7670b6198`（S-13/S-14/S-15 修复 + 测试 + 基线）、`0d2589791`（本报告）、`9a65bfb22`（人审自检：required 结构体不变量 + ws 日志文档）。
  - CI **19/19 success**（含全部必需 check：checks / go / android-unit / flutter-desktop / native-mingw / native-msvc / linux-media-transport / flutter-build / native-common-linux 等）；`mergeable_state=clean`。
  - Capy 自动评审 `insufficient_credits`（0 findings）；按 `skills/review-pr` 做人审并回帖 comment 8025077027（`[review] 无 finding（人审）`）。
  - **未由本线程合并**：Captain 2026-12-24 07:30 指示「不要自己合并 PR」，由 Captain 建整合分支把各线程分支合到一起跑一次全量 CI 再合 main。

## Needs

- 无阻塞。备注（不在本批）：S-05 的「sweep 不主动关底层连接」由 90s 空闲读超时兜底，未额外改 registry→连接关闭通道；若后续要求「被 sweep 立即断链」需给 `Peer` 增加关闭回调。

## Cost

- 墙钟约 45 分钟（06:29–07:14 UTC）；未调用付费评审。

## Lesson

- **报告里的「未修清单」会滞后于批次修复**：任务书说 S-02…S-14 未修，实际 S-02…S-12 已在 #157/#165 修掉；动手前逐条核对当前 main 的代码与回归测试，只修真正还缺的，避免重复改与冲突。
- **required 结构体在 Go/Dart 值类型里不能靠 `Validate()` 判「键存在」**：缺键会回落成零值结构体，判据必须落在结构体自己的必填字段上（`DeviceInfo.Validate()` 查 `device_id` 非空），与 C++ 的键存在检查在合法输入上等价；三端都生成校验后，contract selftest 的模拟要同步抹掉三端引用，否则自测会误报「断言失效」。
- **「配置项是装饰」类缺陷要先用可观测断言钉住**：`ProbeHealth.Timeout` 之前三处写死 5s，单看代码容易漏；用「50ms 超时 + 僵死监听」的用例能直接量出它是否生效。
