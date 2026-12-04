# NYCD-139：给「幽灵 a」补一条回归断言（回声探针不许发 session.input）

- 分支：`test/echo-probe-guard`（基于 `main` 54366d0a）
- 改动范围：**只动 `tests/` 与必要的 CMake 注册**，产品代码 0 行（红实验期间临时改过一次 `client_runner.cpp`，已还原，见 §3）
- 结论：新套件 `echo_probe_guard` 绿（`probes=3 inputs=0`），红侧已实测（4 处断言红，其中"解码出了 session.input"实测 3）；MinGW ctest `-E local_input` **69/69**、MSVC ctest `-E local_input` **28/28**、门禁 **10/10**、自测 **44/44**

## 1. 为什么要有这条断言

NYCD-138 复查的结论直接采信：2026-11-30「幽灵 a」的最终根因是客户端**回声探针**往远端发了 `session.input`（`Key` + 扫描码 `0x001E`）。修法是把探针改成 `UNLOCK_SERVICE_GET`（`native/common/src/session/client_runner.cpp:1546-1558`），**根本不再发输入消息**。

问题在于：这条正确性此前只有**一行注释**守着。任何人把 `session.input` 请回来，整套 ctest 一条都不会红 —— 而这条路径一旦回归，宿主带着真注入后端起来时就会往用户当时的焦点窗口里打一个 `a`。这正是 2026-11-30 那次事故的形状。

## 2. 改了什么（file:line）

### 2.1 `tests/native/echo_probe_test.cpp`（新，唯一用例 `echo_probe_guard_client_emits_no_session_input`）

不是"搬旧分支的用例"：`archive/fix/echo-probe-no-input` 断言的是 `MakeEchoProbe()` 这个函数存在，而 main 上已经没有它了。这里测的是**行为**，从产品入口 `RunClient` 进去。

做法：假被控端在回环上监听（`OpenListener` + 4 字节长度前缀的 `FrameReader`，与 `transport/framing.hpp` 同一份实现），断言点全部落在**线上字节**：

| 行 | 断言 | 它挡的是什么 |
|---|---|---|
| `echo_probe_test.cpp:226` | `RunClient` 返回 `Ok` | 否则下面两条都能被"什么都没跑"满足 |
| `echo_probe_test.cpp:228` | `peer.probes() == 3` | **好东西存在**：探针确实发了，而且解码成 `UNLOCK_SERVICE_GET` |
| `echo_probe_test.cpp:235` | `peer.inputs().size() == 0` | **坏东西不在**：每一条非空载荷都过一遍产品自己的 `protocol::DecodeInput`，任意 `InputKind`（含 `Key` 与它的 `scan_code`）都算红 |
| `echo_probe_test.cpp:241-242` | 非空载荷只允许是探针 | 回声路径上出现第三种消息就是下一次事故的入口 |

三处刻意的设计取舍：

1. **观测点在线上，不在进程内。** 假被控端不知道探针"应该"发什么，它只做 framing + 回 `unlock_service_state`。夹具不参与判定，所以不会和实现错在同一个假设上（NYCD-18：33 个用例全绿、真机一个点位都不落）。
2. **判定用产品的生成解码器**（`DecodeInput` / `DecodeUnlockServiceGet`），不在用例里另写一份字段判据。仓库里 `host_parent_gone` 也照这条口径用 `TryVkToScanCode('A')` 拿扫描码。
3. **回包只认 `unlock_service_get`。** 如果把回包放宽到"任何消息都回一条 state"，一条 `session.input` 探针就会看起来跑通了 —— 那正是要抓的回归，不能被夹具洗掉。红实验里这一条也是红的成因之一（见 §3）。

### 2.2 `tests/support/decoder_stub.cpp`（新）

`RunClient` 与 `RunVideoClient` 编在同一个 TU（`client_runner.cpp`），所以 MinGW 侧只要链接了 `RunClient`，`CreateVideoDecoder` 就必须有定义，而平台解码器不进 common 构建。替身如实返回 `NotSupported`，与 `tests/support/tls_stub.cpp` 同一条口径：真有人在这个目标上启用视频接收会当场失败，而不是"链不上"。

### 2.3 CMake 注册

- `native/CMakeLists.txt`：源文件加进 `NYCDESK_TEST_SOURCES`；`foreach(suite ...)` 加 `echo_probe_guard`；`target_sources` 给 `nycdesk_tests` 补上 `tls_stub.cpp` / `decoder_stub.cpp` / `relay.cpp` 三个链接依赖（各带了"为什么"）。
- `native/win_media/CMakeLists.txt`：新增 `echo_probe_tests` 可执行文件 + `echo_probe_guard` ctest。两侧都编的理由与 `peer_session` 相同：回声循环里没有一行平台代码，而发布构建走 MSVC，`/W4` 与 `-Wall` 不是一套告警。

## 3. 红证据（断言必须能红，红了才算断言）

造红方式：把 `client_runner.cpp` 的探针**照 273c9de1^ 的原文**改回去 ——

```cpp
protocol::Input message{};
message.kind = protocol::InputKind::Key;
message.seq = next_to_send;
message.down = true;
message.scan_code = static_cast<std::uint16_t>(0x001Eu);  // A 键：契约 §4 的非扩展例子
const std::string encoded = protocol::EncodeInput(message);
```

重新构建后跑 `nycdesk_tests.exe --filter=echo_probe_guard`，**4 处断言红**：

```
client: 超时（已收 0/3）
echo_probe: 回声路径发出了 session.input：kind=Key seq=0 scan_code=0x001E down=1 button=None
echo_probe: 回声路径发出了 session.input：kind=Key seq=1 scan_code=0x001E down=1 button=None
echo_probe: 回声路径发出了 session.input：kind=Key seq=2 scan_code=0x001E down=1 button=None
  FAIL .../echo_probe_test.cpp:226 CHECK_EQ 失败: static_cast<int>(status) == static_cast<int>(Status::Ok)，实际 4，期望 0
  FAIL .../echo_probe_test.cpp:228 CHECK_EQ 失败: peer.probes() == kProbes，实际 0，期望 3
  FAIL .../echo_probe_test.cpp:235 CHECK_EQ 失败: peer.inputs().size() == static_cast<std::size_t>(0)，实际 3，期望 0
  FAIL .../echo_probe_test.cpp:241 CHECK_EQ 失败: peer.others().size() == static_cast<std::size_t>(0)，实际 3，期望 0
echo_probe: captured=3 probes=0 inputs=3 others=3 heartbeats=3
[  FAILED  ] echo_probe_guard_client_emits_no_session_input（4 处断言失败）
```

红在"解码出了 session.input"这条上（`:235`，实测 3 条，日志逐条打出 `kind=Key scan_code=0x001E`）。另三处（`:226` 超时、`:228` 探针缺席、`:241` 非探针消息）是同一次回归的连带事实，不是另一类问题。

还原：`cp` 回备份后 `git diff --stat native/common/src/session/client_runner.cpp` **为空**；`git status --porcelain` 只剩 `M native/CMakeLists.txt`、`M native/win_media/CMakeLists.txt` 与两个新文件。还原后重跑，绿：

```
{"client":"done","sent":3,"received":3,"ordered":true,"rtt_us":{"p50":298,...},"reconnects":0,"timeouts":0}
echo_probe: captured=3 probes=3 inputs=0 others=0 heartbeats=0
[       OK ] echo_probe_guard_client_emits_no_session_input
```

## 4. 验证（两条 ctest 是在静机上串行跑的，没有和别的构建并发）

### 4.1 MinGW：`ctest -E local_input` → **69/69**（原 68 + 新 1）

```
$ cmake -S native -B D:/CapyData/build/nycd139/mingw -G Ninja -DCMAKE_BUILD_TYPE=Debug -DNYCDESK_WERROR=ON
$ cmake --build D:/CapyData/build/nycd139/mingw          # 零告警（-Werror 在）
$ ctest --test-dir D:/CapyData/build/nycd139/mingw -E local_input --output-on-failure
...
100% tests passed, 0 tests failed out of 69
Total Test time (real) =  62.77 sec
```

新套件自己的 ctest 条目（`-V`，用例名在输出里出现，不是只有"1 passed"）：

```
31: echo_probe: captured=3 probes=3 inputs=0 others=0 heartbeats=0
31: [       OK ] echo_probe_guard_client_emits_no_session_input
1/1 Test #31: echo_probe_guard .................   Passed    0.02 sec
```

### 4.2 MSVC：构建 PASS（零告警）+ `ctest -E local_input` → **28/28**（原 27 + 新 1）

```
$ NYCDESK_WIN_MEDIA_BUILD_DIR=D:/CapyData/build/nycd139/msvc bash tools/build/build_win_media.sh
告警行数        : 0（/WX 生效时非 0 就不可能构建成功）
PASS：win_media 构建成功，零告警
$ ctest --test-dir D:/CapyData/build/nycd139/msvc -E local_input --output-on-failure
100% tests passed, 0 tests failed out of 28
Total Test time (real) = 104.61 sec
```

新条目在 MSVC 侧同样单独确认过：`ctest -R echo_probe_guard -V` → `1/1 ... Passed`，且 `[ OK ]` 行在输出里。数字比任务书预期的 27 多 1，是因为这一条也登记到了 MSVC 侧（少登记就等于发布构建上这条路径没人看着）。

### 4.3 门禁与自测

```
$ python tools/ci/runall.py
PASS dup [pass] ratio=0.01448 threshold=0.03 files=707 tokens=15205/1050076 cap=15751(ratio) headroom=546 blocks=10 ratchet[stale] 与基线不可比：input_digest 变了（基线 d34b4127f490 → 本次 048604fb84f0，代码变了）
PASS boundary / common_sync / contract(schema_rev=22) / scancode / secret / trustpin / authgate / metrics(reuse=0.6924) / rules_guard
→ 10/10 PASS

$ python tools/ci/runall.py --selftest
SELFTEST 44/44 DETECTED -> OK

$ python protocol/codegen/gen.py --check
codegen check: 12 file(s) up to date (schema_rev=22, messages=49, errors=31)
```

dup：`headroom=546`（黄线 200 以上），三数一并按 CREW 口径报 —— **dup 15205 / cap 15751 / headroom 546，input_digest `048604fb84f0`**。与基线 `d34b4127f490` **不可比**（树变了），门禁判 `ratchet[stale]` 不报警。按任务红线**没有改 `dup_baseline.json`**，所以下一次跑仍会显示 stale；要让棘轮重新生效需要在 Captain 同意后单独跑一次 `--update-baseline`。

## 5. 没做的 / 边界

- **没验证真机注入**。这条用例证明的是"客户端这条路径不再产出输入消息"，不是"宿主不会注入"——后者由宿主的注入闸门与 `unlock_inject_guard` 覆盖，真机上的结论只能人工验收。
- **`case 2.2` 的替身只在 MinGW 侧存在**：MSVC 侧链的是真 TLS 与真解码器，用例仍然走明文（它问的是"发了什么"，与加密无关）。
- 构建目录 `D:/CapyData/build/nycd139/mingw` 在一次构建完成后**整目录消失过**（同一次调用里 `cmake` 报告写入成功、`[187/187]` 链接完成，紧接的 `ls` 却是空目录）。重配重建后产物稳定存在，两套 ctest 都是在这之后跑的。原因未查明（同期还有一个 MSYS `fork: Resource temporarily unavailable`），记在这里供 Captain 留意 D: 上是否有别的清理动作。
- 没有 push、没有开 PR、没有合并（按任务与 CREW 第 4 条）。

## 6. 交付

- 分支：`test/echo-probe-guard`（基于 `main` 54366d0a，未 push、未开 PR —— CREW 第 4 条）
- 提交：
  - `18ccd155` test(session): 回声探针不许发 session.input 的回归断言（NYCD-139）
  - `6c4cf7dd` / `e8229dd4` chore(ci): 门禁指标重生成（dup 15205/1050076、平台 LOC 29604）
- 本报告最后由 docs 提交补入，head sha 以 message_agent 汇报为准。
- 本线程自建的 worktree 已按要求 `git worktree remove`（分支留在 `D:\MyProg\NYCDesk`）。
