# P2-0.3 文档状态统一（2026-11-24 11:45）

目标：支持矩阵、消息数、P1/P2 边界、E9 状态、Flutter/Android 状态在所有“当前状态”文档中一致；
历史报告只修正措辞、不改历史事实。

## 修正清单

| 文件 | 修正前 | 修正后 |
|---|---|---|
| `protocol/README.md` | 17 条（10 会话 + 7 信令）、id 101–107 | **22 条（10 + 12）**、id 101–112，补 `register_reply`/`lookup_reply`/`connect_reply`/`candidate_reply`/`ping_reply` 五行 |
| `protocol/codegen/README.md` | 17 条；「C++ 不生成 JSON 编解码」；「Dart 生成物无编译校验」 | 22 条；C++ 已由 `emit_cpp.py` 生成 `protocol_codec_gen.hpp`（P1-2）；Dart 已 analyze/test 通过（S0） |
| `README.md` | 「P1 进行中，E2/E3/E6/E9 ⛔」；Flutter「未加 PATH」 | 「P1 收口，G1 待 E9 签字」；最新方案指向 2026-11-24 复核方案 + P2 任务表；Flutter 已入 PATH、S0 构建通过 |
| `apps/desktop_ui/README.md` | 7 条信令消息 | 12 条信令消息；状态改为 S0 就绪 |
| `apps/android/README.md` | 「BLOCKED：无 Flutter/Android SDK/NDK/Gradle」 | 「未开工（P2-C）」；SDK/许可证就绪、仍无 APK；`maven.google.com` 超时需代理/镜像 |
| `native/linux_media/README.md` | 「计划落位（P1 实现）」 | 「计划落位（P2 实现）」 |
| `DOC/plan/P1-implementation-tasks.md` | §0.1：win_media 1687 行、Flutter 未加 PATH、门禁 4 PASS/ctest 14/contract 18/dup 2.24%、旧遗留 | win_media 4085 行；Flutter/Android SDK 就绪；门禁 5 PASS / ctest 25 / selftest 10 / contract 21 / dup 3750；遗留改为 E9 R-10/R-11 + 外部签字；P1-7 增加「工具链已就绪、业务 UI 属 P2-A」注记 |
| `reports/stage-p1-g1-exit.md` | E8：ctest 24/24、metrics 0.8239、dup 1.69% | ctest 25/25、metrics 0.8249、dup 1.57%；基线更新到 §35 |
| `reports/stage-a-gates.md` / `stage-a-qa.md` / `DOC/plan/P0-implementation-tasks.md` | 含「17 条消息」历史表述 | 改为「当时 17 条」并注明现为 22 条（不改历史结论） |
| `tools/ci/rules.toml` | 注释写「实测 4760、判红」 | 注释写「2026-11-24 实测 3750，余量 250；曾 4760 已回落」 |
| `tools/test/ci_selftest.sh` | 7 夹具 / 四门禁 | 10 夹具 / 五门禁 |
| `tests/hil/gscreen0/README.md`、`tests/hil/longrun/README.md` | 「win_media 仍是空实现」 | Windows 捕获/注入已实现；阻塞原因改为物理环境/长窗口与 Linux |

## 验证

- `grep "17 条消息"` 在 README、protocol、apps、DOC/plan/P1 中 **0 命中**（历史报告已改措辞）。
- `runall.log`：5/5 PASS（dup 3750/239208 = 1.5677%、boundary 0、contract 21、secret 0、metrics 0.8249）。
- `encoding.log`：default/GBK/UTF-8 + GBK 单门禁 **4/4 PASS**。

## 未纳入本批

- `DOC/STATUS.md` 单表（任务卡 W0.4）尚未创建；当前仍以 `coord/status.md` 为状态事实源，README 只放稳定事实。
- 三平台方案 §1.3 的其余记账项（信令内存态、metrics 写副作用、qa 测试自述矛盾）属 P2 后续。
