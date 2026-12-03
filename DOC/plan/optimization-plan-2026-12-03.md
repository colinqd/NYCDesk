---
status: active
as_of: 2026-12-03
owner: project-maintainer
head_commit: d6ca412b
scope: 2026-12-03 整体审查的结论与分批实施计划；状态数字仍以 DOC/STATUS.md 为准
---

# 整体审查与优化实施计划（2026-12-03）

三份只读审查并行完成，共 **75 条问题**（传输/会话/安全 14 条、平台层与主控端 34 条、质量体系 27 条）：

| 审查 | 文档 | 结论 |
|---|---|---|
| 传输 / 会话 / 安全 | [review-transport-session-security.md](review-transport-session-security.md) | 链路最贵的错误是**会话状态直接接到注入状态**上，以及**"写不完"被表达成"链路死了"** |
| 平台层与主控端 | [review-platform.md](review-platform.md) | 平台层的手艺比名声好，34 条全在**编排层**，且四条 P0 是同一个病：代码做的和文档写的不是一件事 |
| 质量体系与交付可信度 | [review-quality-trust.md](review-quality-trust.md) | 今天的绿色绝大部分是真的，但**"能不能变红"这件事本身没有护栏** |

## 0. 一句话结论

这个项目现在缺的不是功能，也不是测试数量，而是**三处"看起来在守、实际没人试过"**：

1. **文档承诺了不存在的机制**（keyed mutex 全仓零命中；`host_recv_us` 报的不是接收时刻；STATUS 里四项视口数字全仓无证据）。
2. **判据自己不受约束**（9 道门禁的阈值在一个无守卫的 TOML 里，改一个字符就能把 dup 从红改绿；`SELFTEST_GATES` 只有 7 项，`metrics`/`common_sync` 从未被证明能红）。
3. **断言在条件永不成立**（`session_control_test.cpp:92` 把四条断言整段包进判空失败分支，ctest 一直报 Passed）。

这三处合起来说明一件事：**"测试通过"和"这段代码被验证过"目前是两件事**。

## 1. 用户能撞上的（跨三份审查合并排序）

排序标准是「普通操作 + 概率不低」，不是 P0/P1 标签。

| # | 症状 | 证据 | 修法 | 量 |
|---|---|---|---|---|
| 1 | **Windows 主控每次右键都变成远端左键点击**，右键菜单永远打不开，且那个左键落在想右键的位置上 | `apps/desktop_ui/lib/src/session/session_shell_page.dart:1837`、`:1866` 硬编码 `desktopButtonLeft`；`desktopButtonRight/Middle` 全仓只有 `desktop_native.dart:105-106` 两行定义、零使用 | 按 `event.buttons` 分派 | S |
| 2 | **按住鼠标停 3 秒，远端把键放掉**（拖窗口拖到一半掉下来）；之后 Bye 又因"只释放一次"的闩锁放不掉此刻按着的键 | `peer_session.hpp:78` `silent_release_ms{3000}` + `peer_session.cpp:159-165` `Fire(SilentTimeout)`；`host_runner.cpp:204-216` 的 `released` 闩锁 | 判据收窄为 `Bye/PeerError/ChannelClosed/LocalClose`，删闩锁（`ReleaseAll` 本就幂等） | S |
| 3 | **远端断掉后界面仍写"会话进行中"**，输入继续投进死会话，`FAILED` 里的 pin 不匹配文案永远到不了 UI | 原生发 `CONNECTED/DISCONNECTED/FAILED`（`nycdesk_ffi.cpp:640-660`），Dart 唯一回调体只认 FRAME_* / FILE_*（`desktop_native.dart:310-352`）；`sessionRunning` 是配对时刻快照 | 生命周期事件接线成活值 | S |
| 4 | **多屏时"看 A 屏点 B 屏"**：每次重建纹理把 `selectedDisplayId`/`displays` 清回默认 | `ffi_pairing_gateway.dart:585-590` 的 `_live` 整体替换 | 改 `copyWith` | S |
| 5 | **弱网下点击慢几秒 → 连接已断开 → 刚才那几下没了** | `net_socket.cpp:38-66` 整块阻塞写、超时即判死；`channel.cpp:241-259` `FlushLocked` 一次交整块；`tx_offset_` **写前恒 0**（部分写机制从未接通） | 有界增量写，断链判据只留 rx 静默 | M |
| 6 | **会话已在跑时再调 `connect*`/`listen*`**：MSVC 下报 `-6 连接参数处理异常`（契约要 `-9`），MinGW/Linux 下**永久挂死**，窗口失去响应 | `nycdesk_ffi.cpp:389-391` 持锁调 `SetError`，`SetError:198-202` 再锁同一把非递归锁 | 两处改裸 `return` + ctest | S |
| 7 | **被控端在公网上"明明开着却连不上"**：认证失败与服务失败共用 serve 退避，退避期间端口是关的 | `main.cpp:1740-1752` + `srp_handshake.cpp:522-535` | 两类失败分开计数与退避 | M |
| 8 | **`--allow-unauthenticated` 时注入默认开启**（Windows 不给 `--no-input` 就等于允许注入） | 见 review-transport §4.2 | 不认证即不允许注入，Linux/Windows 对齐 | S |

## 2. 结构性根因（四类病）

1. **状态被直接接线，而不是被拥有**：会话状态 → 注入状态、布局 pass → 几何变化、`released` 闩锁 → 释放时机。今天已经因此修过三次（ack 谎报、心跳永久停、3.3Hz 自激）。
2. **文档与事实漂移**：keyed mutex 不存在、`host_recv_us` 名不副实、STATUS 四项视口数字零证据、`--serve × --via-relay` 是跑不到的分支。
3. **判据不受约束**：门禁阈值无守卫、两条门禁从未被证明能红、断言在永不成立的条件里。
4. **"成功"判据取自近似物**：`send_queue_frames` 实际是分片条数、`host_recv_us` 不是接收时刻、`Invoke-CalibrationTap` 用"事件条数变多"代替"这次点击的结果"。

## 3. 分批实施计划

每批一条线程、一个分支、一份报告；Captain 在合并 head 上复核门禁与测试后合并推送。

### 批次 1（今天，零产品风险，全部是"删错代码/收窄判据"）

| 子批 | 内容 | 判据 |
|---|---|---|
| B1-a 主控端与 FFI | 右键/中键分派；`_live` 改 `copyWith`；生命周期事件接线；纹理桥注销先置 `expired`；屏表读取夹到 `total`；`Present` 前判 `GetDeviceRemovedReason`；`SetError` 自锁两处 | 每条都有"现在红、修完绿"的单测或 ctest；`flutter analyze` 0 issue |
| B1-b 传输面四条 S | release 判据收窄 + 删闩锁；`IsByeJson` 正面判据（键集合 ⊆ {code, reason}）；未知消息限速；IDR 记账搬到真正出 IDR 处；`send_queue_frames` 改名/改义 | 1.1 的反向断言必须证明"不改就红"；ctest 全绿 |
| B1-c 质量护栏 | `session_control_test.cpp:92` 守卫修复；新增第 10 道 `rules_guard.py` + `rules.lock.json`；dup 棘轮 `dup_baseline.json` + `--only` 打 `PARTIAL:`；`status_probe.py`；STATUS 四行零证据标 `未验证` | `ctest -R session_control -V` 出现 `lock_state_watch source=`；改 `rules.toml` 一个字符必须被第 10 道拦下 |

### 批次 2（结构性，按依赖）

- **通道写有界增量 + 断链判据只留 rx 静默**（107 §2.1，M）。
- **serve 退避拆分 + 不认证不许注入**（107 §2.3 / §4.2）。
- **设备丢失可观测 + 重建设备路径**（108，TDR 后不再假装 `FRAME_READY`）。
- **解锁服务安装形态收紧**：binPath 必须落在受保护安装目录、启动校验自身路径、非安装目录拒绝启动（功能本身不进生产）。

### 批次 3（协议与安全，发版前必须完成）

- `bye` 正面判据（与批次 1 同族，但涉及 wire 语义，单独验证）。
- 证书 pin 纳入有效期/EKU（108 §4.1）。
- `--serve × --via-relay` 直接拒绝并删路径；`host_recv_us` 删字段并改两处文档。
- 管道口令 AEAD（不动 `schema_rev`，E9 前完成）。

### 批次 4（CI 可核对化与性能判据）

- `parity.py`（CI 9 个 job 与本地 `runall.py` 等价性）、`testcount.py`、Dockerfile 补 `libssl-dev`/`libopenh264-dev`、`ctest --no-tests=error`、Go `vet`/`-race`、Flutter `-j 1`、Android `--rerun-tasks`。
- `budgets.toml` 单源 + 三条无量纲性能判据下沉 ctest（fps / 首帧 p95 / 每切换 IDR 颗数）。
- `! grep` 死断言改正面判据。

## 4. 判据与护栏（本次新增的规矩）

1. **每条新断言必须附一条"我怎么让它红过"的记录**：具体输入或改动 + 观察到的红。试不出来的当场写 `NOT-PROVABLE` 并说明原因。不能试红的断言不算断言。
2. **门禁阈值变更必须同时更新 `rules.lock.json` 并在提交里写 `why`**。放宽与收紧都走这条路，否则第 10 道门禁会变成摩擦而不是护栏。
3. **`--only` 跑出来的绿必须自称 `PARTIAL:`**，不许冒充全绿。
4. **`STATUS.md` 的每个数字必须有当轮证据**；没有证据的标 `未验证`，不许写"通过"。
5. **文档承诺的机制必须能在代码里 grep 到**：keyed mutex 这类"写进文档但不存在"的条目，发现即改文档或补实现，不许留着。

## 5. 明确不做 / 推迟

- **WebRTC 不做**：媒体路径保持「同一条 TCP 首字节分流 + 20 B 头 + Annex-B H.264」。
- **PAKE 不做**（用户 2026-11 已定），会话 pin 下发已落。
- **双缓冲纹理不做**：`SHARED_KEYEDMUTEX` 会让 ANGLE 死锁；只有当 `Flush()` 的同步被证明不够时才单独立项。
- **远程解锁进生产不做**：阶段 2 安全桌面继续 `DEFERRED`，本次只收紧安装形态。
- **长稳 RSS 判据**：改量 `PrivateMemorySize64`（现量 `WorkingSet64`，是那条 5.64% 的直接成因），属判据定义变更，随批次 4 落地并记录。
