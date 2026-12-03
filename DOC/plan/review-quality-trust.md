# 质量体系与交付可信度审查（NYCD-109）

审查对象：`main c70b0637`（协议 `protocol_version=2 / schema_rev=22`）。
只读审查，不改产品代码。本文件是问题清单 + 方案 + 分批计划。

## 一句话结论

**这个仓库今天的绿色，绝大部分是真的，但"能不能变红"这件事本身没有护栏。**

具体说：9 道 Python 门禁我逐个用真实违规打过，7 道拦得住（dup / boundary / contract / scancode / secret / trustpin / authgate），2 道（metrics / common_sync）从未被证明能红；测试侧有 1 条**整段断言永不执行**的用例（P0-1）和 4 类"跳过即通过"（P1）；证据侧 `DOC/STATUS.md` 的 21 组数字里 6 组今天能一条命令复现，**4 整行在仓库内零证据**（含视口全部四项）、1 行与同文档另一行互相矛盾。

而最要命的一件不是"哪里漏了测试"，是：**9 道门禁的判据全写在 `tools/ci/rules.toml` 里，没有任何东西守这个文件。** 我实测：把 `abs_cap_ratio` 从 `0.015` 改成 `0.02`（一个字符），dup 余量从 **−273（红）** 变成 **+4684（绿）**，全部 9 道门禁照样打印 PASS。所以"门禁全绿"能证明的东西，比它看起来的少一层。

---

# 〇、本报告的验证边界（哪些是实跑，哪些是读代码推断）

按 CREW「未验证 + 原因，不猜」：

**实跑过（有命令与输出）**
- `python tools/ci/runall.py` 在 `c70b0637` 全新 worktree 上跑通：9/9 PASS，`dup 14048/990405 cap 14856 headroom 808`，digest `956659b1f11d`，authgate 826 文件 39 声明 16/16，secret **730**（STATUS 写 731）。与 STATUS.md 逐位对上，只有 secret 差 1。
- 9 道门禁逐条造违规打过（见第二节表）：dup / boundary / contract / scancode / secret / trustpin / authgate 各自都实测能红；`common_sync` 与 `metrics` 造不出红（见 P1-8、P2-1）。
- dup 余量经济曲线（0/1/2 份拷贝 → headroom 808 / 56 / −321）。
- `rules.toml` 改一个字符取消 dup 判据（−273 → +4684，全绿）。
- `bash -eo pipefail` 下 `! grep` 不传退出码，**包括把它当最后一条命令**。
- `0.9961` 全仓只命中 `DOC/STATUS.md` 自己，`reports/` 内无任何 bench 产物。

**读代码确认、未执行**
- `session_control_test.cpp` 的 `if` 把 93-121 行包在里面（括号深度逐行核过）；未编译运行该用例。
- 各处 `skip` / `return 77` / `NYCDESK_REQUIRE_X11` 的早退语义；未跑 ctest / flutter / gradle。

**推断（明确标注）**
- capture job 的 configure 必红：依据是 Dockerfile `:31-44` 无 `libssl-dev`/`libopenh264-dev` 而 CMakeLists `:170/:193` 是 `REQUIRED`。**本机无 docker，未实跑。**

**本机未执行、因此本报告不主张的事**：任何 Flutter / Gradle / CMake 构建与测试的数字；任何真机（`.7` / `.217`）行为；任何 push 后的 Actions 实跑结果。

---

## 已核实的"不成立"前提（先说清楚，别重复推导）

任务书里提的 `ctest` 不带 `DISPLAY` 时 X 套件跳过 —— **成立**（P1-1）。
任务书没提但我原本怀疑的 mini_test 空 filter 返回 0 —— **不成立**，`tests/native/mini_test.hpp:91-93` 已经把它按失败处理（`return 1`），且 53 个套件 filter 逐个能匹配到真实用例，零空套件。这条守卫从 baseline 提交就在。**不要改它。**

---

### [P0] `session_control` 的整段锁状态观察永远不会执行，ctest 一直报 Passed

- 证据：`native/win_media/tests/session_control_test.cpp:92` 与 `:123`

  ```
   92    if (control == nullptr) {
   93      // ---- 会话锁状态观察（schema_rev 13） ----
   ...      （93-121：WatchLockState / 初始状态 / 500ms 无回调 / Unwatch 幂等，四条断言）
  123      return win_test::Finish("session_control_win");
  124    }
  126    // ---- 开启 ----
  ```

  实测确认（`sed -n '92p;123p;124p'`）：`if` 开在 92，123 的 `return` 仍在它的块内，124 是闭合。
- 根因：这个 `if` 的本意是「拿不到控制对象就报错退出」，作者把**判空后的失败处理**写成了整个锁状态用例的外壳，然后把新增的隐私屏用例追加在 `}` 之后。正常路径和异常路径被反装进同一个块，而两种装法都能编过、都能拿到退出码。
- 影响：`control != nullptr` 时（即每一次真实运行）93-121 整段被跳过，`native/win_media/session_control_win.cpp:420 WatchLockState`、`:456 LockStateWatchPolls` 和 500ms 轮询回退**没有任何活覆盖面**——`tests/native/session_lock_monitor_test.cpp` 用的是假后端，验的是 common 层编排。这两处一旦回归（通知通路建不起来、回退判据反了），用户看到的是「会话锁状态不更新」，而测试全绿。反过来若真拿到 `nullptr`，第 105 行 `control->WatchLockState(...)` 直接空指针解引用，是一条崩溃而不是一条干净的 FAIL。
- 修法：把 92 行改成前置守卫 `if (control == nullptr) { return win_test::Finish("session_control_win"); }`，93-121 整段反缩进到 `main` 层级；123 那个 `return` 删掉（函数末尾已有同一句）。**这是删代码加挪缩进，不是加开关。**
- 工作量：S
- 验证：这条用例正文会打 `lock_state_watch source=notification|poll`（`:111-112`）。判据：`ctest -R session_control -V` 的输出里**必须出现这一行** —— 今天永不出现（红），修完必须出现（绿）。负对照：强制 `WindowSessionControl()` 返回 `nullptr` 时，应是干净的 FAIL 行而不是 `0xC0000005`。

---

### [P1] Linux 21 条 X11 用例在不设闸门时"跳过即通过"，四条 ctest 条目报 Passed

- 证据：`native/linux_media/tests/x11_test_env.cpp:48-56`

  ```
   48    if (std::getenv("NYCDESK_REQUIRE_X11") != nullptr) {
   49      ::nycdesk::test::Fail(__FILE__, __LINE__, …);
   51      return false;
   54    std::fprintf(stdout, "  SKIP %s：没有可用的 X server（DISPLAY=%s）…");
   56    return false;
  ```

  21 个调用点：`media_engine_test.cpp` 4、`x11_capture_test.cpp` 4、`x11_display_test.cpp` 3、`xtest_backend_test.cpp` 10。注册在 `native/linux_media/CMakeLists.txt:308-318`。
- 根因：mini_test 框架没有"跳过"概念（`mini_test.hpp:81-86` 只看断言失败数），用例体 `return` 就是 `[ OK ]`。夹具作者只能自己 `fprintf` 一行 SKIP 再 `return`，而 ctest 不带 `-V` 不回显 stdout，唯一痕迹只剩"这条跑得特别快"。
- 影响：`container/run-ci.sh:107` 只在 `capture=ON` 时设闸门，受祝福的入口是安全的。但任何人绕过 `run-ci.sh` 直接 `cmake -S native/linux_media -B build/lm && ctest --test-dir build/lm`（没有 Xvfb 的容器、没配 WSLg 的 WSL），`x11_display` / `x11_capture` / `xtest` / `media_engine` 四条在 0.1 秒内 Passed，21 条断言一条没跑。
- 修法：闸门反过来 —— `RequireDisplay` 默认失败，只有显式 `NYCDESK_ALLOW_NO_X11=1` 才允许 SKIP。这样"没有 X"在默认路径上是红的。
- 工作量：S
- 验证：不带 DISPLAY、不带任何变量跑 `ctest --test-dir build/lm --output-on-failure`：今天 4 条 Passed，修完必须 4 条 Failed 且报错里有 `DISPLAY=` 实值；带 `NYCDESK_ALLOW_NO_X11=1` 回到 Passed 并打印 SKIP。

---

### [P1] `ffi_smoke` 的 pin 不匹配小节（NYCD-34 命门）缺 host 二进制时静默跳过，条目照样 Passed

- 证据：`native/win_media/tests/ffi_smoke_test.cpp:607-611`、`native/win_media/CMakeLists.txt:687`

  ```
  607    if (env_missing) {
  611      std::printf("SKIP: ffi_pin_mismatch（同目录没有 nycdesk_host.exe：本机未构建 host）\n");
  612    } else {
  ```
  ```
  687  add_test(NAME ffi_smoke COMMAND ffi_smoke_test)
  ```

  同一文件另一条同形态 guard（`inject_gate`）**有** `SKIP_RETURN_CODE 77`（`CMakeLists.txt:576`），这条没有。
- 根因：作者把"环境不具备"当成可接受的降级，但只把原因打进了 stdout，没把"跳过"这个事实传给 ctest 语义。**他知道怎么写对，只是漏了一处。**
- 影响：只构建 DLL、没构建 `nycdesk_host.exe` 的机器上，`ffi_smoke` 全绿 —— 而它整条存在的理由就是"错 pin 必须返回 `-11` 而不是超时"（`ffi_smoke_test.cpp:588-597`）。一条回归把 `-11` 洗成 `SRP_TIMEOUT`，这台机器没有任何信号，用户侧就是 NYCD-34 重演。
- 修法：`env_missing` 分支改 `return 77`，`add_test(ffi_smoke …)` 上补 `set_tests_properties(ffi_smoke PROPERTIES SKIP_RETURN_CODE 77)`，与 `inject_gate` 同口径。更彻底：给 `ffi_smoke` 加 `add_dependencies(... nycdesk_host)`，让"没构建 host"根本不可能发生。
- 工作量：S
- 验证：把 `nycdesk_host.exe` 改名，`ctest -R ffi_smoke`：今天 `100% tests passed`，修完必须 `Skipped`。**恢复文件名后必须 Passed 且 `-V` 输出里出现 `rc=… last_error_code=-11`** —— 只证明 skipped=0 不算，要证明好东西还在（CREW「没有坏东西」必须配「好东西存在」）。
- 补：同文件 `:41-45` 的 `inject_gate` 是 (b) 可见跳（`NYCDESK_ALLOW_INJECT=1` 时 `return 77`），跳过等于"闸门关着时七条注入路径必须返回 `NotSupported`"这条契约当天零覆盖。它安全，但是零覆盖不是通过。

---

### [P1] `session_recovery_test --only=` 参数拼错会静默跑另一组用例并退出 0

- 证据：`native/win_media/tests/session_recovery_test.cpp:1143-1155`

  ```
 1143    for (int index = 1; index < argc; ++index) {
 1144      if (std::strcmp(argv[index], "--only=interference") == 0) { only_interference = true; }
 1146      if (std::strcmp(argv[index], "--only=limited-link") == 0) { only_limited = true; }
 1155    } else { RunStickyCaptureCase(); RunResizeCase(); RunEncoderFaultCase(); RunStaticHeartbeatCase(); }
  ```
- 根因：手写 argv 解析只认两个字面量，没有"未知参数报错"，最后那个 `else` 兜底同时服务"不带参数"和"参数拼错"。
- 影响：`--only=interference` 写成 `--only=interferance` 后，`ctest -R file_transfer_interference` 会跑四条粘滞捕获恢复用例、打印 PASS、退出 0。汇总里那条"传文件期间的劣化验收"永远绿，而它一次没跑。这与 CREW 里 NYCD-23「`-run` 拼错照常退出 0」是同一个病。
- 修法：加 `else { fprintf(stderr, "未知参数：%s\n", argv[index]); return 2; }`；`--only=` 的取值集合与 CMake 注册的取值来自同一张 `constexpr` 表。
- 工作量：S
- 验证：`session_recovery_test --only=interferance` 今天退出 0，修完必须退出 2；`--only=interference` 必须仍打印该用例自己的指标行。

---

### [P1] Flutter 缺中文字体时，三条用例连同其中的**行为断言**一起静默返回

- 证据：`apps/desktop_ui/test/support/render_fonts.dart:16-18` + `apps/desktop_ui/test/transfer_flow_render_test.dart:28-31 / 80-83`

  ```
  render_fonts.dart:17    if (!File(kSimHeiPath).existsSync()) { return false; }
  render_fonts.dart:13    const String kSimHeiPath = r'C:\Windows\Fonts\simhei.ttf';
  transfer_flow_render_test.dart:29    if (!await loadSimHeiFont()) { return;  ← 无任何输出，用例记 PASS
  transfer_flow_render_test.dart:80  testWidgets('拒绝之后状态如实写「已拒绝」', …)
  ```

  同形态还有 `session_extras_panels_test.dart:81`。
- 根因：夹具的职责被写成"没有中文字体就不出图"，但调用方把**整个用例体**塞在了出图闸门后面。于是"出图失败"顺带关掉了"弹窗默认拒绝""拒绝后状态文案"这两条与字体毫无关系的断言。
- 影响：字体路径写死 `C:\Windows\Fonts\simhei.ttf`。非 Windows 开发机、精简镜像、或字体被改名时，这两条静默变绿。我核对过：`已拒绝` 这个状态文案**只在这条用例里被断言**（`grep -rn "已拒绝" apps/desktop_ui/test/` 唯一命中第 80 行），`incomingFileReject` 的默认拒绝语义同样只在这里。字体缺失的机器上 `lib/src/transfer/file_transfer.dart:106` 完全没有守卫。
- 修法：`loadSimHeiFont()` 的结果只用于 `capturePng` 那一跳 —— `if (fontLoaded) { expect(await capturePng(...), greaterThan(1000)); }`，行为断言段一律留在闸门外。或把渲染拆成独立 `*_render_test.dart`。
- 工作量：S
- 验证：把 `kSimHeiPath` 临时指向不存在的路径跑 `flutter test -j 1 test/transfer_flow_render_test.dart`：今天 `+2 all passed`（零断言），修完必须要么出现可见 skip 且断言仍执行，要么 `expect(status, contains('已拒绝'))` 的证据行仍出现。

---

### [P1] `host_instance_e2e` 的 5 条真用例根本不注册，跳过计数只少 1

- 证据：`apps/desktop_ui/test/host_instance_e2e_test.dart:75-82`

  ```
   75    final String? hostExe = Platform.environment['NYCDESK_HOST_E2E_EXE'];
   77    if (!Platform.isWindows || hostExe == null || !File(hostExe).existsSync()) {
   78      test('宿主单实例跨进程验收（需要 NYCDESK_HOST_E2E_EXE）', () { }, skip: '…');
   82      return;   ← 后面 147/176/222/251/311 五条真用例从未注册
  ```
- 根因：`main()` 里按环境分支早退，用一条带 `skip:` 的空 `test()` 冒充"我跳过了"。跳过计数与实际损失因此脱钩。
- 影响：今天"548 通过 / 2 跳过"的那 2 条就是这里和 `manifest_trust_test.dart:384`。含义是：**唯一跨进程验证「宿主写记录、Dart 读记录、两份实现同口径」的 5 条用例，以及唯一「Go 向量 → Dart 验签」的跨语言证据，今天一条都没跑**，而汇总只少 2 条。CREW 里「跨会话成立」「跨语言证据」两条硬要求在当前这台机器上是空口无凭。
- 修法：五条 `test()` 全部注册，用 `skip: <reason>` 挂在每条上（计数变成 5）。`NYCDESK_HOST_E2E_EXE` / `NYCDESK_FFI_DLL` 由 Flutter 测试的 Setup 统一产出，让"跳过"成为异常而非常态。
- 工作量：S
- 验证：`flutter test -j 1` 尾部计数：今天 `+548 ~2`，修完在无 DLL、无 host exe 的机器上必须变成 `+543 ~7`；装了之后回到 `+548 ~2` 且 `manifest_trust` 的 `vector-v1` 断言真实执行。

---

### 早退点总表

| 早退点 | 类型 | 谁会发现它跳了 | 危险度 |
|---|---|---|---|
| `session_control_test.cpp:92/123` 锁状态整段被 `if` 吞掉 | 假绿（代码不可达，不是早退） | 没人，ctest 报 Passed | **P0** |
| `x11_test_env.cpp:48-56`（21 用例 / 4 条目） | (a) 硬跳 | 只有 `-V` 一行 SKIP，汇总 Passed | P1 |
| `ffi_smoke_test.cpp:607-611` | (a) 硬跳，无 SKIP_RETURN_CODE | stdout 一行 SKIP | P1 |
| `session_recovery_test.cpp:1143` | (a) 硬跳 + 跑错组 | 没人 | P1 |
| `render_fonts.dart:17` → 3 用例 | (a) 硬跳，连日志都没有 | 没人 | P1 |
| `host_instance_e2e_test.dart:77-82` | (a)+(b) 混合 | 计数只少 1，实际少 5 | P1 |
| `manifest_trust_test.dart:384` `markTestSkipped` | (b) 可见跳 | `-2` 里能看到 1 条 | P1 |
| `inject_gate_test.cpp:44` + `CMakeLists.txt:576` | (b) 可见跳 | ctest 汇总 `1 skipped` | P2 |
| `mini_test.hpp:94` 退出码 = 失败用例数 | (c) 假跳，mod 256 | 没人（今天触发不到） | P2 |
| `check.hpp:43-63` `Finish()` 与 mini_test 两个账本 | (c) 假跳，无 TU 同时包含 | 运行期假 PASS | P2 |
| `coordinate_cases_test.cpp:122-132` 坏条目静默丢 | (a) 局部硬跳，`>=8`/`>=2` 兜底 | 没人 | P2 |
| `platform_caps_test.cpp:43/48` 有无 DISPLAY 断言翻转 | (c) 语义翻转 | 两条路径都 Passed | P2 |
| `mini_test.hpp:91` 空 filter → 退出 1 | **反而正确** | 有显式原因行 | 无 |
| Go `testing.Short()`（3 处） | (b) 可见跳 | 无脚本传 `-short` | 无 |
| Android `@Ignore` / `assumeTrue` | 不存在 | —— | —— |

**直接回答"今天在这台机器上跑 `ctest --test-dir build/ci/common-mingw-debug` 会有几条静默变绿"**：那一棵树只编 `common` + `unlock_service` + `tests/native`（`native/CMakeLists.txt:11,59,63`，平台层不进这个构建），61 条条目与记录的 61/61 自洽。这棵树里**零条整体空跑** —— 空 filter 已被挡、无环境变量闸门（`grep -rn "getenv" tests/native/*.cpp` 零命中）、`host_parent_gone` 的子进程走 `$<TARGET_FILE:>` 同构建必然存在。唯一理论上的例外是 P2-1（恰好 256 条同时失败）。**注意：这个结论只覆盖 common 树，`win_media` 的 25/25 另一套，P0-1 就在那儿。**

---

# 二、门禁的真实拦截力

## 9 道门禁逐条实测

方法：在我的审查树里造真实违规，跑对应门禁，看 `status`，然后 `git checkout` 撤回。全部只读于产品代码。

| 门禁 | 我造的违规 | 结果 | 拦得住什么 | 拦不住什么 |
|---|---|---|---|---|
| dup | 2份/3份拷贝 41 行夹具 | 2份 pass（余量 56）/ 3份 **fail**（−321） | 大规模复制 | 见 P0-2、P0-3 |
| boundary | 平台层 `ParseJson` / `#include json.hpp` | **fail** | 平台层 JSON、profile 字面量、5 个点名逻辑头 | 协议结构体（见 P1-5） |
| boundary | 平台层 `#include "nycdesk/protocol_gen.hpp"` + 构造 `nycdesk::Message` | **pass** | —— | 就是这里 |
| common_sync | 新增 `native/common/src/probe_orphan.cpp` | pass | 两份**手写 CMakeLists 清单**对账 | 磁盘上存在但两份清单都没列的文件 |
| contract | 篡改真实 `errors_gen.hpp` | **fail**（`manifest_hashes:false`） | 手改生成物、schema_rev 越界 | 新增的、不在 manifest 里的 `*_gen.*` |
| scancode | 改真实 Dart 表 `keyA: 0x1E → 0x7F` | **fail**（`a: dart 的 keyA = 0x007F，期望 0x001E`） | 三端表漂移、手写扩展位 | —— |
| secret | `log("x=%s", pairing_code_display)` | **fail** | 关键词命中的落日志 | `log("pair code: %s", s)` 这种**名字里没关键词**的（P2-4） |
| trustpin | 生产码里 64 位 hex 字面量 | **fail** | pin / 内嵌 CA | 注释里的 pin（设计如此，注释不编译） |
| authgate | 新文件写 `allow_unauthenticated = true` | **fail**（`unlisted`） | 每一处不认证声明 + 审计锚点 | 见下 |
| metrics | （无法造） | pass | 见 P2-2 | —— |

**结论：7 道真的有拦阻力，2 道（metrics / common_sync）从未被证明能红**，因为 `runall.py:112-120` 的 `SELFTEST_GATES` 只有 7 项，`metrics` 与 `common_sync` 不在其中 —— 38/38 这个数字不含它们。

## 关于「authgate 白名单会不会被一次 `// allow` 绕过」

**不会。** 我确认 `tools/ci/auth_gate.py` 没有任何行内 allow 语法（`grep -n "inline\|行内\|// allow"` 零命中）。声明点必须命中 `rules.toml [authgate].allow` 的**精确路径 + 精确条数**（`count` 字段），所以既有文件多写一句会 count 不匹配而红、新文件会 `unlisted` 而红。这道门禁设计得对。

`why` 字段只校验长度（`MIN_WHY_CHARS = 12`），`"aaaaaaaaaaaa"` 能过 —— 但这是弱校验不是漏洞，列为 P2。

## 真正的绕过面：`rules.toml` 没有任何守卫

### [P0] 9 道门禁的判据全在一个无守卫的 TOML 里，改一行就能静默取消一道门禁

- 证据：`tools/ci/gatelib.py:61-67`（`load_rules` 直接 `tomllib.load`）、`tools/ci/rules.toml`（4 组数字阈值 + 26 条 authgate 白名单 + 17 条 dup 排除）。全仓 `grep -rn "rules.toml" tools/ci/*.py` 无一处对它做哈希、对账或范围校验。

  我的实测：造 3 份拷贝 → dup 红（`dup 15146 cap 14873 headroom -273`）；只把 `abs_cap_ratio = 0.015` 改成 `0.02`（一个字符）→ `dup 15146 cap 19830 headroom 4684`，`status: pass`，且 `runall.py --only dup,boundary,authgate` 全 PASS。
- 根因：门禁被当成"检查代码的东西"，而它自己的判据被当成"配置"——配置按惯例是可调的，于是没人为它设防线。CREW.md 里写「绝不许改阈值或删断言来凑绿」，但**这句话只有人守，机器不守**。
- 影响：这是"绿色有多少是真的"这一问的总根。任何人在赶进度时把 `abs_cap_ratio` 抬到 0.02、把 `schema_rev_max` 从 22 抬到 23、给 `[authgate].allow` 追加一条 `why: "临时排查"`，都能让门禁继续打印 9/9 PASS，而 diff 里只是几行看似无害的配置。三个月后没人能回答"当时这 3% 是怎么定的"。
- 修法：加第 10 道门禁 `tools/ci/rules_guard.py`，判据三件事，**不加开关**：
  1. `tools/ci/rules.lock.json` 记录每个阈值/白名单条目的 sha256 指纹（按 key 拆开，不是整文件哈希，否则注释改一下也红）；
  2. 每次 `runall` 启动先对账，指纹不符即红，点名是哪个 key 变了、从什么变成什么；
  3. 变更是合法的，但必须**同时**更新 lock 文件 —— 于是放宽阈值变成一次显式的、有人署名和理由的提交，而不是顺手改一行。lock 里带 `why` 字段，值为空也红。
  范围收紧（把阈值改为更严）同样走这条路，不允许"只改阈值不改 lock"混过去。
- 工作量：S（脚本约 120 行 + 生成 lock 一次）
- 验证：把 `abs_cap_ratio` 改 0.02 而不动 lock → `runall` 红并打印 `rules.toml:abs_cap_ratio 0.015 -> 0.02，lock 未更新`；改完再同时写 lock 与 `why` → 绿。**再对 `schema_rev_max`、`reuse_min`、`[authgate].allow` 追加/删除各跑一次**，四类都要能红（只测一类等于没测其余三类）。

---

# 三、dup 余量：808 是"一份拷贝"，不是"还很宽裕"

### [P0] dup 余量 808 ≈ 1 份拷贝夹具；且余量在下降时没有任何东西拦

- 证据：`tools/ci/dupcheck.py:349-353`（`headroom = cap - dup_tokens`）、`:295-323`（`cap = max(5700, 1.5% × total)`）；`tools/ci/runall.py:146-154`（只打印 headroom，不判定）。实测基线：`dup 14048 / 990405，cap 14856，headroom 808，digest 956659b1f11d`（与 STATUS.md 一致，我的复跑逐位相同）。

  我加的实测曲线（一份"典型重复夹具"= 41 行、382 token，两条线程各贴一遍）：
  | 拷贝份数 | dup_tokens | cap | headroom | status |
  |---|---|---|---|---|
  | 0（基线） | 14048 | 14856 | **808** | pass |
  | 1 份（2 文件） | 14812 | 14868 | **56** | **pass（静默）** |
  | 2 份（3 文件） | 15194 | 14873 | **−321** | fail |
- 根因：cap 是比例制（1.5% × 总 token），而 dup 也随代码量长。复制 K token 到两个文件，dup 与 total 各 +2K，cap 只 +0.015×2K，于是**净吃 1.97K 余量**。所以"余量"不是预算而是悬崖：808 / 1.97 ≈ **410 token 的复制额度**，也就是一份 41 行的测试 setup。CREW.md 里"headroom < 200 视为黄色，要当场说明"是唯一一道防线，而它是**散文**，不是判据。
- 影响：`DOC/STATUS.md:20` 把 808 报成"余量"，读者会以为还有空间。实际是：下一批任何一个线程把 fixture 再贴一遍，余量归到 56 而门禁全绿；再下一个人贴一遍，门禁红在**别人的合并**上，而真正吃光余量的那两批已经合进去了。2026-12-01 的 279 → 130 → −602 就是这么发生的，`CREW.md` 里已经记了这条事故，但处置仍靠人。
- 修法（两层，都不改 cap 公式）：
  1. **余量棘轮**：`tools/ci/dup_baseline.json` 记 `{dup_tokens, total_tokens, abs_cap, input_digest, headroom}`。`runall` 在 `headroom < 200` 时打印 `YELLOW dup`（对 `--json` 给 `"level":"yellow"`），在 headroom 比 baseline 下降 > 20% 时红，并指出"哪一批吃的"。注意与 CREW 的 §dup 规则一致：**比较前先对 `input_digest`**，对不上就写"不可比"，不解释差异。
  2. **`--only dup` 不许冒充全绿**：`runall.py:200-246` 现在允许只跑子集并 exit 0。加一行：`--only` 非空时输出首行必须是 `PARTIAL: dup`，`--json` 里给 `partial: ["dup"]`，让"只跑了 dup"这件事没法被当成"门禁全绿"贴进报告。
- 工作量：S（棘轮）+ S（partial 标记）
- 验证：造 1 份拷贝 → `runall` 打印 `YELLOW dup headroom=56 (<200)`，`--json` 里 `level=yellow`；造 2 份 → 红且写着"较 baseline 14048 增加 1146"；恢复后 → 绿。`--only dup` → 首行 `PARTIAL: dup`。

---

# 四、证据链：STATUS.md 逐行核对

### [P0] `DOC/STATUS.md:28,61` 的视口四项数字，在仓库内零证据

- 证据：`DOC/STATUS.md:28`、`:61` 写着「1:1 SSIM 1.0000 / 2× 缩放 SSIM 0.9961 / 编码像素 −77% / 切换首帧 p95 47 ms / 1.00 颗 IDR/切换 / 1:1 命中 8/8」。我实测 `grep -rn "0.9961" --include=*.md --include=*.json --include=*.log .` → **只命中 STATUS.md 自己**；`grep -rn "first_after_ms\|viewport_switch seq" reports/` → **空**。
- 根因：这些数字来自 `tools/hil/viewport_switch_bench.py` 的一次本机运行，手抄进 STATUS；bench 的 `--json-out`（`:548-549`）从未指向 evidence。而 bench 本身是人工验收工具，没有调用者（见 P1-10）。
- 影响：STATUS 用"实测"的措辞给出四个数字，其中三个在仓库里没有任何可复核产物。按 CREW「假验收比没有验收更糟」，这四行现在是负资产 —— 它让后来的人以为视口质量有人守着。视口回归（切回整帧、每次切换 2 颗 IDR、ack 再谎报）今天不会红。
- 修法：两条一起做 —— (1) bench 跑出 `--json-out reports/evidence/viewport/<YYYYMMDD>/bench.json` 并把 host/client log 一起落盘，STATUS 改成指回该目录；(2) 三个不依赖桌面的判据（IDR/切换 == 1、同矩形去抖、1:1 几何）下沉进已在 CI 的 `tests/native/viewport_ack_truth_test.cpp`。做完之后 STATUS 那四行要么有证据目录、要么整行删掉。
- 工作量：M
- 验证：`host_runner` 每次切换改成 2 颗 IDR → `ctest -R viewport_ack_truth` 必须红；bench 用 1 ms 预算跑 → 退出 1 且 `bench.json` 的 `ok=false`。**只证明能绿不算，两个方向都要。**

### [P1] STATUS 里「声称通过但当轮没有证据」的行

- 证据与判定：

  | STATUS 行 | 声称 | 当轮证据 | 判定 |
  |---|---|---|---|
  | `:23` | MSVC 25/25 + 0 告警 | `reports/evidence/nycd-104-105/` 里只有 MinGW `61/61`，**没有 `71482b5d` 的 MSVC 日志** | 当轮无证据 |
  | `:28` / `:61` | 视口四项 | 无（见上条） | 零证据 |
  | `:31` vs `:58` | Linux：`BLOCKED-EXTERNAL，本机没有跑` / `BLOCKED-EXTERNAL 解除，14/14` | 两行互相矛盾 | 自相矛盾 |
  | `:20` | `secret files=731` | 我今天实测 **730** | 数字漂 1 |
  | `:30` / `:57` | Android 608 用例 | `android-tests.txt` 是派生汇总，原始 XML 未入库 | 可复现但证据薄 |
  | `:40` | 真机 13/13、3.67 ms、31.1 fps | `realdevice/20261127/android-control/summary.json` | 可复现（11-27 轮，需真机） |
- 根因：「最后更新」这一列写的是**文档改动的日期**，不是**证据产生的日期**。两者被写成同一个日期，于是几周前的数字看起来像今天的。
- 影响：读 STATUS 的人无法区分"今天验证过"和"抄了一周前的数"。`:31`/`:58` 的矛盾说明连同一个文档内部都没有人对账。
- 修法：STATUS 每个数字旁的日期列改成**证据文件的 mtime / 轮次目录名**，并加一列"证据存在性"（`✅ reports/evidence/...` / `❌ 无`）。做不到有证据的行，数字删掉改成 `未验证`。`secret 730/731` 这类直接改成实测值 —— 数字漂 1 本身无害，但它证明这一格没人在跑完门禁后核对过。
- 工作量：S
- 验证：写一个 `tools/ci/status_probe.py`：读 STATUS 里的数字 → 找证据文件 → grep 该数字 → 输出 `ok / 无证据 / 数字不符`。第一次跑必然在 `:23`、`:28`、`:31`、`:61` 上红/缺，修完后全绿。这条脚本比人工核对便宜，而且**以后每次改 STATUS 都能跑**。

### 证据可复现性分档（今天实测）

| 档位 | 组数 | 例子 |
|---|---|---|
| 一条命令可复现 | 6 组 | 门禁 9/9（`runall.py`）、selftest 38/38、`schema_rev=22`/49/31、contract 29 项、`gen.py --check` 12 文件、MinGW 61/61（需构建） |
| 需构建才可复现 | 3 组 | MSVC 25/25、Flutter 548/~2、Android 608（需 gradle） |
| **已不可复现** | **4 整行** | 视口四项（`:28`/`:61`）、文件互传、摄像头、Linux 全目标（`:31`/`:58` 矛盾） |
| 需真机/外部设备 | 2 组 | 真机 13/13（`.7`/`.217`）、E9 外审（缺评审方） |

---

# 五、CI 与本地：9 个 job 不等价

### [P0] Linux capture 这一道 CI 守望是假的：镜像依赖对不上 → 推定必红，且唯一的关键断言是死的

- 证据（两件事同一条链，合为一条）：
  1. **依赖对不上（我读过两个文件，推定 configure 必红；未实跑 docker —— 本机无 docker，如实标注）。** `native/linux_media/container/Dockerfile:31-44` 的 `apt-get install` 清单是 `build-essential cmake ninja-build pkg-config libx11-dev libxext-dev libxrandr-dev libxtst-dev libva-dev xvfb x11-utils` —— **没有 `libssl-dev`，没有 `libopenh264-dev`**，这两个包只出现在 `:17-23` 的**注释**里。而 `native/linux_media/CMakeLists.txt:170` 是 `find_package(OpenSSL REQUIRED)`、`:193` 是 `pkg_check_modules(NYCDESK_OPENH264 REQUIRED IMPORTED_TARGET openh264>=1.6)`，触发条件正是 `ci.yml:148` 的 `-e NYCDESK_LINUX_CAPTURE=ON`。`build-essential` / `pkg-config` 不传递这两个包，所以 configure 阶段应当在 `find_package(OpenSSL)` 处失败。
  2. **`! grep` 断言是死的（我本地实测复现，见下）。** `ci.yml:121` 是 `! grep -q platform_caps /tmp/tests.txt`。Actions 的 `shell: bash` 是 `bash --noprofile --norc -eo pipefail {0}`，而 bash 的 `-e` **豁免返回值被 `!` 取反的命令** —— 所以这条命令在 `platform_caps` **存在**（也就是应当红）时，返回 0。

     实测（伪造含 `platform_caps` 的 `tests.txt`，跑同一段）：
     ```
     $ bash --noprofile --norc -eo pipefail -c 'cat t.txt; grep -q socket_linux t.txt;
         grep -q keymap_evdev t.txt; ! grep -q platform_caps t.txt;
         echo "STEP_CONTINUED_DESPITE_platform_caps_PRESENT"; test ! -e /nonexistent'
     socket_linux / keymap_evdev / platform_caps
     STEP_CONTINUED_DESPITE_platform_caps_PRESENT
     EXIT=0
     ```
     **更强的对照**：把 `! grep` 单独当成**最后一条**命令，也照样 exit 0（`REACHED` 被打印）。
     所以"把它挪到最后一行"是**错的修法** —— 必须改写成不带 `!` 的形态。
- 根因：依赖清单存在三份（Dockerfile 注释一份、RUN 一份、CMake 的 REQUIRED 第三份），只有 CMake 那份权威，没人对账；`run-ci.sh` 统一了"命令"，让人以为依赖也统一了。而 `! grep` 是 shell 否定最常见的坑。更深一层：`runall --selftest` 只反向验证 Python 门禁，**YAML 里的 inline 断言没有任何"会不会红"的验证** —— 这条断言从写下来的那天起就没人试过让它红。
- 影响：`native-linux-media-capture` 从第一次 push 起就在 configure 阶段红，而红的原因跟被测代码无关；`transport` job 里最关键的负断言（capture 级不许被编进 transport 级）是死的 —— 这正是 W3.1「拆开 BLOCKED」要守的那个回归。结论：**Linux 捕获级今天既没有被 CI 跑过，也没有被 CI 守住。**
- 修法：Dockerfile 补 `libssl-dev libopenh264-dev`（jammy universe 有 `2.2.0+dfsg-2`）；`ci.yml:121` 改成能传退出码的形态 —— `if ctest … -N | grep -q platform_caps; then echo "capture 级串进了 transport"; exit 1; fi`，或把三条搬进 P1-11 的 `parity.py`。依赖清单不要再手抄第三份：从 CMake 的 `find_package/pkg_check_modules ... REQUIRED` 派生 expected apt 清单，由 `parity.py` 对账。
- 工作量：S + S
- 验证：
  - 依赖：`docker build -t nycdesk-linux-media native/linux_media/container && docker run --rm -v "$PWD":/src -e NYCDESK_LINUX_CAPTURE=ON nycdesk-linux-media` 末尾出现 `BUILD-OK capture=ON`；修前死在 `find_package(OpenSSL REQUIRED)`。**（本机无 docker，这条我未实跑，只能在有 docker 的机器上验。）**
  - 断言：伪造含 `platform_caps` 的 `tests.txt` 跑 `:117-122`：修前 exit 0，修后 exit 1。

### [P1] 9 个 job 没有一处数用例数：删测试、静默跳过在 CI 上完全不可见

- 证据：除 `ci.yml:117-122` 的 `ctest -N`，`gates` / `native-linux` / `mingw` / `msvc` / `go` / `flutter` / `android` 都没有比较"跑了多少条"。JUnit 只当 artifact 上载（`:84`、`:186`），从不上解析。
- 根因：「绿 = exit 0」被当成「绿 = 用例都在」。而没有数的检查，删一条用例、加一个 `skip:` 都是静默的。
- 影响：`go test` 打 `ok pkg [no test files]`、Flutter 全 skip、Android 零用例、MSVC ctest 零用例（见下条），全是绿。CREW 里「绿但没跑」那一整类事故，在 CI 上没有任何守点。
- 修法：`tools/ci/testcount.py --junit <file> --min N`，N 进 `parity.toml`；各 job 上传前跑一次；本地 `runall` 也调它。**MSVC 的 ctest 加 `--no-tests=error`**（`ci.yml:219` 既无 `--preset` 也无这个 flag；`noTestsAction=error` 只在 preset 里生效，`native/CMakePresets.json:79-83`）。
- 工作量：M
- 验证：注释掉 `win_media/CMakeLists.txt` 的 `add_test` 段 → 修前绿、修后红；删 `apps/desktop_ui/test` 任一用例 → 本地与 CI 同时红。

### [P1] CI 与 CREW 口径差三处（都是"验证过但回灌错了地方"）

- 证据：
  | 项 | CREW 口径 | `ci.yml` 实际 | 位置 |
  |---|---|---|---|
  | Go | `go vet ./... && go test ./... -race -count=1` | `go build` + `go test ./... -count=1` | `:242,245` |
  | Flutter | `flutter test -j 1` | `flutter test --reporter expanded` | `:275` |
  | Android | 必须 `--rerun-tasks` | `--no-daemon`（无 `--rerun-tasks`） | `:303` |
- 根因：CREW 的结论（`-j 1` 的 FakeAsync 根因、`FROM-CACHE` 假绿）只回灌到了 CREW.md，没回灌 workflow。而 `apps/android/gradle.properties:21` 是 `org.gradle.caching=true` —— 一旦有人为了提速加一条 gradle 缓存步骤（非常可能），立刻变成"构建成功、一条用例没跑"。
- 影响：竞态与 vet 缺陷在信令服务器（并发最重的模块）上完全不可见；Flutter 在 CI 上会假红并烧掉 6 小时（无 `timeout-minutes`）；Android 的假绿是定时炸弹。
- 修法：三处按 CREW 补齐；顺手给每个 job 加 `timeout-minutes`（flutter 20 / native 30 / android 30）、`permissions: contents: read`、JUnit 类 artifact 加 `if-no-files-found: error`。
- 工作量：S
- 验证：故意写 `fmt.Printf("%d", "x")` → vet 红；known race 加进 signaling → `-race` 红；Android 连跑两次，第二次输出不含 `FROM-CACHE`。

### [P1] 方案：让"CI 是否真的守住"变成本地可核对的事实

远端 Actions 今天不可核对（用户明确暂不同步 GitHub），所以不能靠"再等一次 push"。设计如下，**纯 stdlib、无 Docker、秒级**：

1. `tools/ci/parity.py --check`
   - ① `ci.yml` 的 job 集合 ↔ `parity.toml` 声明集合**双向相等**（CI 加 job 没登记、或本地口径项在 CI 里不存在，都红）；
   - ② 每个 `run:` 必须登记在 `ci_commands`（有人往 workflow 里塞命令不登记就红）；
   - ③ lint：`^\s*!\s` 开头的行（就是上面那个坑）、`continue-on-error`、`|| true`、非 artifact 步骤的 `if: always()`、`ctest` 未带 `--preset`/`--no-tests=error` → 全红；
   - ④ **依赖对账**：解析 `native/linux_media/CMakeLists.txt` 的 `REQUIRED` 依赖，与 `container/Dockerfile` 的 apt 清单按映射表对账 —— **今天就会红在 `libssl-dev` / `libopenh264-dev` 上**，即 P0 那条。
2. `tools/ci/parity.toml`：job ↔ 命令映射 + 每 job 期望用例数（MSVC、Flutter、Android…）。**刻意与 `rules.toml` 分开**，避免"检查清单"和"质量阈值"被一起调（P0-2 的教训）。
3. `tools/ci/testcount.py --junit <f> --min N`：JUnit 计数断言。
4. 接线两处：`tools/test/ci_selftest.sh` 末尾加 `python tools/ci/parity.py --check`；`ci.yml` 的 `gates` job 加同名一步。

**不用 `act`**：本机无 `act`、无 `docker`；且 act 不支持 `windows-latest`，MSVC / MinGW / Flutter 三个 job 本来就复刻不了，只能覆盖 4 个 Linux job。

**关于「`| tee` 会不会吃退出码」**：**不会**。Actions 的 `shell: bash` 是 `bash --noprofile --norc -eo pipefail {0}`，pipefail 开着，21 处 `| tee` 都保留真实退出码。这条我实测过，不要按"加 pipefail"去改 —— 那是错的修法。

- 工作量：M
- 验证：`python tools/ci/parity.py --check` 在今天的树上必须**红在 ④（依赖对账）** —— 这就是它有效的第一个证据；补上 Dockerfile 后转绿。再往 `ci.yml` 加一条未登记 `run:` → 红。

---

# 六、性能判据：哪些是"一次测量"

## 结论

会自己变红的性能判据只有三组，且**全部不在 9 道门禁、也不在 CI**：
- ctest 里的 1:1 几何 / 策略档位常量 / `black_frame` 的 33 ms 边界（后者余量 540×，等于只防挂死）
- 四个需要人手工起桌面的脚本
- 两套**没有任何调用者**的工具（`viewport_switch_bench.py`、`longrun_summary.py`）

**码率、IDR 字节占比、帧间隔（卡顿）三项完全没有判据。**

### [P1] `viewport_switch_bench.py` 的判据没有执行者

- 证据：判据在 `tools/hil/viewport_switch_bench.py:45-48`（`LATENCY_BUDGET_MS=300`、`IDR_BUDGET_PER_SWITCH=1`、`MIN_SAMPLES=6`）、`:457-459`、`:474-476`、`:488-490`、`:538-540`、`:554-555`（`RESULT=PASS/FAIL`，返回 0/1）。它好在判据 **dimensionless 或远大于实测**（300 ms vs 实测 47 ms；IDR 只看颗数），还做了 host/client 两侧交叉核对（`:543-545`）。
  但全仓 `grep -rn viewport_switch_bench` 只命中 `DOC/STATUS.md:28,61` 和脚本自身；`runall.py:39-53` 不含它；`ci.yml` 没有 bench job。
- 根因：bench 被定位成"人工验收工具"而非流水线一环，"有判据"于是退化成"有人记得跑的时候有判据"。
- 影响：等于没有判据。红了只拦住当时手动跑它的那个人。
- 修法：见 P0-4（数字落 evidence + 三条无量纲判据下沉 ctest）。
- 工作量：M
- 验证：见 P0-4。

### [P1] 文档写着的 `p95 frame gap ≤ 50 ms` 与 `avg fps ≥ 28`，实际跑的 harness 从不检查

- 证据：`tests/hil/longrun/README.md:52,54` 与 `reports/TEMPLATE-stage-c-longrun.md:78` 要求这两条；实现它们的 `tools/hil/longrun_summary.py:38-42` **无任何调用者**；真正在跑的 `tools/test/longrun-video.ps1` 全文 grep `frame_gap` 为空，`:502-514` 的 12 条断言里没有 gap / avg fps。
- 根因：两套 harness 并行演进，`longrun_summary.py` 只当"可跑的解析器"交付，没接线。
- 影响：pps p05 合格但出现周期性单秒 100 ms 卡顿时，长稳仍 PASS；模板里那一栏永远没有工具产物可填。
- 修法：`longrun-video.ps1` 加 `frame_gap_p95 ≤ 50 ms` 断言，或直接调 `longrun_summary.py --json` 并把 `problems` 并入判定。**两种只留一份阈值。**
- 工作量：S
- 验证：构造 `gap=100ms` 的 NDJSON → `--max-p95-gap-ms 50` 退出 1。

### [P1] 码率只打印、IDR 字节占比未测量

- 证据：`tools/test/longrun-video.ps1:355` 算 `avg_kbps`、`:462` 打印、`:478` 写 metrics，但 `:502-514` 的断言里没有 kbps；`native/common/include/nycdesk/media/video_wire.hpp:56` 只有 `keyframes` **颗数**，全仓 `grep keyframe_bytes` 为空；`native/win_media/encoder_mf.cpp:409-440` 的 rate control 回读只打 `verified=`。实测值 `reports/evidence/p1-longrun/w5-2-w-w-20261125/metrics.json`：`avg_kbps=995.5` vs target 8000。
- 根因：码率被当"信息"不当"契约"；IDR 只关心"能否重同步"，不关心"占多少带宽"。
- 影响：码控失效（max bitrate 没生效、GOP 被改小）不会有任何红。弱网时带宽被吃满或画质莫名下降。
- 修法：stats 增 `keyframe_bytes`；断言 `avg_kbps <= max_bitrate_kbps`（硬上界）+ **动画激励场景**下 `avg_kbps >= 0.25 × target`（静止桌面低码率是正确行为，套上去必假红，见 `feedback_gate.hpp:1-23` 的 200 kbps 事故）；IDR 字节占比先测 3 轮再定阈值。
- 工作量：M
- 验证：`max_bitrate` 配成 target 一半 → 断言红；`keyframe_interval` 60→15 → IDR 占比上升，设了上限则红。

### [P1] 同一门槛 4 份手抄，fps 底线已有 28 / 20 / 18 三个

- 证据：`longrun_summary.py:39-40`（28 fps / 50 ms）、`longrun-video.ps1:13-14,507-508`（p05 ≥ 20 / frames ≥ 90%）、`longrun_matrix.ps1:9-14,159-167`（last5 ≥ 18 / 32400 帧 / 1800 s）、`tests/hil/longrun/README.md:52,54`。`longrun_matrix.ps1:16-17` 的注释自认「复用退出码会让本卡没测到变成本卡通过」，于是复制阈值。
- 根因：每次"按本卡阈值再写一份"，没有共享 budget 源。
- 影响：改一处其余三处静默漂移；合并长稳报告先要争"哪条才算数"（`g4-longrun-w-w.md:6` 与 `coord/e6-protocol.md:18` 已经为 RSS 口径吵过）。
- 修法：`tools/hil/budgets.toml` 单源（每条带 `why` 与来源），三脚本 + bench 全读它；`runall.py` 加一条"可解析 + 键齐全 + 引用者 ≥ 3"的前置自检，**不改 9 道门禁语义**。
- 工作量：S
- 验证：把 `min_fps_p05` 改成 25，三脚本打印的 budget 都是 25；删一个必需键 → 前置退出 2。

### [P1] RSS 漂移判据量的是 WorkingSet64（OS 驻留集），这直接造成了那条 5.64% 的红

- 证据：`tools/test/longrun-video.ps1:108-114`（采 `Process.WorkingSet64`）、`:379-392`（peak − first）；`reports/g4-longrun-w-w.md:20,37`（5.64% → FAIL）；`reports/g4-longrun-rss-rootcause.md:39`（私有字节 196.1–196.4 MB，**0.0%**）、`:54`（明确写作量的是驻留集）。
- 根因：用"内存增长"的判据去量一个会被 OS 换页/裁剪的量。`:379-381` 的注释声称"不会把零星工作集裁剪误判成泄漏"，但实测恰恰被早期一个 +7.4 MB 驻留尖峰判红，而私有字节全程平坦。
- 影响：长稳可能随机假红；真泄漏若只体现在私有字节又可能漏掉。团队会逐渐习惯性忽略这条红 —— 那是比假绿更坏的习惯。
- 修法：泄漏判据改量 `PrivateMemorySize64`（或末段中位数 vs 首段中位数），工作集降为信息行。**判据定义变更须用户批准（D-021，`coord/e6-protocol.md:19`）**，本条只提不改。
- 工作量：S + 一次批准
- 验证：同一份证据按私有字节复判 0.0% PASS；再让进程分配 50 MB 不释放 → > 5% FAIL。两个方向都要证明。

## 「无回归判据」清单

2× 缩放 SSIM 0.9961、编码像素 −77%、`avg_kbps`、max bitrate 生效性、IDR 字节占比、软件解码 35.3 ms/帧、980 msg/s、3.3 Hz 自激条数。
外加"有判据但无人调用"的整组：viewport bench 全部四项、`longrun_summary.py` 的 avg fps / gap。

## 判据设计（最小可行，分层）

**为什么分层**：无量纲判据（颗数、几何是否相等）与硬件无关 → 进 ctest；时间/带宽与机器和内容相关 → 独立 bench，只跟同机同构建的基线比。

- **L0 离线确定性（现有 CI 就跑）**：在 `tests/native/viewport_ack_truth_test.cpp` 扩三句 —— `idr_per_switch`（几何变化切换 → `CHECK_EQ(forces_after - forces_before, 1u)`）、`dedup_static`（同矩形重复 N 次 → 总 forced == 1 且 N−1 次 `reason=Static`，把 bench `:474-476` 原样搬进来）、`one_to_one_geometry`（已有，保留）。
- **L1 预算单源** `tools/hil/budgets.toml`，每条带 `why`。示例：`min_avg_fps = 28  # why: 30fps 目标留 7% 抖动余量`、`max_gap_p95_ms = 50  # why: 33.3ms 帧间隔 + 约一帧余量`、`latency_p95_ms = 300  # why: 一次模式切换的可感知上界`、`idr_per_switch = 1  # why: 重同步的最小值`。
- **L2 基线回归（只比同机同构建）**：bench 加 `--baseline <json> --max-regress-pct 50`；evidence 里的 `host_sha256` / `machine_id` 不一致时打 `INCOMPARABLE` 并 exit 2 —— 与仓库 dup 的 `input_digest` 规则同构。
- **放哪跑**：L0 留 ctest；L1/L2 放 `tools/hil/` 下的独立入口，由 automation 每周跑一次并落 evidence（无 self-hosted runner 前）。**不进 9 道门禁** —— 需要桌面/编码器，放进去会让无桌面环境永久红。

**避免硬件不同导致假红**：硬门禁只放无量纲项；时间类用同机基线 + 1.5× 容差；阈值与实测保持 ≥ 10× 余量；Debug 构建时间不作判据；码率判据只在动画激励场景生效。

---

# 七、其余结构性问题

### [P1] boundary 的规则②③⑤ 是关键字黑名单，协议结构体可以在平台层构造

- 证据：`tools/ci/boundary_check.py:1-31`（5 条规则）、`rules.toml [boundary]` 的 `logic_headers` 只有 5 个名字、`profile_headers` 只有 `profiles_gen.hpp`。实测：`native/win_media/probe_inc.cpp` 写 `#include "nycdesk/protocol_gen.hpp"` + `nycdesk::Message m{};` → **pass**；而 `#include "nycdesk/json.hpp"` → fail（命中 `JSON_WORD_RE`）。
- 根因：规则②按"点名的 5 个逻辑头"判，规则⑤按"点名 1 个 profile 头"判，但协议头（`protocol_gen.hpp` / `protocol_codec_gen.hpp` / `errors_gen.hpp`）两个名单都没进。README 的四层归属表要求平台层不出现协议结构体。
- 影响：平台层可以合法地构造协议消息、调 codec，从而把业务逻辑悄悄下沉，而边界门禁报 0 违规。这正是规则②⑤ 存在的原因（QA 复现的 `if (chroma == Chroma::Yuv444) return 12000;` 是同一个病的一个变种）。
- 修法：把 `protocol_headers` 加进 rules.toml，规则②的名单从 `logic_headers` 扩为"logic_headers ∪ protocol_headers"；**白名单方式而不是再加一条正则** —— 因为这次漏的正是"名字没进名单"，再加关键字只会漏下一个。给 `--selftest` 补一个 `boundary_protocol_header.cpp` 夹具。
- 工作量：S
- 验证：`--selftest` 必须新增 `DETECTED boundary_protocol_header`（条数从 38 变 39）；恢复我的探针文件必须先红后绿。**注意：先跑一遍现有代码库里有没有合法的平台层 include 协议头**，有的话那是设计决定，要写进白名单并给理由，不能直接判红。

### [P1] `common_sync` 只对账两份手写 CMake 清单，磁盘上"两份清单都没列"的文件不可见

- 证据：`tools/ci/common_source_sync.py:34-48`（`_common_sources` 解析 `add_library(nycdesk_common STATIC …)` 块）、`:79`（`missing = common - win - excluded`）。实测：新增 `native/common/src/probe_orphan.cpp` → **pass**。
- 根因：判据是「common 的清单 ⊆ win 的清单」，而"磁盘上有、两份清单都没有"不在判据里。这道门禁的原始事故（`net_bsd.cpp` 没进 win 清单 → MSVC LNK2019）确实被它守住了，所以它没有写错 —— 它只是没覆盖"孤儿源文件"。
- 影响：孤儿源文件编译不进任何一端，是死代码，不会 LNK2019 但会腐烂（有人照它改接口，改完发现没生效）。严重度低于原事故。
- 修法：加一条 `native/common/CMakeLists.txt` 的清单 vs `native/common/src/**/*.cpp` 的集合差，输出为 `problems`（理由同排除表：能编译进去和被人忘掉，构建结果上完全一样）。
- 工作量：S
- 验证：新增 `probe_orphan.cpp` 不带进清单 → `runall` 红并点名；带进清单 → 绿（此时 `common_sync` 的 win 侧还得跟，形成闭环）。

### [P1] 9 道门禁只 7 道有反向断言，`metrics` 与 `common_sync` 从未被证明能红

- 证据：`tools/ci/runall.py:112-120` 的 `SELFTEST_GATES` 只有 7 项；`EXPECTED_FIXTURES`（`:59-110`）38 条里没有这两道。而 `DOC/STATUS.md:21` 把 `38/38` 当成"门禁自测全绿"。
- 根因：`emit_selftest` 的 `expected` 是按门禁各自声明的，加门禁时没人被要求"也要证明它能红"。
- 影响：`metrics` 的三条判据（`reuse_ratio >= 0.6`、`platform_loc <= 15000`、`dup_ratio <= 3%`）和 `common_sync` 的两条（`missing` / `stale`）今天没有任何证据说明它们能返回 `fail`。一条永远返回 `pass` 的检查与没有检查在行为上一样，只是更贵。
- 修法：给两道各补一个反向夹具进 `EXPECTED_FIXTURES`（`metrics` 用 `--root` 指向一个人造小树，`common_sync` 用临时 CMakeLists 对），条数 38 → 40。**不许通过把 `expected` 调小来变绿。**
- 工作量：S
- 验证：`runall --selftest` 必须从 38/38 变 40/40；把对应判据常量故意改宽松 → 对应夹具 MISS，selftest 红。

### [P2] `metrics` 的 dup 判据用更宽松的阈值，永远不可能先红

- 证据：`tools/ci/metrics.py:329` `dup_ok = metrics["dup_ratio"] <= metrics["dup_max"]`，`:331` 让它参与 `passed`；`dup_max` 来自 `[dup].ratio_max` = **3%**，而同一条量在 `dupcheck.py` 里被 `abs_cap_ratio` **1.5%** 的绝对上限守着。
- 根因：两处各写了一份 dup 判据，一处按比例、一处按绝对量，比例那份更松。
- 影响：`metrics` 里的这条断言是死重 —— 它永远不会比 dup 门禁先红，所以它守的东西不存在。读 `metrics` 报告的人会以为 dup 有第二道防线。
- 修法：删掉 `metrics` 的 `dup_ok` 参与判定（`dup_ratio` 保留为信息字段），或者改成读 `dupcheck` 的同一个 cap 口径。**能删就删**。
- 工作量：S
- 验证：`metrics` 在 dup 红时仍然 pass（证明它确实不参与），而 `dupcheck` 红 —— 两者当前行为一致，删掉后行为不变，`payload` 少了 `dup_max` 断言位。

### [P2] `mini_test` 退出码 = 失败用例数，恰好 256 条失败时算绿

- 证据：`tests/native/mini_test.hpp:84,94`，`run_tests.cpp:30` 直接 `return RunAll(filter)`。
- 根因："退出码 = 失败用例数"这个设计把 0 赋予"没有任何失败"，而 POSIX 退出码只有 8 位。
- 影响：一次破坏面很大的回归（公共头编译错误导致全红）在 `failed_cases % 256 == 0` 时以 0 退出，ctest 判 Passed。当前聚合几百条用例，256 不是天方夜谭 —— 这是一类"越大越绿"的荒谬。
- 修法：`return failed_cases == 0 ? 0 : 1;`，失败数只打到 stdout。
- 工作量：S
- 验证：构造 256 次失败（在 `Fail()` 里循环）→ 修前退出 0、修后退出 1；全绿仍退出 0。

### [P2] `check.hpp` 的 `Finish()` 只读一个计数器，而它的注释说的是另一回事

- 证据：`tests/support/check.hpp:43-50`（`Finish` 只看 `test_support::Failures()`）、`:56-59`（`#ifndef CHECK` 让位给 mini_test 的宏）。`Finish` 是**活的**：7 个 TU 在调它（`native/peer/tests/args_test.cpp:108`、`native/win_media/tests/{ecdsa_verify,ffi_smoke,host_auth,local_input,render_win,wheel_axis}_test.cpp`）。我逐个确认这 7 个**都不包含** `mini_test.hpp`，所以今天账本是一致的。
- 根因：宏换了账本（`CHECK` 记到 `nycdesk::test::FailureCount()`），收尾函数没换（只读 `test_support::Failures()`）。`:55-56` 的注释写着「两边都包含的文件（json / protocol_codec 这类既用 mini_test 又用本文件诊断输出的）」，**但我核实过：没有任何 TU 同时包含两者**。注释描述的是一个不存在的状态 —— 按 CREW「注释与实现反向，比没有注释更贵」，这行注释本身是资产减项。
- 影响：任何以后同时包含两者的 TU 会打印 `PASS` 却在有失败时退出 0 —— 一条真失败被洗成绿，失败行打在 stdout 里没人看。今天触发不到，但触发时无声。
- 修法：`Finish` 改成同时检查两个计数器（`Failures() + ::nycdesk::test::FailureCount()`），**并删掉那段说反了的注释**。或者更彻底：在 `check.hpp` 的 `#ifndef CHECK` 之前加 `#ifdef NYCDESK_TESTS_MINI_TEST_HPP_ #error` —— 把隐患变成编译期错误，能删掉一个运行期分支。
- 工作量：S
- 验证：造一个同时包含两者的最小 TU，`CHECK(false); return Finish("x");` → 今天打印 `PASS` 退出 0，修完必须退出 1（或编译失败）。再对现有 7 个 TU 各跑一次，全绿必须不变。

### [P2] secret 门禁靠变量名关键词，日志文本里的 "pair code" 漏过

- 证据：`tools/ci/secret_leak_check.py` 的 `[secret].keywords`（8 项）；实测 `log("x=%s", pairing_code_display)` → fail（命中 `pairing_code`），`log("pair code: %s", s.c_str())` → **pass**。
- 根因：判据是"变量名里有没有关键词"，而泄漏可以只发生在日志文本里。
- 影响：`NYCLOG("pair code: %s", code)` 这种写法不被拦。低频但完全可行。
- 修法：把关键词同时匹配**格式字符串字面量**（这是本次漏掉的位置），而不是只匹配标识符。注意这会扫到大量文案，需先跑一遍看误报量再定。
- 工作量：S
- 验证：`secret_leak_check.py` 在探针文件上先 fail；对现有 730 文件必须仍 0 泄漏（**先证明没有新增误报**）。

### [P2] STATUS / CREW 的口径数字过期

- 证据：`CREW.md` 写「门禁必须 8/8，`--selftest` 36/36」；实际 `runall.py:39-54` 是 9 道、`:59-110` 是 38 条。`DOC/STATUS.md:20` 的 `secret files=731`，今天实测 **730**。
- 根因：数字抄进散文，散文没人跟着代码改。`runall.py:296,305` 的 help 已经改成现算了，是同一个教训的另一半 —— 只改了一处。
- 影响：CI 与本地对账时参照物本身是错的；下一个人"照 CREW 对数字"会得出错误的绿的结论。
- 修法：散文里删掉数字，写成「跑 `python tools/ci/runall.py --help` 看当前道数」；STATUS 的 `secret=731` 改实测值。
- 工作量：S
- 验证：`grep -n "8/8\|36/36" CREW.md` 零命中；`status_probe.py` 对 `:20` 不再报"数字不符"。

---

# 八、分批实施计划

原则：先做**能立刻让"绿"变可信**的事，再做"补覆盖"，最后做"性能"。每批都能独立验收、独立回滚。

## 第 1 批（半天，零产品代码风险，收益最大）

| # | 动作 | 文件 | 判据 |
|---|---|---|---|
| 1 | 修 `session_control_test.cpp` 的 `if` 位置 | `native/win_media/tests/session_control_test.cpp:92` | `ctest -R session_control -V` 出现 `lock_state_watch source=` |
| 2 | 加 `rules_guard.py` + `rules.lock.json`，进 runall 作第 10 道 | `tools/ci/` | 改 `abs_cap_ratio` 不动 lock → 红 |
| 3 | 加 `dup_baseline.json` + 余量棘轮 + `--only` 打 `PARTIAL` | `tools/ci/` | 1 份拷贝 → `YELLOW`；2 份 → 红 |
| 4 | STATUS 里 4 行零证据数字标 `未验证` / 删；`:23` MSVC 标"当轮无证据"；`:31`/`:58` 矛盾收口 | `DOC/STATUS.md` | 全文无"无证据却声称数字"的行 |
| 5 | 加 `status_probe.py` | `tools/ci/` | 首跑在 4 行上红/缺，修完全绿 |

**为什么这批在先**：1 是唯一一条用户特性能撞上的假绿；2/3/4/5 决定"以后再有人说绿，这句话有没有分量"。做完之后门禁从 9 道变 10 道、selftest 38 → 40（见第 2 批）。

## 第 2 批（1–2 天，清假绿路径 + 补齐 selftest）

- X11 闸门反转（`x11_test_env.cpp:48`）+ `run-ci.sh:107` 同步
- `ffi_smoke` 补 `SKIP_RETURN_CODE 77` + `add_dependencies(nycdesk_host)`
- `session_recovery_test` 未知参数返回 2，`--only=` 取值集合单源
- Flutter：`render_fonts` 闸门只罩截图那一跳；`host_instance_e2e` 五条全注册
- `mini_test.hpp` 退出码改 0/1；`check.hpp` 加 `#error` 互斥
- boundary 加 `protocol_headers` 白名单 + 夹具；`common_sync` 加孤儿源检查
- `metrics` 删 dup 判定；给 `metrics`/`common_sync` 各补反向夹具（38 → 40）
- `secret` 关键词扩到格式字符串（先测误报）

判据：`runall 10/10`、`--selftest 40/40`；上面每条各自的"先红后绿"记录。

## 第 3 批（1–2 天，CI 可核对化）

- `parity.py` + `parity.toml` + `testcount.py`，接进 `ci_selftest.sh` 与 gates job
- `Dockerfile` 补 `libssl-dev libopenh264-dev`；`ci.yml:121` 改可传退出码
- `ctest --no-tests=error`；Go 补 `vet`/`-race`；Flutter 补 `-j 1`；Android 补 `--rerun-tasks`
- 每 job 加 `timeout-minutes`、`permissions: contents: read`、JUnit artifact `if-no-files-found: error`

判据：`parity.py --check` 在修 Dockerfile 前红、后绿；删一条用例 → 本地与 CI 同时红。

## 第 4 批（≥2 天，性能判据）

- `tools/hil/budgets.toml` 单源，三脚本 + bench 改读它
- L0 三条无量纲判据下沉 `viewport_ack_truth_test.cpp`（进现有 ctest）
- bench `--json-out` 指 evidence + `--baseline`；automation 每周跑一次并提交 evidence
- `keyframe_bytes` 入 stats；kbps / IDR 占比断言
- RSS 改量私有字节（**需 D-021 批准**，单独报 Captain）

判据：每项各有"能红能绿"的记录；`DOC/STATUS.md` 的视口四行改成指回 evidence 目录。

---

# 九、需要 Captain 拍板的事

1. **`rules_guard.py` 作为第 10 道门禁**是否接受 —— 它把"改阈值"从顺手一行变成需要显式提交 lock + 理由。这是本报告最重要的一条，但它改变了团队改阈值的日常动作。我建议接受，并把"收紧也在内"写进 CREW，否则它会变成"每次改阈值都要更新一个文件"的摩擦。
2. **RSS 判据改量私有字节**（P1-18）属判据定义变更，`coord/e6-protocol.md:19` 要求 D-021 批准。影响 `DOC/STATUS.md:39` 与那份 5.64% 的结论。
3. **boundary 加 `protocol_headers`** 之前要先确认现有平台层有没有合法的协议头 include（有则按白名单 + 理由放行）。
4. `DOC/STATUS.md` 里 4 行零证据的数字：删掉还是标 `未验证`？我倾向标 `未验证` 并在第 4 批做完后删。
