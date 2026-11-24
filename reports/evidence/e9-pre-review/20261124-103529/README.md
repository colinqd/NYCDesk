# E9 内部红队预审（2026-11-24 10:35）

- 方式：独立子智能体只读审查 `docs/service-ipc-preprint.md`、`reports/e9-security-review-package.md` 与对应源码；
  lead 逐条回读源码复核，只保留**已证实**项。
- 结论：**有条件可送审**。两处口径误述已在本轮修正；四条代码/接入风险登记为 R-10..R-13，未修，交评审人裁定。

## 1. 已修正的口径误述

| 位置 | 原文问题 | 修正 |
|---|---|---|
| `reports/e9-security-review-package.md` §2.2 | 写「证书 pin（TOFU，`crypto/pin_store`）用于信令链路」，实际产品只用 `--tls-pin` | 改为「`--tls-pin` 显式配置；pin_store 已加固但未接入（R-10）」 |
| `docs/service-ipc-preprint.md` §1、§2、§4.4 | 写「TOFU 记录落在 pin_store」「凭据一律 DPAPI」被读成现状 | 增加「现状（P1）」条：明文 pin + 文件 DACL、未用 DPAPI；DPAPI 标注为目标态 |
| `reports/e9-security-review-package.md` §6 | `ctest 24/24` | 改为 `25/25`（P1-10 新增 1 例后） |

## 2. 新增风险登记（未修）

| 编号 | 位置 | 事实 | 影响 |
|---|---|---|---|
| R-10 | `native/host/main.cpp:197`、`native/client/main.cpp:540-552` | pin 来自 `--tls-pin`，`pin_store` 仅单测调用 | TOFU 能力未进产品；G2 前需接入计划 |
| R-11 | `native/common/src/transport/channel.cpp:52`、`native/win_media/tls_schannel.cpp:107-121` | recv 超时 0；`ReadRecord` 先读 5B 头再读体，体未到即返回 false，已读头丢弃 | 分片记录会错帧；长跑/大帧放大 |
| R-12 | `channel.cpp:255-256`、`channel.cpp:148-154` | 队列满停读，但存活按「收到字节」计时 | 慢消费者被误判链死并重连 |
| R-13 | `native/common/src/input/input_pipeline.cpp:205`、`native/common/src/crypto/srp6a.cpp:830-837` | `Flush()` 吞 `DeliverPendingMove()` 错误；SRP M1 不匹配仍写 `session_key` | 点击可能落旧坐标；依赖调用方 gate `ok` |

## 3. 已核一致（可答复评审人）

- K = H(PAD(S))、M1/M2 定长填充与 `srp6a.hpp` 注释一致；
- a/b/salt 来自 `BCryptGenRandom`（D-018），`native/common/src` 无 `mt19937/random_device`；
- M1/M2 用常量时间比较；
- TLS 1.2 回退只由本机 `AcquireCredentialsHandle` 失败触发，握手后复核 `dwProtocol`，对端无法降级；
- 文件 DACL 组合与 POSIX 0600、锁超时 `Busy` 语义与 R-2 描述一致。

## 4. 边界

- 本轮不改功能代码、不改判据、不代签；R-11..R-13 是否 G1 前必修由评审人裁定。
- 预审不替代外部评审；E9 仍为 BLOCKED-EXTERNAL。
