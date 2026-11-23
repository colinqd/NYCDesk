# P1 变更后独立证伪式定向复验（qa-delta）

- 执行者：qa-delta（独立 QA，未参与前述实现/自验）
- 工作目录：`D:\MyProg\NYCDesk`（Git Bash `/d/MyProg/NYCDesk`）
- 日期：2026-11-23
- 方式：只读验证为主；唯一写入本文件。B 组变异测试临时改 `tools/ci/rules.toml` 后已还原并校验哈希。
- ⚠️ 环境说明：该目录**不是 Git 仓库**（`git status` 报 `fatal: not a git repository`），因此 B 组还原用 **SHA-256 前后比对 + 读取确认**代替 `git diff`。

## 总览

| 组 | 主题 | 结论 |
|---|---|---|
| A | schema_rev 2 / MouseButton.None 跨语言互通 | **PASS（带环境注记 F-1）** |
| B | dup 门禁双判据（abs_max_tokens）含变异测试 | **PASS** |
| C | P1-3 传输骨架 | **PASS** |
| D | 真机报告与证据一致性 | **FAIL（F-2 / F-3 / F-4）** |
| E | black_frame D-5/D-6 文档稳健性 | **FAIL（F-5）** |

**总体结论：FAIL。** 5 组中 3 组 PASS、2 组 FAIL。共 5 项发现：P1×1、P2×3、P3×1。

---

## A. schema_rev 2 / MouseButton.None 跨语言互通 — PASS（带注记）

### A1. 三处 schema_rev 一致

```
$ grep -rn 'schema_rev' protocol/schema/protocol.toml protocol/schema/errors.toml protocol/profiles.toml
protocol/schema/protocol.toml:22:schema_rev = "2"
protocol/schema/errors.toml:12:schema_rev = "2"
protocol/profiles.toml:16:schema_rev = "2"
```
PASS。

### A2. MouseButton 首成员为 None

```
$ grep -n -A 2 -B 2 'MouseButton =' protocol/schema/protocol.toml
MouseButton = ["None", "Left", "Right", "Middle", "X1", "X2"]
```
PASS。

### A3. gen.py --check 无漂移

```
$ python protocol/codegen/gen.py --check
codegen check: 12 file(s) up to date (schema_rev=2, messages=22, errors=13)
EXIT=0
```
PASS。输出明确是 `schema_rev=2`，非旧缓存。

### A4. Go 生成器对零值枚举生成 MarshalJSON

`protocol/codegen/emit_go.py:201-205` 生成：
```go
func (v MouseButton) MarshalJSON() ([]byte, error) {
    if v == "" {
        v = MouseButtonNone
    }
    return json.Marshal(string(v))
}
```
实际生成物 `server/signaling/internal/protocol/enums_gen.go:319-320, 338-339, 356-362`：
```go
MouseButtonNone MouseButton = "None"
var MouseButtonValues = [...]MouseButton{MouseButtonNone, MouseButtonLeft, ...}
func (v MouseButton) MarshalJSON() ([]byte, error) { if v == "" { v = MouseButtonNone }; return json.Marshal(string(v)) }
```
零值写出首个声明成员 `None` 而非 `""`。PASS。

### A5. fixture 内容

```
$ cat tests/contract/fixtures/input_mouse_left.json
{"kind":"MouseButton","seq":43,"button":"Left","down":true,"display_id":1}
$ cat tests/contract/fixtures/input_scan_code_left.json
{"kind":"Key","seq":42,"scan_code":331,"modifiers":2,"down":true,"display_id":1}
```
源码 fixture 的 Key 事件未显式写 `button`，但**线规上走 `button:"None"`**（由 Go 零值 MarshalJSON 补出），见 A6 实测 wire。PASS。

### A6. interop-codec.sh — 默认调用 FAIL，仓库内 TMPDIR 下 6/6 PASS

默认调用（**原始输出，失败**）：
```
$ bash tools/test/interop-codec.sh
== 1/3 Go 编码（fixture → <msgid><json>）
emit   hello                  id=1   113 bytes
emit   input_mouse_left       id=6   138 bytes
emit   input_scan_code_left   id=6   132 bytes
emit   lookup_reply           id=109 214 bytes
emit   ping_reply             id=112 86 bytes
emit   register               id=101 180 bytes

== 2/3 C++ 解码并重编码
FAIL 写 C:\Users\DHL\AppData\Local\Temp/tmp.EedONVIfP7/b\hello.bin 失败
FAIL 写 C:\Users\DHL\AppData\Local\Temp/tmp.EedONVIfP7/b\input_mouse_left.bin 失败
...（6 条全同）
FAIL：6 条消息 C++ 侧失败
FAIL：C++ 侧解码/编码失败（互通已损坏）
[safe-delete][SAFE_DELETE_INVALID_PATH] embedded drive prefix is not allowed
```
隔离诊断：C++ 工具在 `%TEMP%` 下创建目录直接报 `Permission denied`（尽管 ACL 显示 `DHL:(OI)(CI)(F)`，属当前执行环境的原生进程写入限制），而 shell/Go 可写。同一二进制、同一 fixture 改到仓库内目录即全绿。

**仓库内 TMPDIR 重跑（PASS）：**
```
$ TMPDIR=/d/MyProg/NYCDesk/build/qa-delta/tmp bash tools/test/interop-codec.sh
== 1/3 Go 编码...
emit   hello / input_mouse_left / input_scan_code_left / lookup_reply / ping_reply / register  （6 条）
== 2/3 C++ 解码并重编码
cpp    hello                  id=1   113 -> 113 bytes
cpp    input_mouse_left       id=6   138 -> 138 bytes
cpp    input_scan_code_left   id=6   132 -> 132 bytes
cpp    lookup_reply           id=109 214 -> 214 bytes
cpp    ping_reply             id=112 86 -> 86 bytes
cpp    register               id=101 180 -> 180 bytes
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
```

### A7. 是否用了 schema_rev 2 的新 fixture（反缓存证据）

脚本 `tools/test/interop-codec.sh:39` 每次 `mktemp -d` 新建工作目录，Go emit 直读 `$FIXTURES` 实时文件，不存在复用旧结果的路径。实测解出的 wire：
```
$ for f in build/qa-delta/interop/a/*.bin; do tail -c +3 "$f"; done
{"kind":"MouseButton","seq":43,...,"button":"Left",...}
{"kind":"Key","seq":42,...,"button":"None","scan_code":331,...}
```
C++ 重编码后的 `b/` 逐字节一致。**确证是 schema_rev 2 行为，非缓存。** 见发现 F-1。

---

## B. dup 门禁双判据 — PASS

### B1. 配置与实现

```
$ grep -n 'abs_max_tokens' tools/ci/rules.toml
12:abs_max_tokens = 4000
```
`tools/ci/dupcheck.py:299-310, 327-331` 同时判定 ratio 与绝对上限：
```python
abs_max = int(config.get("abs_max_tokens", 0))
abs_ok = abs_max == 0 or report.dup_tokens <= abs_max
passed = report.ratio <= threshold and abs_ok
```

### B2. 正常态

```
$ python tools/ci/dupcheck.py
PASS dup ratio=2.1485% (dup 3307/153923 tokens, 111 files, threshold 3.00%, abs 3307/4000 headroom=693)
EXIT=0
```
输出含要求的 `abs .../4000 headroom=...`。PASS。

### B3. 变异测试（临时 `abs_max_tokens = 1`）

```
=== mutated line ===
12:abs_max_tokens = 1
=== mutation run ===
FAIL dup ratio=2.1485% (dup 3307/153923 tokens, 111 files, threshold 3.00%, abs 3307/1 headroom=-3306)
...（重复块列表略）
MUTATION_EXIT=1
=== restored check ===
12:abs_max_tokens = 4000
BASE=3fbe72a1d1208e29e705b7ab9a123cddf801ecd9eedeeea08481266def90b6a7
NOW=3fbe72a1d1208e29e705b7ab9a123cddf801ecd9eedeeea08481266def90b6a7
=== post-restore dupcheck ===
PASS dup ratio=2.1485% (dup 3307/153923 tokens, 111 files, threshold 3.00%, abs 3307/4000 headroom=693)
POST_EXIT=0
```
变异确实令门禁 FAIL（exit 1），且 ratio 本身仍在阈值内 —— 证明绝对上限是**独立生效**的第二判据而非摆设。还原后 SHA-256 与基线完全一致，仓库未留在变异态。PASS。

---

## C. P1-3 传输骨架 — PASS

### C1. 先确认测试注册数（陷阱检查）

```
$ ctest --test-dir build/native -N
Test project D:/MyProg/NYCDesk/build/native
  Test  #1: types          Test  #2: black_frame   Test  #3: capture_ladder
  Test  #4: display_map    Test  #5: frame_assembler  Test  #6: session_state
  Test  #7: profile_config Test  #8: protocol_header  Test  #9: json
  Test #10: protocol_codec Test #11: scancode       Test #12: framing
  Test #13: channel        Test #14: all_suites
Total Tests: 14
```
已恢复为 14 套件，无需重新 configure。PASS。

### C2. framing / channel

```
$ ctest --test-dir build/native -R 'framing|channel' --output-on-failure
1/2 Test #12: framing ...... Passed  0.03 sec
2/2 Test #13: channel ...... Passed  0.02 sec
100% tests passed, 0 tests failed out of 2
RC_SUB=0
```
PASS。

### C3. 全量 14 套

```
$ ctest --test-dir build/native --output-on-failure
 1/14 types ... 2/14 black_frame ... 3/14 capture_ladder ... 4/14 display_map
 5/14 frame_assembler ... 6/14 session_state ... 7/14 profile_config
 8/14 protocol_header ... 9/14 json ... 10/14 protocol_codec ... 11/14 scancode
12/14 framing ... 13/14 channel ... 14/14 all_suites  — 全部 Passed
100% tests passed, 0 tests failed out of 14
Total Test time (real) = 1.83 sec
RC_ALL=0
```
PASS。

### C4. smoke-transport 1000

```
$ bash tools/test/smoke-transport.sh 1000
== 反证 1/2：超上限消息必须被本地拒收
{"oversize":"rejected","limit":1048576,"probe":1048577}

== 主路径：1000 条消息零丢失零乱序
{"client":"done","sent":1000,"received":1000,"ordered":true,"rtt_us":{"p50":1108,"p95":1433,"max":1517},"reconnects":0,"timeouts":0}
port=53776
{"host":"done","handled":1000,"received":1000,"sent":1000,"reconnects":0}

PASS：1000 条消息经 host 解码→编码回声，client 全部按序收回
EXIT=0
stderr: [safe-delete][SAFE_DELETE_INVALID_PATH] embedded drive prefix is not allowed （×2，工具层清理提示，非产品失败）
```
1000/1000 零丢失零乱序、反证命中、host exit 0。PASS。

---

## D. 真机报告与证据一致性 — FAIL

### D1. 报告核心数字 vs 原始日志/TSV（这部分全部一致）

| 报告引用 | `accept.log` / `metrics.tsv` | 判定 |
|---|---|---|
| wgc-display 30 / 48.44 / 0.9993 | accept.log:3 同值 | ✓ |
| gdi 30 / 70.71 / 0.9994 | accept.log:7 同值 | ✓ |
| wgc-window 30 / 39.32 / 0.9980 | accept.log:9 同值 | ✓ |
| DXGI `fail_hr=0x887A0004`, 0 帧, 无 BMP | accept.log:5 `fail_stage=DuplicateOutput`, `bmp=""` | ✓ |
| selftest `failures=0` | accept.log:20 同值 | ✓ |
| `pattern_mismatch=236/43200` | accept.log:9 同值（236/43200=0.55%） | ✓ |
| 独立全画面 0.9993/244.17、0.9994/244.54、0.9985/100.41、Chrome 0.9997/243.63/26.58 | metrics.tsv 逐行同值 | ✓ |

我进一步**只读复算**了 5 张 BMP（`ssim_compare.py --ref X --shot X`，不写任何文件），与 `metrics.tsv` 完全一致：
```
gdi                1920x1080  非黑比 0.9994  均值 244.54  标准差 33.65
wgc-display        1920x1080  非黑比 0.9993  均值 244.17  标准差 35.02
wgc-window-chrome  1920x1032  非黑比 0.9997  均值 243.63  标准差 26.58
wgc-window-stimulus 240x180   非黑比 0.9998  均值 103.63  标准差 36.90
wgc-window         240x180    非黑比 0.9985  均值 100.41  标准差 36.84
```
**报告正文没有手抄数字与证据源矛盾。** 报告也明确写了「不能替代验收机上的 G-CAD-0 结论」（第 100 行）、DXGI 定性为「本机拓扑限制（虚拟显示适配器 + Optimus）」而非代码缺陷（第 40-42 行）。

### D2. 失败的声明项

1. **「Linux 未验证」未写明**。`grep -i 'linux' reports/stage-c-gcad0-realtime.md` 无任何命中；报告第 88-100 行的判定表只列了 G0、窗口可见性、DXGI、输入映射、SolidWorks、长稳、干净验收机，**没有 Linux 行**。见 F-2。
2. **证据目录 README 与当前证据直接矛盾**（见 F-3），且报告 §2.1/§2.2 的补充数字无落盘原始日志（见 F-4）。

---

## E. black_frame D-5/D-6 文档稳健性 — FAIL

### E1. 文档要求（PASS）

`native/common/include/nycdesk/common/black_frame.hpp`：
- `:79-90` 3% 白带 sweep 表，`:88` 明确「上表必须由 `python tools/hil/black_frame_sweep.py` 现算，禁止手抄」；
- `:70-75` 误差模型推导，`:74` `读数落在 [ratio/2, 1.5 * ratio]`；
- `:84,87` 3% 为可靠检测下界（0/2201 判黑、最低 0.0213@910p）；
- `:67,75,122` 2% 只是判据阈值（`min_non_black_ratio{0.02f}`）。

全部满足 D-5/D-6 的文档要求。

### E2. sweep 脚本抽查（PASS）

```
$ python tools/hil/black_frame_sweep.py
横扫 h=200..2400（16:9），base_budget=32768，threshold=0.02，step=7/11
占比    判黑档数/总数   最低读数   出现高度
 2.0%    1656/2201    0.0138    870p
 2.2%    1100/2201    0.0150    931p
 2.5%     535/2201    0.0170    1053p
 3.0%       0/2201    0.0213    910p
 3.5%       0/2201    0.0257    1188p
 4.0%       0/2201    0.0325    984p
EXIT=0
```
3.0% 档 `0/2201 / 0.0213 / 910p`，与文档表逐字符一致。脚本可运行、数字可再生。PASS。

### E3. 测试地板（FAIL — F-5）

`tests/native/black_frame_test.cpp:520-521` 已加入可推导地板：
```cpp
const float grid_floor = 0.03f - 0.5f * 0.02f;  // = 0.02
CHECK(ratio >= grid_floor);
```
但**同一个用例的末尾 `:530` 仍残留硬编码地板**：
```cpp
CHECK(lowest >= 0.025f);
```
这与该文件 `:487-490` 自己的说明「断言的是可推导下界、**不是**写死 0.025；写死 0.025 又会被 910p 的 0.0213 打破（QA D-6）」**直接自相矛盾**。

当前 `cases[]`（`:497`）不含 910p，所以测试仍绿（`ctest -R '^black_frame$'` Passed）。但文档宣称 3% 在 2201 档全部判 Content，测试若按契约补入 910p 就会红：
```
$ python tools/hil/black_frame_sweep.py --h-min 910 --h-max 910
 3.0%       0/1      0.0213    910p     # 0.0213 < 0.025 → CHECK(lowest >= 0.025f) 必失败
```
即 D-6 只改了逐案地板、漏改汇总地板，契约未被真正钉住。FAIL。

---

## 发现清单

| ID | 级别 | 文件:行 | 描述 |
|---|---|---|---|
| F-5 | **P1** | `tests/native/black_frame_test.cpp:530` | D-6 未改净：逐案地板已可推导（`:520`），但汇总处仍 `CHECK(lowest >= 0.025f)`。与 `:487-490` 注释自相矛盾；补入文档承诺的 910p 档（读数 0.0213）即红。建议改为 `CHECK(lowest >= 0.03f - 0.5f * 0.02f)` 并删除硬编码，同时把 910p 加入 `cases[]` 使契约真正生效。 |
| F-1 | P2 | `tools/test/interop-codec.sh:39` | 裸 `mktemp -d` 在本环境（Git Bash/Windows）产出 `%TEMP%` 路径，原生 C++ 二进制写入报 `Permission denied`，默认调用 `bash tools/test/interop-codec.sh` **exit 1**。仓库内 `TMPDIR` 下 6/6 全绿，协议本身无缺陷。建议脚本把工作目录固定在仓库内（如 `build/interop/`）或显式规范化为原生路径，避免门禁在 CI/沙箱上假红。 |
| F-2 | P2 | `reports/stage-c-gcad0-realtime.md:88-100` | 未提供要求的「Linux 未验证」声明；全文 `grep -i linux` 零命中，判定表无 Linux 行。 |
| F-3 | P2 | `reports/evidence/gcad0-local/README.md:5-8,35,41-44` | 证据说明已过时且自相矛盾：仍写「采集时处于锁屏状态 / 两张 BMP 是锁屏界面」，但当前 BMP 为 2026-11-23 13:09 解锁后重抓、`accept.log` 显示真桌面；README:35 写 `pattern_mismatch=0/43200`，与当前 `accept.log:9` 的 `236/43200` 直接冲突。文件清单也缺 `wgc-window-chrome.bmp` / `wgc-window-stimulus.bmp`。 |
| F-4 | P3 | `reports/stage-c-gcad0-realtime.md:56-57,67-69` | §2.1/§2.2 的 Chrome 14/30、1.73fps、0.9999 与关光标后 30.32/27.35fps、`pattern_mismatch=0` 只出现在报告自带代码块，证据目录无对应落盘日志（现有 `probe-run.log`/`selftest.log` 均为 11-22 锁屏态旧日志）。无法从证据文件独立复核，建议补存原始输出。 |

## 总体结论

**FAIL。** A/B/C 三组由真实命令证明成立（A 的默认调用受 F-1 环境限制，仓库内环境下 6/6 fixpoint 及 schema_rev 2 wire 均已确证）；B 的绝对上限经变异测试证明独立生效且已安全还原；C 的 14 套件、1000 条零丢失零乱序与反证均复现成功。D 组报告正文数字全部与证据一致，但缺 Linux 未验证声明且证据 README 过期；E 组文档与 sweep 脚本完全对得上，唯独测试汇总断言残留硬编码 0.025（F-5，P1），使 D-6 契约未被真正固定。

建议优先修 F-5，再补 F-2/F-3 文档一致性；F-1 视 CI 运行环境决定是否修脚本；F-4 补证据即可。

---

### 附：本次运行的只读性确认

- 产品源码未改；`tools/ci/rules.toml` 仅在 B3 中临时变异并立即还原，SHA-256 前后一致（`3fbe72a1d1208e29e705b7ab9a123cddf801ecd9eedeeea08481266def90b6a7`），还原后门禁复跑 PASS。
- 临时文件仅在 `build/qa-delta/` 自有命名空间；未删除任何他人文件。
- 唯一新增文件为本报告 `reports/qa-p1-delta.md`。
