# W1.4 transport 抽象与 Windows 侧对齐 —— 证据（2026-11-24）

## 1. 结论

- **PASS（可测部分）**：`transport/net.hpp`、`transport/tls_provider.hpp`、`platform/display.hpp` 三个稳定契约已落地，Windows 侧（`socket_win.cpp` / `tls_schannel.cpp` / `display_win.cpp`）完成适配；新增 `transport_contract` 套件进 ctest。
- 回归：MinGW / GCC / Clang 均 **30/30**（原 29 + 新增 1 套）；MSVC `win_media` `/W4 /WX` **零告警**；五道门禁 **5/5**；`smoke-e2e-srp` **13/13**；`smoke-video-e2e` **ALL PASS**。
- TLS 真实握手与 SPKI pin 不匹配路径**不在本轮**：归 W1.6b 的 `win_media/tls_loopback_test`（本目录只证明"契约与适配层成立"）。

## 2. 交付与任务书对照

| 任务书要求 | 状态 | 落点 |
|---|---|---|
| `transport/net.hpp`：`Listener`/`Dial`/`Deadline` 稳定契约；`Dial(timeout)` 语义；`SetNoDelay`/`SetKeepAlive` | ✅ | [net.hpp](../../../native/common/include/nycdesk/transport/net.hpp)；`socket.hpp` 已删除，全部 include 改为 `net.hpp`；`DialTcp` 统一改名 `Dial` |
| `transport/tls_provider.hpp`：`DialTls` 拆成 `TlsProvider{Handshake, Read, Write, NegotiatedVersion, PeerPin}` | ✅ | [tls_provider.hpp](../../../native/common/include/nycdesk/transport/tls_provider.hpp)；`TlsSocket` 适配器把 provider 暴露为 `Socket`；`DialTls` 改为「Dial → CreateTlsProvider → Handshake」 |
| `platform/display.hpp`：`EnumerateDisplays()` 从 `MediaEngine` 解耦 | ✅ | [display.hpp](../../../native/common/include/nycdesk/platform/display.hpp)；Windows 实现复用 `media::win::EnumerateMonitors + ToDisplayInfos`，无第二套 id 规则 |
| Windows 侧全部适配新头，行为不变 | ✅ | `socket_win.cpp`（`Dial` + 两个 socket 选项）、`tls_schannel.cpp`（provider 化，保留 1.3 优先 / 1.2-legacy 回退 / 握手内 SPKI pin）、`display_win.cpp`（facade） |
| `transport_contract_test` 进 ctest（超时语义、EOF 区分、pin 失败路径） | ✅（契约层） | [transport_contract_test.cpp](../../../tests/native/transport_contract_test.cpp)，5 个用例；真实 SPKI pin 失败归 W1.6b |
| `boundary_check` 仍 PASS（平台头不得漏进 common） | ✅ | `PASS boundary files=13 violations=0` |

### 契约变更（下游必须知道）

1. `nycdesk::transport::DialTcp` → **`Dial`**；`nycdesk/transport/socket.hpp` **已删除**，统一 include `nycdesk/transport/net.hpp`。
2. 新增平台符号：`transport::CreateTlsProvider(TlsProvider**)`、`platform::EnumerateDisplays()`。Linux/Android 各平台必须提供实现（当前仅 Windows）。
3. `Socket` 新增 `SetNoDelay`/`SetKeepAlive`（基类默认 `Status::NotSupported`，平台实现覆盖）。
4. `DialTls` 签名不变，但 pin 校验现在发生在 `TlsProvider::Handshake` 内部；`negotiated_version` 返回 `"1.3"` / `"1.2-legacy"`。

## 3. 验收原始输出

| 项 | 结果 | 原始文件 |
|---|---|---|
| MinGW ctest | **30/30 passed**（含 `transport_contract`） | [ctest-mingw.out](ctest-mingw.out) |
| WSL GCC ctest | **30/30 passed** | [ctest-gcc.out](ctest-gcc.out) |
| WSL Clang ctest | **30/30 passed** | [ctest-clang.out](ctest-clang.out) |
| MSVC `win_media` `/W4 /WX` | **零告警**，`PASS：win_media 构建成功，零告警` | [msvc-build.out](msvc-build.out)（全文含 `[22/22]` 与告警计数 0） |
| 五道门禁 | `dup 0.013344`、`boundary violations=0`、`contract checks=28`、`secret leaks=0`、`metrics reuse=0.839` | [gates.out](gates.out) |
| SRP 冒烟 | `smoke-e2e-srp: PASS (13/13)` | [smoke-e2e-srp.out](smoke-e2e-srp.out) |
| 视频冒烟 | `RESULT: ALL PASS`（`ssim_y=0.9986`、`psnr_y=56.11`、`dropped=0`） | [smoke-video-e2e.out](smoke-video-e2e.out) |
| 基线 | HEAD + 工作树 diff 统计 | [rev.txt](rev.txt) |

> `reports/stage-b-metrics.md` 被 `runall.py` 重写（复用率 83.5% → 83.9%，共享行数 +525）：这是本轮新增契约头/测试后的**代码量变化**，判据阈值未改动。若不希望该生成物进入提交，请在提交前 revert 该文件。

## 4. 未覆盖与阻塞

- **真实 Schannel 握手 / SPKI pin 不匹配 / TLS 记录层分片**：`transport_contract_test` 用 `FakeProvider` 只验证「pin 失败 → 握手失败 → 流不可用」的契约；真实证书比对与 7 类记录层用例在 **W1.6b**（`tls_loopback_test`）。
- **`Dial` / `OpenListener` / `EnumerateDisplays` 的真实实现**：common 单测不链接平台库，只有 `transport_smoke_check.cpp` 的取址编译门禁 + 冒烟脚本覆盖；显示器枚举没有运行时断言（无头 CI 不可用）。
- **`SetNoDelay` / `SetKeepAlive`**：Windows 实现已编译，但未加运行时断言；Linux 实现随 W3.1。
- **`Deadline` 精度**：单测只断言 500ms 预算剩余 ≥450ms，不测纳秒级边界（调度抖动不可控）。
- **8 小时长稳 / 夜间门**：沿用 P2-B 的 `DEFERRED`，与 W1.4 无关。

## 5. 复现命令

```powershell
# 1) 三个编译器回归
cd d:\MyProg\NYCDesk\native
cmake --preset common-mingw-debug; cmake --build --preset common-mingw-debug; ctest --preset common-mingw-debug

# 2) MSVC 零告警（Git Bash；日志写文件后查看）
& "C:\Program Files\Git\bin\bash.exe" -c "cd /d/MyProg/NYCDesk && bash tools/build/build_win_media.sh"

# 3) 门禁 + 冒烟
python tools/ci/boundary_check.py
python tools/ci/runall.py
powershell -NoProfile -File tools/test/smoke-e2e-srp.ps1
powershell -NoProfile -File tools/test/smoke-video-e2e.ps1
```

WSL 侧：

```bash
wsl -d Ubuntu-22.04 -- bash -c "cd /mnt/d/MyProg/NYCDesk/native && cmake --build --preset common-gcc-debug && ctest --preset common-gcc-debug && cmake --build --preset common-clang-debug && ctest --preset common-clang-debug"
```
