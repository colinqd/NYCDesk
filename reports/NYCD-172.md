# NYCD-171 宿主持久 TLS 会话身份（pin 跨重启不变）

> 任务代号与本文件名的对应：Captain 2026-12-07 说明这批线程的 code 与标题是反的 ——
> 本线程 code 是 **NYCD-172**，干的活是「宿主持久身份」（NYCD-171）。issue 为 COL-190。
> 分支 `feat/NYCD-171-host-identity`（从 main `6d92830d` 起），本地提交，未 push、未开 PR。

## 1. 结论

被控端宿主的会话 TLS 身份现在是**本机安装身份**：首次启动生成一份 PKCS#12（证书+私钥）落到
`<base>.pfx`，之后每次启动从同一个文件导入，`spki_pin` 逐字节不变 —— 手机端 TOFU 直连因此可用。
文件坏掉时宿主**拒绝启动**并给出处置建议，绝不静默重建；恢复入口只有 `--reset-tls-identity`。

两个平台**同一个身份文件、同一套动作**（`native/common/src/transport/stored_identity_file.cpp`）：

| 平台 | 位置 | 私钥保护 | 实现 |
|---|---|---|---|
| Windows | `%LOCALAPPDATA%\NYCDesk\host-identity.pfx` | 文件 DACL（本用户 + SYSTEM + 管理员只读） | `PFXImportCertStore`（不带 `CRYPT_USER_KEYSET`，临时键集随上下文消失，不在用户 KSP 里留垃圾） |
| Linux | `$XDG_CONFIG_HOME/nycdesk/host-identity.pfx`（默认 `~/.config/nycdesk/`） | 目录 0700、文件 0600 | `LoadPfxIdentity` / `SaveIdentityPfx` |

## 2. 根因（为什么以前每次重启都换 pin）

1. **会话 TLS 身份只在进程内生成**：`TlsServerIdentityOptions` 只有「部署 PFX」和「进程内一次性自签」两条路，
   宿主默认走后者 —— 每次启动一张新证书，`spki_pin` 必然变。手机端拿到的 pin 下次就对不上，
   TOFU 判据永远不成立，用户每次重启都看到一次「设备身份变了」。
2. **第一版实现（已废弃）错在「证书上下文没把私钥绑回容器」**：Windows 侧用 CNG 持久密钥容器 +
   DER 证书文件两个文件。首启生成成功、pin 也算得出来，但重启后从文件导入的证书上下文与私钥容器脱钩，
   Schannel 的 `AcquireCredentialsHandle` 报 `SEC_E_NO_CREDENTIALS (0x8009030E)` —— 现象是
   **首次启动能用、重启后每条连接都握不上手**。只断言「两次 pin 相同」的用例对这种缺陷全绿，
   这是最贵的一种假绿；现在用例同时断言 `MakeProvider()`（产品握手的同一段准备）。
3. **第二版换成单文件 PKCS#12**：证书与私钥同文件，导入即绑定，不再依赖用户密钥库里的容器名；
   两个平台身份载体统一，备份/删除/权限都只有一件事。顺带解决 `native/win_media` 的 `boundary`
   LOC 余量只剩 1 行的问题（身份文件的路径/存在性/原子写/删除放进 `native/common`）。
4. **PKCS#12 导出的隐藏坑**：CNG 的导出策略默认**不导出私钥**，导出的 PFX 里只有证书。
   症状与第 2 条同形：首次生成成功（内存里有私钥），重启导入时才炸。修法是导出时显式把
   `NCRYPT_EXPORT_POLICY` 之类的策略设 1（`tls_schannel_server_core.cpp:346` 的 `ExportIdentityPfx`）。

## 3. 改动

- `native/common/include/nycdesk/transport/tls_provider.hpp:118`：`stored_identity_path`（基础路径，
  不含扩展名）、`TlsServerIdentityInfo`（`created_first_time` / `identity_file` / `error`）、
  `DeleteStoredTlsIdentity`；`CreateTlsServerIdentity` 多一个 `TlsServerIdentityInfo*` 出参。
- `native/common/include/nycdesk/transport/stored_identity_file.hpp:21`、
  `native/common/src/transport/stored_identity_file.cpp`：`StoredIdentityPath`（拼 `.pfx`）、
  `StoredIdentityFileExists`、`WriteStoredIdentityFile`（走 `crypto::WriteFileAtomically`，
  Windows DACL / Linux 0600）、`DeleteStoredIdentityFile`。
- `native/win_media/tls_schannel_server.cpp:158`：`stored_identity_path` 分支 —— 不存在则生成并导出，
  存在则 `LoadCertificateFromPfx(..., import_flags=0)`（临时键集）；坏文件返回 `InvalidArgument` 且不覆盖原文件。
  `tls_schannel_server_core.cpp:346` `ExportIdentityPfx`（导出策略显式设 1）。
- `native/linux_media/tls_openssl.cpp:717`（`EnforceIdentityPermissions`，0600/0700）、
  `:738` `SaveIdentityPfx`、`:769` `LoadStoredIdentity`、`:882` 分支、`:978` `DeleteStoredTlsIdentity`。
- `native/host/main.cpp:151` 帮助文本、`:179` `ResolveSessionIdentityPath`（`--profile test` 默认不落盘）、
  `:929` `--tls-identity <path>`、`:937` `--reset-tls-identity`、`:1073` reset 分支、
  `:1317` 起创建身份并按 `session_identity=stored created=1|0` / `ephemeral` / `failed` / `reset` 打机器行。
  首次生成时 stderr 明说「主控端需要重新确认一次指纹（TOFU）—— 这是预期行为，不是攻击」。
- `tests/native/stored_identity_test.cpp`（新，公共契约级）、
  `native/linux_media/tests/tls_openssl_test.cpp:315`（新用例）、两平台 `CMakeLists.txt`、
  `native/common/CMakeLists.txt`、`common-mingw-debug` 预设的源清单。
- Dart：`controlled_host.dart:93`（`identityFirstCreated`，解析 `created=1`）、`:586` `fingerprintGroups`
  （按 8 字符分组展示指纹）、`controlled_session_controller.dart:311/808`（迁移提示状态）、
  `controlled_page.dart` 仅提示文案一行；两个测试文件各加一条。
- `docs/session-identity.md` §5/§7：身份文件路径、权限、失败处置、升级迁移口径。

## 4. 证据

### 4.1 红：改之前的二进制（main `6d92830d` 构建），同一参数起两次

```
base binary: C:\tmp\nycd171-base\build\win_media\nycdesk_host.exe
base run1 spki_pin: 4bbbea7deb01a15dda151f1a1090a27268d94c2effbd938d03e252068c2b820e
base run2 spki_pin: 4233ecb813b2f23321051966352c8c59c52989ebafaa0ed7911334b0ccec4353
base same_pin=False  (expected False: every start is a new identity)
base run1 session_identity:            ← 旧版根本没有这行，没有身份文件
```

### 4.2 绿：Windows（本分支最终二进制，两次独立进程）

```
file=C:\Users\DHL\AppData\Local\Temp\nycd171-evidence\host-identity.pfx exists=True
run1 identity: session_identity=stored created=1
run1 spki_pin: 572e13f9141148cf94266f5715405aa7aa9b8642cfe38d3adec19b9de9de468b
run2 identity: session_identity=stored created=0
run2 spki_pin: 572e13f9141148cf94266f5715405aa7aa9b8642cfe38d3adec19b9de9de468b
same_pin=True
run1 stderr host: host: 首次生成会话身份（…\host-identity.pfx）。主控端需要重新确认一次指纹（TOFU）—— 这是预期行为，不是攻击。
corrupt stdout: session_identity=failed
corrupt stderr: host: 会话 TLS 身份不可用（InvalidArgument）：会话身份文件不可用（…\host-identity.pfx）：损坏或不是 PKCS#12；备份后删掉它重启才会生成新身份（主控端需重新确认指纹）
corrupt file untouched=True
reset stdout: session_identity=reset
run3 identity: session_identity=stored created=1
run3 spki_pin: 81c597c62fa2c0c18e6e43baa49b007216d56b8df69ff60a3864f5cfbf75ea53
new_pin_after_reset=True
```

### 4.3 绿：Linux（WSL，同一分支源码，两次独立进程）

```
file=/tmp/nycd171-linux-evidence/host-identity.pfx exists=yes mode=600
session_identity=stored created=1
session_tls=on spki_pin=f4382330530aafaa777c045e6348d260fc7959c0848186f090d7f95580eb79e8
session_identity=stored created=0
session_tls=on spki_pin=f4382330530aafaa777c045e6348d260fc7959c0848186f090d7f95580eb79e8
same_pin=yes
corrupt_stdout=session_identity=failed
corrupt_stderr=host: 会话 TLS 身份不可用（InvalidArgument）：…文件损坏或不是 PKCS#12；备份后删掉它重启才会生成新身份（主控端需重新确认指纹）
reset_stdout=session_identity=reset
run3_pin=ecedd6a0c77b6c97db108a492a71200922177a2976cb2b4b2e77c7a453df52e4
new_pin_after_reset=yes
```

（`spki_pin` 每次重跑都不同 —— 每次证据都在新临时目录里生成新身份，这是设计行为；
同一轮内两次启动相同才是断言。）

## 5. 验证（最终树）

| 项 | 命令 | 结果 |
|---|---|---|
| MSVC `/W4 /WX` | `bash tools/build/build_win_media.sh` | 构建成功，**零告警** |
| MSVC ctest | `ctest --test-dir build/win_media -E local_input` | **32/32 通过**（含 `stored_identity`、`ffi_smoke`） |
| MinGW ctest | `ctest --test-dir build/ci/common-mingw-debug -E local_input` | **86/86 通过** |
| Linux | `ctest -R tls_openssl`（WSL） | **PASS**（4.94s，含新用例） |
| 门禁 | `python tools/ci/runall.py` | **10/10 PASS** |
| 门禁自检 | `python tools/ci/runall.py --selftest` | **44/44** |
| Flutter | `flutter analyze` / `flutter test -j 1` | 0 issue；690 通过 2 跳过（Dart 侧自那轮起未再改动） |
| Dart 定向 | `flutter test test/controlled_page_test.dart test/controlled_session_controller_test.dart` | 61 通过 |

门禁数字：dup **20216 / cap 20548 / headroom 332**（ratio 1.4758%，blocks 10，`input_digest fb1df54c141e`）；
boundary `native/win_media 15099`（cap 15100，**余 1 行**）/ `linux_media 7192` / `android main 10830`，violations 0；
metrics 复用率 0.7138、`platform_loc 33121`。

`native/win_media` 只剩 1 行余量，所以本批身份文件的通用部分全部落在 `native/common`
（`stored_identity_file.*`），`win_media` 只加了平台分支与 PFX 导出/导入调用 —— 后续若还要往
`win_media` 加代码，先腾出 LOC。

dup 棘轮基线未刷新：`dupcheck` 报 `ratchet[stale]`（`input_digest` 变了，本轮不报警）。
刷新基线会改 `tools/ci/dup_baseline.json`，它是 `rules_guard` 锁住的文件（`rules.lock.json` 需重签），
按规程属于门禁锁变更 —— 留给合并者按上一批「chore(ci): 合并后刷新基线」的做法一起做：
`python tools/ci/dupcheck.py --update-baseline` + `python tools/ci/rules_guard.py --update-lock --why "…"`。

## 6. 未验证 / 已知缺口

- **真机 UI 未验证（DEFERRED）**：手机端「首次生成、需要重新确认一次指纹」的提示没在任何真机上点过
  （用户明确要求默认不碰手机）。验法：升级宿主后首启 → 手机端应拒绝旧指纹并提示确认一次新指纹。
- **Android 包未构建**：本批没有改 Android 代码，未出包。
- `native/linux_media` 独立（非 subproject）构建未实测：只加了 `secure_file.cpp` / `random.cpp` /
  `stored_identity_file.cpp` 三个源文件进清单，WSL 里走的是宿主 subproject 路径。
- WSL 里 `nycdesk_client` 目标链接失败（缺 `punch_source.cpp`）是**基线既有问题**，与本次无关，未修。

## 7. 升级后用户要做什么（最后一行）

已安装的机器升级到本版本后，**第一次启动会生成新身份**（日志与界面都会明说「首次生成」）——
手机端会拒绝旧指纹，用户在手机端清除该设备的直连身份、重新确认一次新指纹即可；此后每次重启都不再变。
