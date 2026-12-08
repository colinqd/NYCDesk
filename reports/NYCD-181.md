# NYCD-181 · dup 余量 45 → 1474（抽公共段，未动任何阈值）

分支 `chore/NYCD-181-dup-headroom`，基于 `main` = `678dbae0`。纯重构：没有一处逻辑改动，
没有改 `tools/ci/rules.toml`，没有删/放宽断言，没有跑 `--update-baseline`。

## 前后对照

**main `678dbae0`（实测）**

```
YELLOW dup 20802/1389810 (1.50%) cap=20847(1.50%) headroom=45 [cap 20847 = 1.50% × 总 token（高于地板 5700）, ratio_max 3.00%, 958 files, input 71a8dc959c2e]
  YELLOW 余量 45 < 200：下一批先抽公共段再写新测试（不许抬 cap）
  ratchet=ok 与基线一致（20802）且 input_digest 相同
PASS boundary files=165 violations=0 platform_loc={'native/win_media': 15099, 'native/linux_media': 7192, 'apps/android/app/src/main': 10991}
```

**本分支（实测）**

```
PASS dup 19365/1389261 (1.39%) cap=20839(1.50%) headroom=1474 [cap 20839 = 1.50% × 总 token（高于地板 5700）, ratio_max 3.00%, 960 files, input 9c36afc6a016]
  ratchet=stale 与基线不可比：input_digest 变了（基线 71a8dc959c2e → 本次 9c36afc6a016，代码变了）。本轮不报警；提交前跑 --update-baseline 把本次实测值写成新记录
PASS boundary files=165 violations=0 platform_loc={'native/win_media': 15047, 'native/linux_media': 7184, 'apps/android/app/src/main': 10991}
```

| 量 | 前 | 后 | 差 |
|---|---|---|---|
| dup tokens | 20802 | **19365** | −1437 |
| cap（1.5% × total） | 20847 | 20839 | −8 |
| headroom | 45 | **1474** | +1429 |
| 目标（余量 ≥ 300，即 dup ≤ 20547） | — | 19365 | 超额 |
| `native/win_media` LOC | 15099 / 15100 | **15047 / 15100** | −52（余量 53） |

`input_digest` 变了，所以两组数不可比大小以外的东西（按 CREW「跨线程比 dup 必须带 digest」）。
ratchet 显示 stale 是预期的：基线由 Captain 在合并时刷，本轮刻意没动。

## 逐块：抽到哪、为什么这样切

### 1. `upgradeapply` 测试（原块 127 + 61 + 54 + 46 + 41 tokens）→ 已消失

`server/signaling/internal/upgradeapply/apply_test.go` 里加三个同包 helper：

- `(*fixture).requireAllPrefixed(t, prefix)` —— 原来 `for _, file := range f.files { if got := f.content(...);
  !strings.HasPrefix(got, "old-") { t.Fatalf(...) } }` 这段在 **6 条用例里各抄一遍**（255/282/296/310/330/401 行），
  且 script_bundle_test 里还有一份。这是同一件事：失败路径必须把三个文件留在原样。
- `(*fixture).applyAndRequireHealthy(t, runner)` —— 跑 `Apply` 并断言成功终态（替换/重启各 3、内容 `new-*`、
  journal 落 `phaseHealthy`）。合成包与脚本同构包两条入口的差别只在包怎么造，终点必须同一份断言。
- `finishArchive(t, tarWriter, gzipWriter, buffer)` —— 两个打包路径（`makeArchive` / `tarStage`）的
  `tar.Close() → gzip.Close() → Bytes()` 收尾。

断言一条没删、一条没放宽：`requireAllPrefixed` 与原来的循环逐条等价（只是失败信息统一成带 prefix 的一句），
`applyAndRequireHealthy` 把两份逐字相同的 9 行断言合成一份。

行数：`apply_test.go` 397 → 386，`script_bundle_test.go` 278 → 253。

### 2. Kotlin `FileSenderTest` ↔ `FileTransferControllerTest`（91 tokens）→ **不可抽**

块从第 1 行开始，内容是 `package` + 9 行 `import`（`FileInbound` / `FileMsg` / `Json` / `assertEquals` …）。
Kotlin 的 import 必须逐文件声明，没有"共享 import"这种构造。它出现在 dup 面板里，是"两个同类测试
用同一批依赖"的自然结果，不是复制粘贴。抽不动，也不该抽。

### 3/5. `socket_linux.cpp` ↔ `socket_win.cpp`（84 + 81 tokens）→ **只抽了能抽的那半（本轮没剩下可抽的）**

先把前提核对了一遍：任务书说的「地址解析 + 重试节奏 + 错误分档」**已经**在 common 里——

- `native/common/src/transport/net_bsd.cpp:71` `ResolveTcpAddress`（头注释：「POSIX 与 Winsock 都提供 BSD 的
  getaddrinfo，骨架逐行相同，所以只写一份」）
- `native/common/include/nycdesk/transport/net_socket_ops.hpp:52` `ListenAndQueryPort` / `BindAndQueryPort` /
  `SendToRaw`（模板 + 平台传 closer）

剩下的 6 行是「调 `ResolveTcpAddress` → `::socket(...)` → 判无效句柄」，而它的分歧正是平台语义：

```
// 没有收进来的两步是平台语义确实相反的（见 net_platform.hpp 的头注释）：
// 监听端口的选项（SO_EXCLUSIVEADDRUSE vs SO_REUSEADDR + 非阻塞时机）与带超时建连
// （Windows 建连成功后回阻塞 + select，Linux 常驻非阻塞 + poll）—— 那两步合并需要
// 「建连后是否回阻塞」这类开关，是伪抽象的开始，所以它们留在各自平台文件里。
```

要合并这 6 行，必须把 `socket()`、无效句柄判定（`fd < 0` vs `INVALID_SOCKET`）、设置选项、非阻塞方式
四件事当参数传进去——按 `net_socket_ops.hpp` 自己的判据（「除句柄类型与长度类型之外逐字节相同」）它不该进。
硬抽的实测收益是每函数 3 行、每文件 6 行，代价是一个新模板和一处"建连后回不回阻塞"的开关。
**停在这里**，按任务书「不要为了数字硬抽」。

### 4. `ecdsa_verify.cpp:157` ↔ `ffi_smoke_test.cpp:472`（82 tokens）→ 抽进 common

P-256 SubjectPublicKeyInfo 的 DER 前缀原本在**三处**各有一份：产品（`ecdsa_verify.cpp` 的
`kP256SpkiPrefix` + `LooksLikeP256Spki`）、单测（自己又写了一遍 28 字节数组）、`device_identity.cpp`
（`kP256SpkiBytes = 91` 硬编码）。这是契约字节（`docs/pin-manifest.md §1.1/§5`），不是实现细节：

- 新增 `native/common/include/nycdesk/crypto/p256_spki.hpp`：`kP256CoordinateBytes` / `kP256SpkiPrefix` /
  `kP256SpkiBytes` / `LooksLikeP256Spki()`（inline，纯头文件，不动 `common_sync` 清单）。
- `ecdsa_verify.cpp` 改成 `crypto::LooksLikeP256Spki` + `crypto::kP256SpkiPrefix`，本地那份删掉。
- `ffi_smoke_test.cpp` 从契约头取前缀、只单独置 `0x04` 标记位，不再抄字节数组。
- `device_identity.cpp` 的 `91` 改成 `crypto::kP256SpkiBytes`（编码方向也吃同一份事实）。

为什么这样切：两边一起抄错时断言照样绿（这是 CREW 的「检验器与被检对象同源」的同一类病）；
把字节定在 common 之后，产品、单测、编码方向只有一个来源。平台相关的 CNG 调用（`BCryptImportKeyPair`
等）原地不动。行数：`ecdsa_verify.cpp` 185 → 175，`ffi_smoke_test.cpp` 714 → 695。

### 6/9. `native/client/main.cpp:28/30` ↔ `client_runner.cpp:15` / `viewport_ack_truth_test.cpp:9`（70 + 67 tokens）→ **任务前提不成立**

任务书猜「`main.cpp` 里可能还留着一份本该只存在于 `client_runner` 的参数解析」。实测不是：
这两块是**标准头前导**——`<string> <string_view> <thread> <vector>` 这一串 `#include`（main.cpp:28-35
对 client_runner.cpp:15-22、viewport_ack_truth_test.cpp:9-16）。同族还有 main.cpp:31 ↔ host/main.cpp:22、
client_runner.cpp:18 ↔ host/main.cpp:22。`main.cpp` 里没有任何重复的参数解析可以删（参数解析在
`ParseArgs` 里各壳一份，那是两个不同程序的 CLI，不是死代码）。

抽法只可能是"做一个公共 std 头"，那会把每个 TU 的真实依赖藏进一个聚合头，正是仓库纪律里
「新代码必须先定位到层」要防的东西。不抽。

### 7. Go `upgradehttp_internal_test.go:158` ↔ `w16_test.go:220`（70 tokens）→ **跨测试包，Go 抽不动**

两个文件同目录但**不同包**：`upgradehttp_internal_test.go` 是 `package app`（白盒，要测不导出的
handler 与分流判据），`w16_test.go` 是 `package app_test`（黑盒）。要共用就必须建一个第三方包；
`server/signaling/test/harness` 已经是这个角色，但它 `import app`，白盒测试文件再 import 它就是
import cycle。抽出去等于为这段 12 行的 `Run` 启动/就绪等待新建一个只为测试存在的包。
收益 70 token（当前余量 1474），成本是一条新的包边界——不做。

### 8. `tls_openssl.cpp:992` ↔ `tls_schannel.cpp:442`（69 tokens）→ 抽了会丢诊断，停手

共享的确实有：`DialTls` 的签名、`out == nullptr` 检查、`*out = nullptr`、`pin_required != !pin.empty()`
的自洽检查。但 Windows 侧在这条路径上有**用户可见的诊断**（`std::fprintf(stderr, "tls: pin 口径与 pin
本身矛盾（…）")`、以及 `--tls-pin` 长度不对时的 `%zu` 提示），Linux 侧没有。把检查搬进 common 要么丢
这些 stderr（行为变化，越界），要么把 reason 出参穿进来换 8 行。按「纯重构、行为完全不变」的硬边界，
不动。

### 10. `host_instance_win.cpp:190` ↔ `host_instance_linux.cpp:189`（67 tokens）→ 抽进 common（inline）

取锁之后的收尾（默认可执行路径 → `ExeFacts` → `CompleteHostInstanceAcquisition`）两端逐字相同，
差别只有「文件大小/修改时间怎么取」，改成平台交 `exe_facts` 回调：

- `native/common/include/nycdesk/platform/host_instance.hpp`：新增 `inline FinishHostInstanceAcquisition(...)`。
- win / linux 的 `AcquireHostInstance` 尾段各从 9 行缩成 1 行（各 −8 行）。

**踩到的坑（本轮最有价值的发现）**：第一版把它写进 `native/common/src/platform/host_instance_meta.cpp`，
MinGW 立刻链接失败：

```
undefined reference to `nycdesk::platform::SelfExecutablePath[abi:cxx11]()'
undefined reference to `nycdesk::platform::ProcessStartTime(int)'
undefined reference to `nycdesk::platform::HostInstanceProcessMatches(...)'
```

原因：common 归档此前**从不直接引用平台符号**（连 `CompleteHostInstanceAcquisition` 的存活判定
`is_live` 都是由平台层传进来的），所以只链 common、不带平台实现的 `nycdesk_tests.exe` 一直链得过。
把它放进归档就打破了这个方向。改成头内 `inline`（只在调用它的平台 TU 里实例化）之后依赖方向不变，
两个方向都实测过（失败 → 修好，见「验证」）。这条已经写进函数注释。

### 顺带：`native/win_media` LOC −52 的构成

| 文件 | code lines |
|---|---|
| `native/win_media/audio_encoder_mf.cpp` | 338 → 323（−15） |
| `native/win_media/tests/ffi_smoke_test.cpp` | 714 → 695（−19） |
| `native/win_media/ecdsa_verify.cpp` | 185 → 175（−10） |
| `native/win_media/host_instance_win.cpp` | 181 → 173（−8） |
| `native/win_media/device_identity.cpp` | 318 → 318（±0，`91` → `crypto::kP256SpkiBytes`） |

其中没说到的两处：

- **`audio_encoder_mf.cpp`**：`MakeAacInputType` 与 `MakeAacOutputType` 是同一段 MF 媒体类型骨架
  （主类型 / 子类型 / 声道 / 采样率 / 位深）抄两遍，只在码率、块对齐、AAC 载荷属性上分叉。抽出
  `MakeAudioBaseType(config, subtype, out)`，两个函数各自只留分叉部分。属性设置顺序、`FromHr` 错误
  映射、失败路径全部照旧（`*out` 现在在分叉前就赋值，但调用点 `audio_encoder_mf.cpp:225-232` 在
  `!IsOk(step)` 时直接丢弃 ComPtr，无泄漏、无行为差异）。
- **`ffi_smoke_test.cpp` −19**：Status → FFI 错误码的覆盖断言与 Linux 的 `ffi_linux_smoke.cpp` 逐条
  相同（各一份手抄），抽到 `tests/support/ffi_status_contract.hpp` 的 `CheckFfiStatusContract()`，
  两端各调一次（`ffi_linux_smoke.cpp` 104 → 89）。两端都要跑的理由保留在头注释里：MSVC `/W4` 默认不开
  C4061/C4062，「Status 加了值、ToFfi 没跟上」只在 Linux 构建里红。

## 验证

**MinGW（必跑项）**：`cmake --preset common-mingw-debug && cmake --build --preset common-mingw-debug`
全绿（`NYCDESK_WERROR=ON`，0 告警），随后
`ctest --preset common-mingw-debug -E local_input` → **87/87 passed, 0 failed**（124.34 s）。

**Go**：`go vet ./...` 干净；`go test ./... -count=1` 全 `ok`（含 `internal/upgradeapply` 15 条用例，
`go test -v` 逐条确认用例名真的出现，不是 `[no tests to run]` 的假绿）。

**Android**：`./gradlew :app:testDebugUnitTest --rerun-tasks` BUILD SUCCESSFUL，
`tests=1050 failures=0 errors=0 skipped=3`（与基线 1050/0/3 一致），从 `app/build/test-results/` 汇总。

**Flutter**：`flutter analyze` → `No issues found! (ran in 4.9s)`；`flutter test -j 1` →
`+722 ~2: All tests passed!`（722 通过 / 2 跳过，与基线 722/2 一致，串行、未并行跑）。

**门禁**：`python tools/ci/runall.py` **10/10 PASS**（dup / boundary / common_sync / contract / scancode /
secret / trustpin / authgate / metrics / rules_guard），`--selftest` **44/44**，
`python protocol/codegen/gen.py --check` → `codegen check: 12 file(s) up to date (schema_rev=25…)`。

**Linux（本轮改了 `host_instance_linux.cpp`）**：WSL Ubuntu 里
`g++ -std=c++17 -fsyntax-only -Wall -Wextra -Wpedantic -Werror -Inative/common/include -Inative/linux_media
native/linux_media/host_instance_linux.cpp` → 通过；`cmake --build --preset common-gcc-debug` 的
`libnycdesk_common.a` 全量编译通过（81/81）。**完整 Linux ctest 在本树跑不起来**：
`tests/support/stdout_capture.hpp:23` 直接 `#include <io.h>`（Windows 头），`nycdesk_tests` 目标在
Linux 上因此编不过——这与本轮改动无关（该文件没被碰过，且在 `main` 上同样失败），但仍要写清楚：
**Linux 只做到了"改过的 TU 语法通过 + common 全量编过"，没有跑到 Linux 用例。**

**反向验证（断言不是空话）**：
- 链接方向那条：第一版写进 common `.cpp` → `nycdesk_tests.exe` 链接失败（三个未定义平台符号，
  原文见上），改 inline 后链接通过。这条检查确实在检查东西。
- `CheckFfiStatusContract` 仍是逐条 `CHECK`，failures 会进 `test_support::Failures()`；MinGW 的
  `ffi_smoke_test.exe` 与 Linux 的 `ffi_linux_smoke` 都把"失败计数非 0 则返回非 0"当退出码，抽出去
  没有把断言变成无返回值的空调用。
- dup 面板：块 4（82）与块 10（67）从 top-10 消失，块 1（127）整块消失——而不是"数字掉了但块还在"。

## PR

按 CREW 与任务书：**未 push、未开 PR**，本地提交在 `chore/NYCD-181-dup-headroom`。

## Needs

1. **合并时刷 dup 基线**（`python tools/ci/dupcheck.py --update-baseline`）。本轮刻意没跑：基线归合并者。
2. **Linux 侧建议补一次完整 ctest**。本树 Linux `nycdesk_tests` 目标因为 `stdout_capture.hpp` 的
   `<io.h>` 编不过（与本轮无关），所以 `host_instance_linux.cpp` 只做到语法级验证。谁有干净的 Linux
   环境，值得跑一次 `ctest` 把这条补上（改动只是把 9 行搬进 inline helper，语义没动）。
3. 没做的事：`native/win_media` 余量现在 53 行，**下一批就能再用完**。真要长期解决，得动
   `native/win_media/tests/`（`session_recovery_test.cpp` 1168 行、`ffi_smoke_test.cpp` 695 行）里那些
   与产品头重复的夹具，或按架构评审给配额——不是靠再抽几行胶水。

## Cost

`deepseek/deepseek-v4.1-flash-ads`（no_charge），本轮约 1 小时 20 分、$0.00。

## Lesson

- **common 的 `.cpp` 不能直接引用平台符号。** 这个仓库的分层是"平台依赖 common、common 只依赖契约头"，
  连存活判定都是回调传进来的。把平台调用搬进 common 的实现文件会让"只链 common"的目标缺符号——
  编译期看不见，链接期才响。要共用这类收尾逻辑，写在头里 `inline`，让它在平台 TU 里实例化。
  这条不是理论：我第一版就是这么挂的，`nycdesk_tests.exe` 直接链接失败。
- **dup 面板的 top 块不都是"重复代码"。** 本批 10 块里，2 块是 Kotlin `import` 前导、2 块是 C++
  标准头前导、1 块是 Go 跨测试包（白盒 `package app` / 黑盒 `package app_test`）。这三类在物理上
  抽不动，硬抽的产物（公共 std 头、只为测试存在的包）比重复本身更贵。先按块判性质，再动手。
- **抽公共段的收益要按"契约是不是唯一"来算，不是按行数。** P-256 SPKI 前缀原本产品、单测、
  device_identity 三处各一份，抽成 `crypto/p256_spki.hpp` 后行数只少了 10 行，但"两边一起抄错时
  断言照样绿"这条病根断了。反过来，socket 那 6 行胶水就算抽掉 12 行，也只是把一个平台开关藏进模板。
