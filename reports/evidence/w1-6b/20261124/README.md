# W1.6b 安全闭包（R-10 pin 接入 / R-11 记录层用例）—— 证据（2026-11-24）

## 1. 结论

- **PASS**：`native/win_media/tests/tls_loopback_test.cpp` 用**真实 Schannel 服务端 + 真实 TLS 1.3 记录**覆盖 R-11 的七类记录层场景（另含零长记录、16 KiB 最大记录），并覆盖 R-10 的「pin 不符必须在握手内部失败」。`tls_loopback: PASS 11/11`，已注册为 ctest 用例 `tls_loopback`。
- **PASS**：`win_media`（MSVC，`/W4 /WX /permissive- /utf-8 /EHsc`）**零告警**；`boundary_check` **`PASS boundary files=14 violations=0`**。
- **R-10**：本卡只做**测试侧断言**（`TlsProvider::Handshake` 内 SPKI pin 比对，不符 → `TLS_PIN_MISMATCH`，失败后流不可用）。`pin_store`/TOFU 落盘接入属会话层（另立卡 / W2），本卡未改动 `tls_provider.hpp` 契约，也不得据此记 R-10 全闭环。
- **R-11**：7 类全部落在自动化用例里（见 §2 对照表），不再依赖一次性探针；第 8 项 TLS 1.2-legacy 路径按计划在 1809 实机覆盖，本机只断言"协商版本与服务端一致"（`negotiated=1.3`）。
- **环境限制（如实记录）**：本机对**工作区路径下**的可执行文件限制写用户密钥容器（`NCryptCreatePersistedKey` → `0x80090010` / ACCESS_DENIED）。Schannel 服务端凭据只接受 `KEY_PROV_INFO` 指向的持久容器，因此 ctest 的二进制必须从工作区外运行；证据用 `NYCDESK_WIN_MEDIA_BUILD_DIR` 在 `%TEMP%` 做同口径构建后跑 ctest（详见 §4）。

## 2. 交付与任务书对照

| 任务书要求 | 状态 | 落点 / 用例 |
|---|---|---|
| R-10：pin 接入握手，pin 不符必须握手失败 | ✅（测试侧） | 用例 8：错 pin → `Status::TlsPinMismatch`（`TLS_PIN_MISMATCH`），且 `Recv` 仍 `IoError`；实现见 [tls_schannel.cpp](../../../../native/win_media/tls_schannel.cpp)（W1.4 已把 pin 比对放进 `Handshake`） |
| R-11-1 记录头分片（逐字节） | ✅ | 用例 1：`chunk=1` 读完记录头 + 记录体 |
| R-11-2 记录体分片 | ✅ | 用例 2：`chunk=3` |
| R-11-3 多 record 粘连（一次读到两条） | ✅ | 用例 3：两条 payload 由服务端连续发送（同一 TCP 段到达） |
| R-11-4 `SECBUFFER_EXTRA` 后跟下一条 record | ✅ | 用例 4：粘连后第二条记录内容完整、无明文丢失 |
| R-11-5 接收缓冲小于明文长度 | ✅ | 用例 5（4 KiB / cap 7）、用例 5c（16 KiB / cap 100） |
| R-11（补）零长应用数据记录 | ✅ | 用例 5b：`""` 记录被跳过，后续 `after-empty` 完整到达 |
| R-11（补）超长记录 | ✅ | 用例 5c：16 KiB 明文（`cbMaximumMessage` 上限）跨多次 Recv 按序完整 |
| R-11-6 慢发送不重置总 deadline | ✅ | 用例 6：服务端延迟 150 ms，握手预算 100 ms → `Timeout`，未因"有新数据"重置 |
| R-11-7 EOF 与 timeout 可区分 | ✅ | 用例 7a `Timeout` / 7b `IoError` |
| R-11-8 TLS 1.3 / 1.2-legacy 两条路径 | 🔶 1.3 本机；1.2-legacy `BLOCKED-EXTERNAL`（1809） | 用例 9：`NegotiatedVersion()=="1.3"` 且与服务端一致；1.2 见 [p1-e7 1809 证据](../../p1-e7/20261124-074410-1809/) |
| 用例进入默认 ctest，不得只做一次性探针 | ✅ | [CMakeLists.txt](../../../../native/win_media/CMakeLists.txt) `add_test(NAME tls_loopback ...)` |
| `boundary_check` 仍 PASS | ✅ | `boundary.out` |
| 证据含 ctest 原始输出与 `git rev-parse HEAD` | ✅ | `ctest.out`、`rev.txt` |

### 测试设计要点（为什么这样做）

1. **真回环，不是 FakeSocket**：`FragmentingSocket` 只限制底层 `Recv` 的返回字节数，TLS 记录仍由真实 Schannel 服务端产生 —— 只有这样才能证明 `DecryptMessage` 的 `SECBUFFER_EXTRA`/分片行为在任意切分下不丢、不串。
2. **证书不落仓库**：CNG 生成 2048-bit RSA（容器名 `NYCDeskW16b-<pid>`，进程退出即 `NCryptDeleteKey` 删除），证书结构用 CryptoAPI 模板编码、`NCryptSignHash` 签名，含 `serverAuth` EKU。
3. **服务端凭据必须绑持久容器**：`CERT_KEY_PROV_INFO{prov=MS_KEY_STORAGE_PROVIDER, provType=0, dwKeySpec=AT_KEYEXCHANGE}`。实测临时 CNG 句柄（`CERT_KEY_CONTEXT` / `CERT_NCRYPT_KEY_SPEC`）会被 `AcquireCredentialsHandle` 拒绝为 `0x8009030E`（SEC_E_NO_CREDENTIALS）。
4. **必须 `SCH_CRED_DISABLE_RECONNECTS`**：否则 TLS 1.3 握手后 Schannel 服务端会发 `NewSessionTicket`（记录类型 0x16），Schannel 客户端把它当 renegotiation（`SEC_I_RENEGOTIATE` → 随后 `0x80090317`），应用数据一条都读不到。该开关让握手不标记为可恢复 → 服务端不发 ticket，与信令服务 `SessionTicketsDisabled` 的口径一致。

## 3. 验收原始输出

| 项 | 结果 | 原始文件 |
|---|---|---|
| ctest（真实运行） | `1/1 Test #1: tls_loopback ... Passed 0.59 sec`，`100% tests passed`，`tls_loopback: PASS 11/11` | [ctest.out](ctest.out) |
| 直接运行（便于看诊断行） | `PASS 11/11`，`negotiated=1.3`，`SPKI pin 不匹配（TLS_PIN_MISMATCH）` | [run-direct.out](run-direct.out) |
| MSVC 零告警构建（clean） | `[56/56]` 链接完成，`告警行数 : 0`，`PASS：win_media 构建成功，零告警` | [msvc-build.out](msvc-build.out)、[msvc-build-full.log](msvc-build-full.log) |
| boundary_check | `PASS boundary files=14 violations=0` | [boundary.out](boundary.out) |
| 基线 | HEAD + 工作树 diff 统计 | [rev.txt](rev.txt) |
| 反例（工作区路径下 ctest） | 证书生成被拒，`NCryptCreatePersistedKey 失败 0x80090010` → exit 3（环境限制，非代码缺陷） | [ctest-workspace-restricted.out](ctest-workspace-restricted.out) |

> 直接运行时 stderr 会打印 6 行预期诊断（超时/EOF/pin 不符），它们正是用例 6/7/8 的断言路径；`g_failures==0` 才是判定依据。

## 4. 未覆盖与阻塞

- **工作区路径写用户密钥容器被本机策略拒绝**：从 `d:\MyProg\NYCDesk\build\win_media` 启动的进程 `NCryptCreatePersistedKey` 返回 `0x80090010`（NTE_PERM）；同一二进制复制到 `%TEMP%` 即恢复正常。已排除 Defender CFA、第三方 EDR、计划任务/WMI 启动方式（均复现），且 PowerShell 宿主与 `SslStream` 回环在同一机器正常 —— 属**路径相关的主机策略**。因此 ctest 证据用「工作区外构建目录」采集；在无此限制的机器/CI 上可直接 `ctest --test-dir build/win_media -R tls_loopback`。
- **TLS 1.2-legacy**：`BLOCKED-EXTERNAL`，依赖 1809 实机（沿用 `reports/evidence/p1-e7/20261124-074410-1809/`），本机不伪造。
- **pin_store / TOFU 落盘**：本卡未接入会话层（不在允许写面 `native/common/src/session`、`native/host|client`）；`PeerPin()` 契约由 W1.4 提供，本卡只证明「握手内比对错误 pin 必失败」。R-10 因此**不得记全闭环**，需另立卡把 `pin_store` 接到会话层。
- **服务端 session ticket 只能关闭、不能处理**：客户端遇到 ticket 仍返回 `IoError` 并给诊断（产品口径：信令服务 `SessionTicketsDisabled`）；若未来要对接会发 ticket 的服务端，需另立卡。
- **8 小时长稳 / 夜间门**：沿用 P2-B5 的 `DEFERRED`，与本卡无关。

## 5. 复现命令

```powershell
# 1) MSVC 零告警（增量；--clean 可全量）
& "C:\Program Files\Git\bin\bash.exe" -lc "cd /d/MyProg/NYCDesk && bash tools/build/build_win_media.sh"

# 2) ctest（本机必须从工作区外的构建目录跑：见 §4 的密钥容器限制）
& "C:\Program Files\Git\bin\bash.exe" -lc "cd /d/MyProg/NYCDesk && NYCDESK_WIN_MEDIA_BUILD_DIR=/c/Users/DHL/AppData/Local/Temp/nycdesk_probe/wm_build bash tools/build/build_win_media.sh --clean"
ctest --test-dir C:\Users\DHL\AppData\Local\Temp\nycdesk_probe\wm_build -R tls_loopback -V

# 3) 直接运行（观察 11 组断言的诊断输出）
C:\Users\DHL\AppData\Local\Temp\nycdesk_probe\wm_build\tls_loopback_test.exe

# 4) 边界门禁
cd d:\MyProg\NYCDesk
python tools/ci/boundary_check.py
```

> 在不受上述主机策略限制的环境里，第 2 步可改为：`ctest --test-dir build\win_media -R tls_loopback -V`。
