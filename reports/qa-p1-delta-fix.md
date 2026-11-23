# F-1~F-5 修复闭合复验与回归（qa-delta 第二轮）

- 执行者：qa-delta（独立复验，未参与修复）
- 日期：2026-11-23
- 前序报告：`reports/qa-p1-delta.md`（原报告不覆盖）
- 复验方式：静态核对 + 真实命令执行 + 反向变异；只读为主。唯一新增文件为本报告。
- F-5 反向变异临时改过 `tests/native/black_frame_test.cpp`，**已还原并重编回绿**，SHA-256 前后一致。

## 总览

| 项 | 结论 | 说明 |
|---|---|---|
| F-1 interop 临时目录 | **PASS（闭合）** | 默认调用无覆盖 6/6 fixpoint、exit 0；工作目录确在仓库内 |
| F-2 Linux 未验证声明 | **PASS（闭合）** | 报告第 110 行新增 Linux 行，含降级裁决与推迟 P2 |
| F-3 证据 README 重写 | **FAIL（未闭合）** | 要求项都做了，但重写引入新缺陷 F-6：手抄派生数字回归、自相矛盾、触发项目自带漂移门禁 exit 1 |
| F-4 证据等级说明 | **PASS（闭合）** | 措辞诚实，明确区分可复核/单一来源，未伪称有日志 |
| F-5 black_frame 地板 | **PASS（闭合）** | 四项子验证全过，含反向变异红绿翻转 |
| 统一回归 | **PASS** | runall 4 PASS；ctest 14/14；interop 6/6 |

**总体结论：FAIL。** 5 项中 4 项真正闭合，F-3 未闭合。新增 1 项发现（F-6，P2），由 F-3 的修复本身引入。

---

## F-1. interop 工作目录 — PASS

静态核对（`tools/test/interop-codec.sh:39-45`）：
```bash
# 工作目录必须在仓库内（build/ 下），不能用系统 %TEMP%：
mkdir -p "$ROOT/build"
WORK="$(mktemp -d "$ROOT/build/interop.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT
```
模板确为 `$ROOT/build/interop.XXXXXX`，保留随机后缀，退出时清理。

**不带任何 TMPDIR 覆盖的默认调用：**
```
$ bash tools/test/interop-codec.sh
== 1/3 Go 编码（fixture → <msgid><json>）
emit   hello / input_mouse_left / input_scan_code_left / lookup_reply / ping_reply / register （6 条）
== 2/3 C++ 解码并重编码
cpp    hello / input_mouse_left / input_scan_code_left / lookup_reply / ping_reply / register
PASS：C++ 侧解码并重编码 6 条消息
== 3/3 Go 校验（fixpoint 必须逐字节相等）
check  hello ... fixpoint OK
check  input_mouse_left ... fixpoint OK
check  input_scan_code_left ... fixpoint OK
check  lookup_reply ... fixpoint OK
check  ping_reply ... fixpoint OK
check  register ... fixpoint OK
PASS：6 条消息 Go→C++→Go 逐字节 fixpoint
PASS：Go ↔ C++ 协议互通成立（6 份 fixture）
EXIT=0
$ ls -d build/interop.*        # 运行后
(none left after trap)
```
上一轮的 `Permission denied` 假红消失。**F-1 闭合。**

---

## F-2. Linux 未验证声明 — PASS

```
$ grep -n -i 'linux' reports/stage-c-gcad0-realtime.md
110:| Linux 捕获 / 输入 / 传输路径 | **未验证**：按用户裁决，P1 G1 降级为 Win↔Win 全链路 + Android→Win 控制（无视频），Linux 整体推迟 P2；本机无 Linux 真机，不出结论 |
```
含「未验证」「G1 降级裁决」「推迟 P2」三要素。**F-2 闭合。**

---

## F-3. 证据 README 重写 — FAIL（引入 F-6）

要求项确实都做了：
- `:8-12` 区分「11-23 13:09 解锁后重抓 BMP」与「11-22 锁屏态旧日志」，并注明以 `accept.log` + 现存 BMP 为准；
- `:40-41` `pattern_mismatch=236/43200` 改正，并注明关光标后 `0/43200`；
- `:41-42` 文件清单补 `wgc-window-stimulus.bmp` / `wgc-window-chrome.bmp`；
- `:45,47` `probe-run.log` / `selftest.log` 标注为锁屏态旧日志。

但**核对每个数字后发现新问题**（详见 F-6）：README `:24` 声明「本文件刻意不写任何『非黑比 / 均值』数字」，`:38/39/42` 却又手抄了这些数字；其中 `:38` 均值 244.47、`:39` 均值 244.05 取自 `accept.log` 的探针口径，与 `metrics.tsv` 的 BMP 派生口径 244.54 / 244.17 不符。项目自带漂移门禁因此由绿转红。

**F-3 未闭合。**

---

## F-4. 证据等级说明 — PASS

`reports/stage-c-gcad0-realtime.md:53-62` 原文核对：
```
> **证据等级说明（QA qa-delta F-4）**：本节 2.1 / 2.2 的运行时动态值（frames / fps / timeouts /
> pattern_mismatch）是当时的终端实测，**仅记录于下方代码块，未单独落盘为日志文件**；证据目录里的
> `probe-run.log` / `selftest.log` 是 11-22 锁屏态旧日志，不代表本节数字。因此：
> - **可独立复核**：非黑比 / 均值 / 标准差——由对应 BMP 经 tools/hil/gcad0_metrics.sh 现算，
>   已记入 metrics.tsv（wgc-window-chrome.bmp → 0.9997/243.63/26.58；wgc-window-stimulus.bmp
>   → 0.9998/103.63/36.90），QA 已只读复算一致。
> - **单一来源、不可独立复核**：frames / fps / timeouts / pattern_mismatch（BMP 里不含这些）。
>   引用时应注明「见本报告代码块」，不得当作有落盘日志支撑的强证据。
> - 若要升级为强证据，需在后续会话重跑这两条命令并把 stdout 重定向到证据目录；
>   本次不补写，避免把未落盘的输出伪装成原始日志。
```
措辞诚实：明确「未落盘」「单一来源」「不补写」，且引用的两组派生数字与我上一轮只读复算结果一致。**F-4 闭合。**

---

## F-5. black_frame 地板 — PASS（含反向变异）

### (a) 无写死地板
```
$ grep -n '0\.025f' tests/native/black_frame_test.cpp
GREP_RC=1        # 零命中（注释里的 0.025 不带 f 后缀，仅作历史说明）
```

### (b) 重编后测试绿
```
$ cmake --build build/native -j 4
ninja: no work to do.          # 二进制 13:27 已含新源码（源码 13:26:53）
$ ctest --test-dir build/native -R '^black_frame$' --output-on-failure
1/1 Test #2: black_frame ... Passed  0.74 sec
100% tests passed, 0 tests failed out of 1
CTEST_RC=0
```

### (c) 910p 确实执行
```
$ ./build/native/nycdesk_tests.exe --filter=black_frame_thin_band_3pct
[ RUN      ] black_frame_thin_band_3pct_is_content_at_many_heights
  (底部 3% 白带 1920x1080: 32 行 ratio=0.0257 samples=24237 -> Content)
  (底部 3% 白带 2560x1440: 43 行 ratio=0.0312 samples=30887 -> Content)
  (底部 3% 白带 3840x2160: 65 行 ratio=0.0312 samples=46330 -> Content)
  (底部 3% 白带 640x480: 14 行 ratio=0.0282 samples=17954 -> Content)
  (底部 3% 白带 1280x720: 22 行 ratio=0.0278 samples=21546 -> Content)
  (底部 3% 白带 1618x910: 27 行 ratio=0.0214 samples=24586 -> Content)
  (3% 白带最低读数 0.0214，判据 0.02，余量 0.0014)
[       OK ] black_frame_thin_band_3pct_is_content_at_many_heights
用例 1 个，失败 0 个，断言失败 0 处
RC=0
```
与 team-lead 报告的 `ratio=0.0214 / Content` 一致，确认 910p 在 `cases[]` 内被执行（`:499-500`）。

### (d) 反向变异：写死 0.025 应变红
```
=== mutated assertion ===
536:  CHECK(lowest >= 0.025f);
=== rebuild mutated ===
[1/2] Building CXX object ...black_frame_test.cpp.obj
[2/2] Linking CXX executable nycdesk_tests.exe
=== mutated run ===
  (底部 3% 白带 1618x910: 27 行 ratio=0.0214 samples=24586 -> Content)
  (3% 白带最低读数 0.0214，判据 0.02，余量 0.0014)
  FAIL D:/MyProg/NYCDesk/tests/native/black_frame_test.cpp:536 CHECK 失败: lowest >= 0.025f
[  FAILED  ] black_frame_thin_band_3pct_is_content_at_many_heights（1 处断言失败）
用例 1 个，失败 1 个，断言失败 1 处
MUTATION_RC=1
=== restore rebuild ===
[1/2] Building CXX object ...black_frame_test.cpp.obj
[2/2] Linking CXX executable nycdesk_tests.exe
=== restored check ===
536:  CHECK(lowest >= grid_floor);
BASE=98784a6d7fcd0d0540b18dd6c7c0dd62772f587b6ddab3697cf08b3890f81b51
NOW=98784a6d7fcd0d0540b18dd6c7c0dd62772f587b6ddab3697cf08b3890f81b51
=== restored run ===
[       OK ] black_frame_thin_band_3pct_is_content_at_many_heights
用例 1 个，失败 0 个，断言失败 0 处
RESTORED_RC=0
```
红绿翻转证明新地板确实在守护契约，而非恰好样本都高于旧地板。源码已还原并重编回绿。**F-5 闭合。**

---

## 统一回归 — PASS

```
$ python tools/ci/runall.py
PASS dup ratio=0.021484 threshold=0.03 files=111 tokens=3307/153926 blocks=10
PASS boundary files=9 violations=0 platform_loc={'native/win_media': 1977, 'native/linux_media': 0, 'apps/android/android': 0}
PASS contract checks=18 files=11 schema_rev=2
PASS metrics reuse=0.8765 (min 0.6) dup=0.021484 platform_loc=2055 report=reports/stage-b-metrics.md
RUNALL_RC=0

$ ctest --test-dir build/native --output-on-failure
 1/14 types ... 14/14 all_suites —— 全部 Passed
100% tests passed, 0 tests failed out of 14
Total Test time (real) = 1.87 sec
CTEST_RC=0

$ bash tools/test/interop-codec.sh
PASS：6 条消息 Go→C++→Go 逐字节 fixpoint
PASS：Go ↔ C++ 协议互通成立（6 份 fixture）
INTEROP_RC=0
```
dup token 数由上一轮 153923 增至 153926（新增 910p case 与注释），`abs 3307/4000` 仍有 693 余量；`contract schema_rev=2`。

注：`runall.py` 的 metrics 门禁按其配置会重写 `reports/stage-b-metrics.md`（报告产物，属允许的报告写入范围）；未触碰任何产品源码或证据文件。

---

## 新发现

| ID | 级别 | 文件:行 | 描述 |
|---|---|---|---|
| F-6 | **P2** | `reports/evidence/gcad0-local/README.md:24,38,39,42`（漂移命中另含 `:9,11,45`） | F-3 重写把已被门禁禁止的手抄派生数字又写了回来。`:24` 自称「刻意不写任何非黑比/均值数字」，`:38/39/42` 却写了；其中 `:38` 均值 244.47、`:39` 均值 244.05 来自 `accept.log` 探针口径，与 `metrics.tsv` 的 BMP 派生口径 244.54 / 244.17 矛盾，违背 README 自己「派生指标唯一来源 metrics.tsv」的规则。用项目自带探测器实测：在自有命名空间以同一 README 运行 `bash tools/hil/gcad0_metrics.sh build/qa-delta/metrics-check` → **RC=1**，stderr 列出 6 处漂移命中。当前未导致 CI 红，因为 `tools/hil/gcad0_local_accept.sh:82` 用 `|| true` 吞掉了该退出码；但门禁本身已被破坏，任何直接运行该脚本的人都会看到 FAIL。建议：删掉 `:38/39/42` 的具体派生数字，仅保留指向 `metrics.tsv` 的引用；`pattern_mismatch=236/43200` 不是派生指标，可保留。 |

原始证据：
```
$ grep -nE '(非黑比|均值) [0-9]+\.[0-9]{3,}' reports/evidence/gcad0-local/README.md reports/stage-c-gcad0-local.md
README.md:9: ...（非黑比 0.9994 / 0.9993，见 accept.log、metrics.tsv）
README.md:11: ...（...非黑比 0.4386）...
README.md:38: ...（1920×1080，非黑比 0.9994 / 均值 244.47）
README.md:39: ...（1920×1080，非黑比 0.9993 / 均值 244.05）
README.md:42: ...（1920×1032，非黑比 0.9997 / 均值 243.63）
README.md:45: ...（...非黑比 0.4386）...
DRIFT_GREP_RC=0

$ bash tools/hil/gcad0_metrics.sh build/qa-delta/metrics-check
⚠ README.md 里出现了手抄的 BMP 派生指标（派生值只能引 metrics.tsv）：
（同上 6 行）
METRICS_SCRIPT_RC=1

$ grep -n 'gcad0_metrics' tools/hil/gcad0_local_accept.sh
82:"$BASH" "$REPO_ROOT/tools/hil/gcad0_metrics.sh" "$OUT_DIR" > /dev/null 2>&1 || true

$ cut -f1,4 reports/evidence/gcad0-local/metrics.tsv
gdi	244.54
wgc-display	244.17
wgc-window-chrome	243.63
```

---

## 结论与建议

F-1、F-2、F-4、F-5 **真正闭合**，其中 F-5 经反向变异证明契约生效；统一回归全绿。F-3 **未闭合**——要求的四项编辑都做了，但重写方式违反了证据目录的核心约定，并引入新缺陷 F-6（P2）。建议仅做最小修正（删掉 README 文件清单里的派生数字，保留指向 `metrics.tsv` 的引用与 `pattern_mismatch` 文字），然后只复跑 `tools/hil/gcad0_metrics.sh` 确认 RC=0 即可，无需再动代码与测试。

最终状态：产品源码未修改；F-5 变异源码已还原且 SHA-256 与基线一致（`98784a6d…81b51`），并已重编回绿；临时文件仅在 `build/qa-delta/`。
