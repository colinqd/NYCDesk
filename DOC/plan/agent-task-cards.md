---
status: archived
as_of: 2026-11-24
owner: project-maintainer
source: DOC/plan/NYCDesk-三平台互控-实施方案-2026-11-24.md
usage: 每张卡整段复制给一个 agent；一个 agent 一次只拿一张卡
---

# NYCDesk 三平台互控 —— Agent 任务卡

> **已归档（2026-12-02）**：这批卡片是 2026-11-24 三平台互控排期的一次性派工书，任务已全部落地或改派，
> 不再对外发布。**当前状态只看 [DOC/STATUS.md](../STATUS.md)**；卡片里的端口区间、`coord/locks/` 纪律、
> 「五段报告」格式都已与今天的 crew 工作流不一致，照卡派工会产生与现状冲突的指令。

**通用约束（每张卡都自动包含，不必重复问）**

- 仓库：`D:\MyProg\NYCDesk`，分支从 `main` 切出，命名 `feat/<包号>-<slug>`。
- 协议唯一事实源是 `protocol/schema/*.toml`；**任何生成物（`protocol/gen/*`、`*_gen.go`、`*_gen.hpp`、`*_gen.dart`）禁止手改**，只能 `python protocol/codegen/gen.py`。
- 提交权归 lead：agent 只改文件，**不要** `git commit/push/reset/checkout/clean/stash`，不要改 `.gitignore`，不要写 `coord/**`。
- 只用卡片「允许写」的路径；需要动其他文件时，先在 `reports/<包号>-request.md` 写明请求并停下来问。
- 端口与构建目录隔离：workbuddy 3100–3199，trae 39000–39099，其他 agent 3200–3299 / 39100–39199。跑占端口/真机的测试前，在 `coord/locks/` 写锁（owner/machine/purpose/start/expected_end/ports），结束后删除。
- 完成判定（四件套，缺一不可）：**代码 + 测试 + 证据目录 + 五段报告**（一句话结论 / 交付与任务书对照 / 验收原始输出 / 未覆盖与阻塞 / 三条复现命令）。
- 不许"失败重试到绿"；`SKIP` 必须写原因且不计 PASS；不能测的项写 `BLOCKED-EXTERNAL`/`DEFERRED` + 解锁条件。
- 判据阈值只能在 `tools/ci/rules.toml`，禁止为了让测试过而调阈值。
- 收尾必须给出：已改文件清单、新增/变更的契约（函数签名、消息字段、错误码）、下游需要知道的一件事。

---

## 波次 0：前置收口（4 张卡可同时开工）

### 卡 W0.1 —— TLS 总 deadline 与分片回归

**目标**：让 `tls_schannel.cpp` 的建连/握手/单次接收共享一个单调 deadline，并证明分片/多 record/慢发送下不丢失、不超出接口声明的总超时。

**允许写**：`native/win_media/tls_schannel.cpp`、`native/win_media/tests/**`（新建）、`native/win_media/CMakeLists.txt`、`tools/test/smoke-tls-frag.ps1`（新建）、`reports/evidence/p2-tls-fragmentation/**`。

**关键事实**：工作树已有未提交改动（`Deadline`/`MakeDeadline`/`RemainingMs`/`ReadRecord` 已改签名）。**先 `git diff -- native/win_media/tls_schannel.cpp` 读现状，验证而不是重写**；上一轮无人验证。

**必测 8 项**（缺一项不算完成）：header 分片 / body 分片 / 多 record 粘连 / `SECBUFFER_EXTRA` 后跟 record / 接收 buffer 小于明文长度 / 慢发送 / EOF 与 timeout 与 socket error 三者可区分 / TLS1.3 与 TLS1.2-legacy 两条路径。

**做法建议**：在 `native/win_media/tests/tls_loopback_test.cpp` 里起同进程一对回环 socket，服务端用 Schannel、客户端用 Schannel，注入"每 N 字节 flush 一次"的分片策略，断言 `Recv` 返回的明文与发送一致、且总耗时 `<= timeout * 1.2`。

**验收命令**：
```powershell
bash tools/build/build_win_media.sh                 # 必须 /W4 /WX 零告警
build/native-werror/tls_loopback_test.exe
powershell -File tools/test/smoke-tls-frag.ps1
```

**出口**：8 项全绿 + 零告警 + 证据目录含 `tls_loopback.out`、`smoke-tls-frag.out`、`git rev-parse HEAD`、`git diff --stat`。

---

### 卡 W0.2 —— 门禁编码稳定性（D-014 关闭）

**目标**：让 `tools/ci/runall.py` 在默认 PowerShell（cp936）、UTF-8、Git Bash、`--json` 四种输出环境下都稳定，不因编码崩溃或输出不可解析。

**允许写**：`tools/ci/gatelib.py`、`tools/ci/runall.py`、`tools/test/ci_encoding_test.py`（新建）、`reports/evidence/p2-gate-encoding/**`。

**关键事实**：工作树已有未提交改动，先读 diff。崩溃点是子进程 `text=True` 直接 `print`（`coord/audit/2026-11-23.md:142-148`）。

**做法**：
- 子进程统一 `encoding='utf-8', errors='replace'`，stdout 二进制读取后自行解码；
- 输出前显式 `sys.stdout.reconfigure(encoding='utf-8', errors='replace')`；
- `--json` 路径只输出单行纯 ASCII-safe JSON（`ensure_ascii=True`）；
- 特殊符号（`✓ ✗ → ⚠`）在非 UTF-8 环境降级为 ASCII（`PASS/FAIL/->/!`）。

**验收命令**：
```powershell
$env:PYTHONIOENCODING=''; python tools/ci/runall.py
chcp 936; python tools/ci/runall.py
chcp 65001; python tools/ci/runall.py
python tools/ci/runall.py --json | ConvertFrom-Json | Select status
python tools/ci/runall.py --selftest     # 必须 10/10 DETECTED
bash tools/test/ci_encoding_test.py      # 新加：四种环境下解析断言
```

**出口**：四环境全 PASS、`--json` 可被 `ConvertFrom-Json` 解析、selftest 10/10、退出码稳定（0/1/2）。

---

### 卡 W0.3 —— 文档状态唯一化

**目标**：新建 `DOC/STATUS.md` 作为唯一"当前状态"入口，修掉 README/P1 计划/各平台 README/`coord/status.md` 之间已核实的矛盾。

**允许写**：`README.md`、`DOC/STATUS.md`（新建）、`apps/*/README.md`、`native/*/README.md`、`protocol/README.md`、`protocol/codegen/README.md`。**不写** `coord/**`（lead 负责）。

**必须修正的 8 处**（已核实）：① 消息数 17→22（`protocol/README.md:9,24-44`、`protocol/codegen/README.md:55`）；② C++ 已生成 JSON 编解码（`protocol/codegen/README.md:69,78`）；③ Flutter 状态：S0 脚手架 + `pub get` 已离线成功；④ Android：只有 README，无工程；⑤ Linux：只有 README，0 LOC；⑥ E4/E5/E6 统一为最新口径（引用 `reports/stage-p1-g1-exit.md` 与 `coord/status.md`，冲突处标"待裁定"而不是猜）；⑦ 契约项数 21（目标 24）如实写；⑧ `native/linux_media/README.md` 里"五个文件均未创建"保持，但补"W3.x 才创建"。

**做法**：`DOC/STATUS.md` 一张表 = 子系统 / 状态 / 证据链接 / 最后更新 commit / 备注；其他 README 只留稳定事实并**链接**到 STATUS，不复制状态。

**出口**：当前状态类文档（README、protocol、apps、DOC 方案）中旧计数短语零命中（历史报告与任务卡除外）；STATUS 表里每一行都有可点击证据路径；三个 agent 分别读 README 与 STATUS 得出同一结论（人工检查）。

---

### 卡 W0.5 —— 统一测试入口 + CI 落地

**目标**：把今天全靠人记的四类测试（ctest / go test / flutter test / 五道门禁）收成一条命令 + 一个 CI workflow。

**允许写**：`tools/test/run_all_tests.ps1`（新建）、`.github/workflows/ci.yml`（新建）、`tools/ci/runall.py`（只加 `--skip-metrics` 之类的入口参数，不改判据）、`reports/evidence/g4-ci/**`。

**要求**：
- `run_all_tests.ps1` 顺序：`gen.py --check` → 五道门禁（用 `--json` 并解析）→ `cmake --build` + `ctest` → `go vet` + `go test -race` → `flutter analyze` + `flutter test`；任一失败即非零退出，并打印失败的组件名。
- 必须避免门禁写副作用：调 `metrics.py` 时用 `--no-write`（或加该开关）。
- workflow：`windows-latest` 跑全量；`ubuntu-latest` 跑 `go test` + `cmake`（common 部分）+ 门禁 + `gen --check`（Linux 平台层在 W3 后接入）。
- CI 日志artifact：`reports/evidence/g4-ci/<run>/`。

**验收**：本机一条命令 ≤15 分钟跑完全绿；CI 两个 job 绿；故意破坏一处（例如改一个生成物）能被 CI 抓到（用一次性分支验证后删除）。

**出口**：命令 + workflow + 一次红/绿对照证据。

---

## 波次 1：协议与会话对称化（4 路并行，全部依赖 W0 合并）

### 卡 W1.1 —— schema v3（协议唯一事实源）

**目标**：按实施方案 §4 修改三份 TOML，产出 `protocol_version=2` / `schema_rev="3"`。

**允许写**：`protocol/schema/protocol.toml`、`protocol/schema/errors.toml`、`protocol/profiles.toml`（仅当需要）、`protocol/README.md`。

**必做**：
1. `[meta]`：`protocol_version = 2`、`schema_rev = "3"`。
2. `[media.header] size = 20`，新增 `stream_id`(offset16,u8)、`reserved`(17,u8)、`display_id`(18,u16)。
3. `[session.input] direction = "both"`；新增 `direction_hint`、`x_norm`、`y_norm`；`x`/`y` 的 doc 标注 deprecated 且"新写入禁止使用"。
4. 新增 `[session.grant] id=11`（`grant_id`/`direction_hint`/`holder`/`expires_at_ms`/`revoked`）。
5. `[session.keyframe_request] direction="both"` + `stream_id`。
6. `[session.start.fields]` 新增 `roles`、`active_direction`、`coord_space`。
7. `[constants] capability_prefixes`。
8. `errors.toml` 新增 4 条：`ROLE_CONFLICT`=14、`GRANT_DENIED`=15、`CAPABILITY_UNSUPPORTED`=16、`LEASE_EXPIRED`=17。

**注意**：`model.py` 会校验 session 消息数/ id 连续 / signaling 恰好 12 条 → 新增消息后必须同步该校验常量（这属于 codegen 包，见 W1.2；两包必须同一个 agent 或紧邻合并）。

**验收**：`python protocol/codegen/gen.py --check` 在**未重新生成**时应报漂移（预期），重新生成后 exit 0；三份 TOML 的 `schema_rev` 一致。

**出口**：TOML diff + `gen.py` 输出 + 新消息字段表（写进 `protocol/README.md`）。

---

### 卡 W1.2 —— codegen 与契约门禁扩到 28 项

**目标**：让生成器支持新字段/新消息，并让 `contract_check.py` 从 21 项升到 ≥28 项，且每项新检查都有反证夹具。

**允许写**：`protocol/codegen/**`、`tools/ci/contract_check.py`、`tools/ci/rules.toml`（仅 `contract` 段与 `schema_rev_max`）、`tests/fixtures/violations/**`、`tests/contract/fixtures/**`、`tools/ci/runall.py`（仅 `EXPECTED_FIXTURES`）。

**必做**：
1. `model.py` 常量同步（消息计数 → 23 session+signaling 总数、媒体头 size=20 的 offset 校验）。
2. C++ 生成物 `MediaHeader` 加 3 字段 + `static_assert(sizeof(MediaHeader)==20)`。
3. Dart/Go 生成物同步；**Dart 侧顺带把 `emit_dart.py:115` 的"10 会话 + 7 信令"注释改成动态数字**。
4. 新增 7 项契约检查：grant 三端一致、`capability_prefixes`、媒体头 3 个 offset、`x_norm` 必填、deprecated 字段不得出现在写入路径、`roles` 取值、新 4 错误码。
5. 每个新检查配一个 `tests/fixtures/violations/*` 夹具，并在 `runall.py:EXPECTED_FIXTURES` 注册（selftest 从 10 → 17）。

**验收**：`python tools/ci/runall.py` 五道门禁 PASS 且 `contract` 报 ≥28 项；`--selftest` 17/17 DETECTED；`bash tools/test/interop-codec.sh` Go↔C++ 逐字节一致。

**出口**：门禁 JSON 输出 + selftest 输出 + 生成物哈希写进 `protocol/gen/manifest.json`（自动）。

---

### 卡 W1.3 —— 会话双向化（最大的一张卡）

**目标**：把"一个方向"的会话驱动改成双向：`PeerSession` + `InputGrant` + 媒体多路复用；旧 `RunHost`/`RunClient` 变薄壳，**不改既有 252 个测试的语义**。

**允许写**：`native/common/include/nycdesk/session/peer_session.hpp`、`input_grant.hpp`、`native/common/src/session/peer_session.cpp`、`input_grant.cpp`、`native/common/src/session/host_runner.cpp`、`client_runner.cpp`（仅改造成薄壳）、`tests/native/input_grant_test.cpp`、`tests/native/peer_session_test.cpp`、`native/CMakeLists.txt`（只加新测试目标）。

**必须实现的语义**：
1. `InputGrant`：`Grant` 已有未过期租约 → `Busy`；`Accept` 无租约 → `GrantDenied`；过期 → `LeaseExpired`；`Revoke` 幂等。
2. `PeerSession`：`negotiate(hello) → (可选 SRP) → start(roles/active_direction) → 双向 pump → bye`；每方向独立的 `ReleaseAll` 触发（BYE / 通道 Closed / 3s 无字节）。
3. 媒体：按 `MediaHeader.stream_id` 分流到对应方向的 `FrameAssembler`；两个方向可同时收帧。
4. `hello.version` **必须真正校验**，低于本端 → `VERSION_UNSUPPORTED` 并关闭（修 F-05）。

**必测（反证优先）**：无租约发 Input 被拒 + 审计事件；租约过期被拒；两方向同时视频不乱序不串流；对端 BYE 后两方向各自注入端收到 `ReleaseAll`；版本不符被拒。

**验收**：`cmake --build build/native && ctest --test-dir build/native --output-on-failure` 全绿（套件从 24 → ≥28）；`bash tools/test/smoke-transport.sh`、`powershell -File tools/test/smoke-e2e-srp.ps1`、`powershell -File tools/test/smoke-video-e2e.ps1` **不改脚本**仍通过。

**出口**：新增/变更契约清单（函数签名 + 状态码）+ ctest 输出 + 三个既有脚本输出。

---

### 卡 W1.4 —— transport 抽象与 Windows 侧对齐

**目标**：把 `socket`/`tls` 的"接口在 common、实现在平台"真正落成可扩展形态，并新增 `CreateDisplayEnumerator` 拆分点。

**允许写**：`native/common/include/nycdesk/transport/**`、`native/common/include/nycdesk/platform/**`（新建）、`native/win_media/socket_win.cpp`、`native/win_media/display_win.cpp`、`native/win_media/win_internal.hpp`、`native/win_media/CMakeLists.txt`、`native/CMakeLists.txt`（仅新增测试目标注册）、`tests/native/transport_contract_test.cpp`（新建）。

**必做**：
1. `transport/net.hpp`：`Listener`/`Dial`/`Deadline` 的稳定契约（含 `Dial(timeout)` 语义、`SetNoDelay`、`SetKeepAlive`）。
2. `transport/tls_provider.hpp`：把 `DialTls` 拆成 `TlsProvider{Handshake, Read, Write, NegotiatedVersion, PeerPin}`，让 Linux 换实现时不改会话层。
3. `platform/display.hpp`：`EnumerateDisplays()` + `DisplayInfo` 从 `MediaEngine` 解耦（Windows 实现搬自 `display_win.cpp`）。
4. Windows 侧全部适配新头，行为不变。

**验收**：`ctest` 全绿（含新 `transport_contract_test`：超时语义、EOF 区分、pin 校验失败路径）；`native/win_media` `/W4 /WX` 零告警；`tools/ci/boundary_check.py` 仍 PASS（不得把平台头漏进 common）。

---

### 卡 W1.5 —— viewer 契约 + offscreen 参考实现（并行解耦点）

**目标**：交付 `media/viewer.hpp`（`VideoRenderer`/`LocalInputSource`）与一个 **offscreen 参考实现**，让双向会话在没有任何 GPU/窗口/手机的机器上可测。

**允许写**：`native/common/include/nycdesk/media/viewer.hpp`、`input/local_input.hpp`、`native/common/src/media/offscreen_renderer.cpp`、`native/common/src/input/local_input_stub.cpp`、`tests/native/viewer_contract_test.cpp`、`native/CMakeLists.txt`。

**接口**：直接采用实施方案 §5.1 的头文件（签字即冻结）。补两条纪律注释：① `Present` 必须在下一帧前返回，禁止阻塞在 UI 线程；② `LocalInputSource::Stop` 幂等，且 `ReleaseAll` 后必须回到"未捕获"状态。

**offscreen 渲染器**：把解码帧写 BMP（复用 `media/bmp.hpp`），文件名 `frame_<stream_id>_<frame_id>.bmp`，用于 L3/L4 回放断言；`LocalInputSource` 的 stub 从 NDJSON 文件回放事件（复用现有 `--input-script` 格式）。

**验收**：`ctest` 新套件 `viewer_contract` 全绿（含：Present 后文件存在且尺寸正确、stub 回放顺序与文件一致、Stop 两次不崩、ReleaseAll 后被标记未捕获）；`boundary_check` PASS。

**出口**：头文件即契约 + 一个能跑的双向回环 demo（可用 `nycdesk_peer --both --offscreen` 在 W2.3 前先手搓）。

---

### 卡 W1.6 —— 信令补齐（candidate 推送 / relay / 身份绑定）

**目标**：让跨 NAT 与"任意一端发起"成为可能。

**允许写**：`server/signaling/internal/app/**`、`internal/registry/**`、`internal/wire/**`、`server/signaling/test/**`、`server/signaling/cmd/signtool/**`。

**必做**：
1. `candidate`(104) 收到后向同 session 对端连接**转推**（现在只回执，`registry.go:420-444`）。
2. `app.Serve` 增加 `MsgSignalingRelay`(105) 分支（`registry.go:446-474` 已实现但不可达）。
3. `connect`(103) 增加请求方 `pub_key` 校验（TOFU；不一致 → `AUTH_FAILED`，不得静默接受）。
4. `--log-level` 真正生效（至少过滤 info/warn/error），`--hook-addr` 若保留必须真的监听健康检查，否则删掉参数并写进文档（**不留假接口**）。
5. `Run` 关闭时等待在飞连接（`sync.WaitGroup` + ctx 取消），与注释一致。

**必测**：`go test ./... -race` 全绿；新增 5 个用例：候选转推到达对端、relay 分支可达、公钥不符被拒、关闭时无 goroutine 泄漏（`go test -race` + `-count=1` 跑两遍）、**进程重启后旧 session 失效且重新 `lookup` 可达**（B4 #4 的闭环缺口）。

---

### 卡 W1.6b —— 安全闭包（R-10 pin 接入 / R-11 记录层用例）

**目标**：关闭 D-052 里两条未闭环项：R-10（pin/TOFU 未接入 `TlsProvider::PeerPin`）与 R-11（TLS 记录层分片/extra 明文无用例）。

**允许写**：`native/common/include/nycdesk/transport/tls_provider.hpp`（仅 `PeerPin` 契约注释与签名对齐）、`native/win_media/tls_schannel.cpp`、`native/win_media/tests/**`、`native/win_media/CMakeLists.txt`、`tests/native/tls_loopback_test.cpp`（新建）、`reports/evidence/p2-b4-fault/**`。

**必做**：
1. **R-10**：把 `pin_store` 接入 `TlsProvider::PeerPin`，握手期完成 SPKI pin 校验；pin 不符必须握手失败而非事后拒绝。
2. **R-11**：补 7 类记录层用例（见计划 §4.4 第 1–7 项：多 record、record 中夹 extra 明文、逐字节头、超长记录、零长应用数据、分片跨读边界、握手期/应用期切换）。
3. 记录层用例进入 ctest（`tls_loopback_test`），不得只做一次性探针。

**验收**：`tls_loopback_test` 7/7 通过并进默认 ctest；pin 不符场景有独立断言；`boundary_check` 仍 PASS；证据含 ctest 原始输出与 `git rev-parse HEAD`。

**出口**：R-10/R-11 各有独立证据；D-052 正式记关闭；**关闭前 G1/G4 不得记绿**。

---

## 波次 2：三平台并行（依赖 W1 全部合并）

### 卡 W2.1 —— Windows 渲染器
**允许写**：`native/win_media/render_win.cpp`（新建）、`win_internal.hpp`、`CMakeLists.txt`。
**契约**：实现 `CreateVideoRenderer`（实施方案 §5.1）；D3D11 + 共享纹理交给 Flutter `Texture`（`native/ffi` 在 W2.4 建，先给 C 接口 `void* CreateRendererForTexture(int64_t texture_id)`）。
**必测**：解码帧 → 纹理句柄非 0；尺寸变化 `Resize` 后仍可 Present；60 帧图案 SSIM ≥0.998（复用 `tests/hil/gcad0/ssim_compare.py`）；帧**不经过** Flutter 图像管线（代码审查 + `grep ImageProvider` 零命中）。
**出口**：`render_win` 目标零告警 + SSIM 证据。

### 卡 W2.2 —— Windows 本地输入采集
**允许写**：`native/win_media/local_input_win.cpp`（新建）、`win_internal.hpp`、`CMakeLists.txt`。
**契约**：实现 `CreateLocalInputSource`；鼠标相对/绝对双模式、键盘 set-1 扫描码、滚轮 120 倍数；窗口失焦/停止采集必须 `ReleaseAll`。
**必测**：事件序列与人工操作逐条比对（录一份 NDJSON）；失焦后无卡键；`Stop` 后不再产生事件。
**出口**：NDJSON 录制 + 回放对比证据。

### 卡 W2.3 —— peer 单二进制
**允许写**：`native/peer/**`（新建）、`native/CMakeLists.txt`。
**契约**：`nycdesk_peer --listen <addr:port> [--allow-control] | --connect <addr> [--control] | --both`；旧 `nycdesk_host`/`nycdesk_client` 保留为薄壳别名一个版本。
**必测**：`--both` 自连回环（L4）通过；`--help` 打印全部角色；非法组合返回 2。
**出口**：`tools/test/matrix/loopback.sh` 通过。

### 卡 W2.4 —— Flutter FFI v1 + 产品 UI 壳
**允许写**：`apps/desktop_ui/**`、`native/ffi/**`（新建）、`docs/desktop-ffi-v1.md`（新建）。
**契约**：`docs/desktop-ffi-v1.md` 冻结 C ABI（实例创建/销毁、事件回调、纹理 id、输入注入、错误码、字符串所有权、线程模型）；Dart 侧 `lib/native/ffi.dart` 只做薄绑定。
**必测**：`flutter analyze` 0 问题、`flutter test` 覆盖（连接页空输入/错误配对码/超时/重试/成功）、`dock` 纹理在窗口缩放后不花屏。
**出口**：FFI 文档 + widget 测试 + 手动验收记录。

### 卡 W3.1 —— Linux 基础层（socket / TLS / CMake）
**允许写**：`native/linux_media/**`、`third_party/mbedtls/**`（vendored，含 LICENSE 与 SBOM 条目）、`native/CMakeLists.txt`。
**契约**：`OpenListener`/`DialTcp`/`TlsProvider` 三件套；`TlsProvider` 必须支持 pin 与 `NegotiatedVersion`。
**必测**：Linux 上 `ctest` common 全绿；与本机 Windows host 互连（TLS1.3 + pin）成功；pin 不符被拒。
**出口**：Linux CI job + 互连证据。

### 卡 W3.2 —— X11 捕获与显示器枚举
**允许写**：`native/linux_media/capture_x11.cpp`、`display_x11.cpp`、`CMakeLists.txt`。
**契约**：`CaptureBackend` 三级阶梯映射（XShm → XComposite 命名窗口 → XGetImage 兜底）；`display_id` 与 RandR 输出对应。
**必测**：真实 X11 会话下 30fps、非黑帧比 ≥ 既有门槛、拔插显示器后 `EnumerateDisplays` 正确、无 MIT-SHM 时降级不崩。
**出口**：`reports/g4-linux-capture.md` + BMP 证据。

### 卡 W3.3 —— XTest 注入 + evdev 采集
**允许写**：`native/linux_media/xtest_backend.cpp`、`local_input_evdev.cpp`、`keymap_evdev.cpp`、`CMakeLists.txt`。
**契约**：`InputBackend` + `LocalInputSource`；evdev code → set-1 扫描码映射表要有单测（禁止位运算猜测，见 `media/scancode.hpp:17-19`）。
**必测**：映射表 30 个常见键的对照表测试；注入后 `xdotool getmouselocation` 位置一致；无 `/dev/input` 权限时如实返回 `PermissionDenied`。
**出口**：映射表测试 + 真机注入证据。

### 卡 W3.4 —— Linux 编解码（VAAPI + openh264 回退）
**允许写**：`native/linux_media/vaapi_encoder.cpp`、`openh264_encoder.cpp`、`decoder_vaapi.cpp`、`decoder_openh264.cpp`、`third_party/openh264/**`、`CMakeLists.txt`。
**契约**：`CreateVideoEncoder`/`CreateVideoDecoder`；能力探测如实返回（无 VAAPI 必须 `NotSupported` 而不是假成功）；H.265/444 仍 `CODEC_UNSUPPORTED` 并显式日志。
**必测**：能力探测用例（有/无 VAAPI 两种环境）；编码→解码往返 PSNR ≥ 既有门槛；软编回退路径可达。
**出口**：两种环境证据 + SBOM 条目。

### 卡 W3.5 —— Linux 渲染 + peer CLI
**允许写**：`native/linux_media/render_x11.cpp`、`native/linux_media/main_linux.cpp`、`CMakeLists.txt`。
**契约**：`CreateVideoRenderer`（X11 PutImage 起步，后续 GL）；`nycdesk_peer` 的 Linux 入口。
**必测**：Linux→Windows 主控全链路（画面+输入）通过；窗口缩放不花屏。
**出口**：`reports/g4-l-w.md`。

### 卡 W4.1 —— Android 工程骨架 + 信令客户端
**允许写**：`apps/android/**`、`tools/hil/android_probe/**`（把探针迁进正式工程并改成用生成物）。
**契约**：Kotlin 工程（`com.nycdesk.app`），信令客户端用**生成的 Dart 或 Go 生成物**，不得手写 JSON（修 F-13）；签名配置 debug/release 分离。
**必测**：`./gradlew test` 通过；建连真信令服务器注册/查码；APK 可安装。
**出口**：APK hash + 设备信息 + 测试报告。

### 卡 W4.2 —— Android 控制端
**允许写**：`apps/android/android/src/main/kotlin/com/nycdesk/control/**`。
**契约**：MediaCodec 解码 → `SurfaceView`；`MotionEvent`/`KeyEvent` → Input 消息（坐标按 0..10000 归一化）；键位映射表有单测。
**必测**：真机 A→W 画面 ≥24fps、点击落点误差 ≤2px、返回键生效、前后台切换恢复。
**出口**：`reports/g4-a-w.md` + 录屏。

### 卡 W4.3 —— Android 被控端（**开工前必须有 D-052**）
**允许写**：`apps/android/android/src/main/kotlin/com/nycdesk/host/**`。
**契约**：`MediaProjection` + `MediaCodec(COLOR_FormatSurface)` 编码；注入按 D-052 选定路径实现；**能力受限必须如实写进 `DOC/STATUS.md` 支持矩阵**（例如 AccessibilityService 无相对鼠标/滚轮）。
**必测**：真机 W→A 画面 ≥24fps、点击/滑动生效、被控时手机亮屏保持、用户取消录屏授权后优雅失败。
**出口**：`reports/g4-w-a.md` + 能力限制清单。

### 卡 W4.4 —— Android HIL 矩阵与签名 APK
**允许写**：`tools/hil/**`、`apps/android/**/build.gradle.kts`。
**必测**：至少 Redmi K40 + 一台较新机 + 一台低配机；每台保存 APK hash/设备型号/系统版本/日志摘要。
**出口**：矩阵表 + 签名 APK + 卸载清理验证。

---

## 波次 3：矩阵验收（单 agent 串行，避免抢机器）

### 卡 W5.1 —— 3×3 双向矩阵 e2e
**允许写**：`tools/test/matrix/**`、`reports/g4-<dir>.md`（6 份）。
**要求**：每条方向跑「连接→画面→输入→断线重连→正常结束」，退出码 0；证据目录含两端机器信息、exe/apk hash、时间、原始输出、指标。同平台 W↔W 复跑作为回归。
**出口**：6 条方向全绿或明确 `DEFERRED` + 解锁条件。

### 卡 W5.2 —— 每对 30 分钟长稳
**允许写**：`tools/test/longrun_matrix.ps1`、`reports/g4-longrun-<dir>.md`。
**要求**：1800s、≥32400 帧、末 5 段 fps ≥18、RSS 漂移 <5%、无未释放按键、无重连暴增。**不得改阈值**。
**出口**：6 份长稳报告或按实际可测范围写 `DEFERRED`。

### 卡 W5.3 —— 三平台打包与发布链路
**允许写**：`packaging/**`（新建）、`.github/workflows/release.yml`、`docs/release.md`。
**要求**：Windows MSIX/portable、Linux AppImage/tar、Android 签名 APK；安装、卸载、升级、回滚四项各一次证据；SBOM（CycloneDX）随包生成。
**出口**：四个安装包 + 四项验证证据 + SBOM。

---

## 分派速查表

| 波次 | 卡 | 建议并发 | 冲突面 |
|---|---|---|---|
| 0 | W0.1 / W0.2 / W0.3 / W0.5 | 2–4 | 互不重叠（仅 W0.5 与 W0.2 同碰 `runall.py` → **同 agent 串行**） |
| 1 | W1.1+W1.2（同 agent）/ W1.3 / W1.4+W1.5 / W1.6 | 4 | W1.1 与 W1.2 强耦合 → 一个 agent 连续做 |
| 2 | W2.x / W3.x / W4.x | 3 | 三条线目录完全不重叠 |
| 3 | W5.1 → W5.2 → W5.3 | 1 | 都要独占真机/端口 |

**给 lead 的分派提示**：每张卡派出去时，同时给出「本次允许写的路径」和「完成后要交的四件套」。agent 若在卡外发现问题，只写 `reports/<卡号>-discovery.md`（F-NN 编号），不要顺手改。
