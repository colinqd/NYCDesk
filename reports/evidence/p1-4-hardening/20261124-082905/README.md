# P1-4 安全加固取证（pin ACL / 原子写 / 并发首连 / verifier 持久化）

- 时间：2026-11-24 08:29–08:45（Asia/Shanghai）
- 范围：`reports/e9-security-review-package.md` 的 R-2（pin_store 无 ACL/无锁）与 R-3（verifier 持久化）。
- 结论：两项代码落地并通过全部门禁；E9 外部评审与签字仍 **BLOCKED-EXTERNAL**，不得据此整体签收 G1。

## 1. 改了什么

| 文件 | 变更 |
|---|---|
| `native/common/include/nycdesk/crypto/secure_file.hpp` + `src/crypto/secure_file.cpp`（新增） | 原子写（同目录临时文件 → 收窄权限 → rename）、`FileLock`（`<path>.lock` 目录 + 陈旧锁 30s 清理 + 超时 `Busy`）、Windows 显式 DACL / POSIX 0600 |
| `native/common/include/nycdesk/crypto/verifier_store.hpp` + `src/crypto/verifier_store.cpp`（新增） | verifier 格式 v1（`NYCVERIFIER 1` / group / hash / salt / verifier），版本与参数门禁、损坏拒绝、原子保存 |
| `native/common/src/crypto/pin_store.cpp` | 改用 `secure_file`：首连加锁复查（不覆盖）、写失败即错误、读失败不静默重建 |
| `tests/native/pin_store_test.cpp` | 新增并发首连（同 pin / 冲突 pin）、ACL、无残留断言；坏文件用例保留 |
| `tests/native/fs_test_support.hpp`（新增）、`tests/native/verifier_store_test.cpp`（新增） | 共享临时目录工具；verifier 往返/随机 salt/篡改/截断/版本迁移/非生产参数 |
| `native/CMakeLists.txt`、`native/common/CMakeLists.txt`、`native/win_media/CMakeLists.txt` | 注册新源文件与测试；`advapi32`（DACL）、`Threads::Threads`（并发用例） |

关键安全语义：

- Windows DACL（受保护、不继承）：`D:P(A;;FA;;;OW)(A;;FA;;;SY)(A;;FR;;;BA)` —— 所有者 FULL、SYSTEM FULL、Administrators 只读。
  设置失败返回 `IoError`，**不降级为默认继承 ACL**。
- 并发首连：`FileLock` 原子建目录；持锁后复查文件，若已被其它进程写入则只比对、**绝不覆盖**；2s 拿不到锁返回 `Busy`。
- verifier 格式：第一行版本号是硬门禁，不认识返回 `NotSupported`；group 只接受 `rfc5054-2048`、hash 只接受 `sha256`（sha1 仅 KAT）；
  salt 32 hex、verifier 512 hex 定长，全零/截断/多行/重复键一律 `InvalidArgument`；文件不存在 `NotFound`。
- 不接 host 握手：现有配对码是**每会话一次性**口令，持久化会让下一次配对必然失败（需产品决策）。

## 2. 原始输出（本目录）

| 文件 | 命令 | 结果 |
|---|---|---|
| `build-native.log` | `cmake --build build/native` | 成功，零告警（`-Wall -Wextra -Wpedantic -Werror`） |
| `build-win-media.log` | `& 'C:\Program Files\Git\bin\bash.exe' build/coord-tmp/build_win_media_lf.sh` | `PASS：win_media 构建成功，零告警`（`/W4 /WX`），含 `verifier_store.cpp` 重编 |
| `ctest.log` | `ctest --test-dir build/native --output-on-failure` | **25/25**（原 24 + `verifier_store` 4 例；`pin_store` 6 例） |
| `runall.log` | `python tools/ci/runall.py` | 5/5 PASS（gen/dup/boundary/contract/secret/metrics） |
| `dupcheck.log` | `python tools/ci/dupcheck.py` | PASS `3750/228922`（1.6381%，abs 3750/4000，headroom 250） |

## 3. 负路径覆盖

- pin：空文件、31 位 hex、多行、非法字符 → 全部非 `Ok`；`LoadOrCreate` 对坏文件**不重建**。
- pin 并发：8 线程同一 pin → 全部 `Ok && matched`；8 线程不同 pin → 恰好 1 个 `matched=true`，文件内容为某个候选且只有一个匹配。
- pin ACL：枚举 DACL，ACE 必须是 CREATOR OWNER RIGHTS / SYSTEM / Administrators，且 `SE_DACL_PROTECTED`。
- verifier：空文件、坏魔数、版本 `2`（`NotSupported`）、版本非数字、`rfc5054-1024`/`rfc5054-4096`、`sha1`、
  salt 非 hex / 31 位、verifier 511 位、v=0、多余行、中间空行 → 全部按设计拒绝；合法文件不受影响。
- 原子性：每次成功写入后目录内只有目标文件（无 `.tmp-*` / `.lock` 残留）。

## 4. 未做 / 不计入

- verifier 接入 host 握手（每会话配对码语义冲突，需产品决策，见 R-3 结论）。
- E9 外部评审、签字；P1-8 人工签字。
