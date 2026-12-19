# NYCD-305：`tools/ci` 六份文件遍历收成一份 + WSL 口径修正

## 结论

两件事，一个 PR（colinqd/NYCDesk#95）。

1. **R-18 主体**：`tools/ci` 里「按 suffixes + exclude_globs 收集源文件」这件事曾在六道门禁里各写一遍，
   现在收进 `tools/ci/gatelib.py` 的 `iter_files` / `collect_sources`。六处调用点全部改成调用公共段，
   **门禁输出逐字节不变**（同一棵树上新旧脚本对比，见「验证」）。
2. **PR #93 人审 low 的处置**：`tools/ci/affected.json` 原来那句「WSL 里用同一条 `common-gcc-debug` 预设复现」
   不成立。按处置回帖的候选②新增 `common-gcc-debug-wsl` 预设（只差 `binaryDir`），并把 note 与
   `docs/ci.md` 改成**实测量出来**的口径。

## 根因（为什么会有六份）

六道门禁是分批长出来的，每加一道就照着上一道抄一遍「walk 目录 → 过滤后缀 → 套排除表」：

| 文件 | 重复段（改前，`65c1fdd8d`） |
|---|---|
| `tools/ci/secret_leak_check.py:167` | `collect_files`（+ `:163 _excluded`） |
| `tools/ci/trust_pin_check.py:171` | `_collect` |
| `tools/ci/auth_gate.py:135` | `_collect` |
| `tools/ci/dupcheck.py:200` | `collect_sources`（+ `:193 _is_excluded`） |
| `tools/ci/metrics.py:66` | `dir_stat` 里的 `sorted(base.rglob("*"))` 循环 |
| `tools/ci/boundary_check.py:364` | `scan` 里的同一循环 |

后果不是"代码多了几行"，而是**排除表语义开始分叉**：secret / dup 按「相对路径**或文件名**」匹配
（它们的表里有 `**/README*`、`**/.gitkeep` 这类按名字写的条目），trustpin / authgate / boundary 只按
相对路径匹配。同一个 glob 写进不同的节，收进来的文件集不一样 —— 这种差异不报错，只会在某天门禁"没扫到"
的时候才现形。

## 修法

公共段（`tools/ci/gatelib.py`）：

- `iter_files(root, roots, ...)`：后缀白名单、`include_globs`、路径级 `skip` 判据、排除表（`match_basename`
  决定是否同时按文件名匹配）、`skip_names`、以及两种排序口径；
- `collect_sources(root, rules, section, ...)`：读 `rules.toml` 的那一层，`defaults` 承接原先散在各脚本里的
  `DEFAULT_SUFFIXES` / `DEFAULT_SCAN_ROOTS` 兜底常量。

**既有语义差异被参数化了，没有"顺手统一"**：

1. `match_basename`：见上。统一成任一种都会静默改变某道门禁收的文件集。
2. `order="path" | "roots"`：secret 的违规按 `scan_roots` 的书写顺序（`["native","apps","server",...]`）逐文件
   报出；改成全局排序会让它的 `--json` 里 `violations` 次序变化。默认 `path` 按相对路径全局排序 + 按相对路径
   去重，是 dup / trustpin / authgate / metrics / boundary 原来的口径。
3. `suffixes=None` 与 `suffixes=()`：前者是「不按后缀过滤」（只有 metrics 用），后者是**一个都不收** ——
   各门禁原来是 `suffix.lower() not in ()` 恒真，所以 `rules.toml` 某节漏写 `source_suffixes` 时收零个文件，
   而不是悄悄扫全仓。这两件事在公共层里是分开的两个值，不是一个"更宽松"的默认。
4. `allow_file_roots`：`scan_roots` 的某一项本身是文件时收不收。secret / dup 原来是「只走目录，单文件条目
   直接跳过」，trustpin / authgate 是「文件就收它」—— 两种都保留，默认 False。

**排序口径的如实表述**：旧实现排的是 `Path` 对象（Windows 上大小写不敏感的分段比较，平台相关）；公共层统一成
**相对路径的 posix 字符串序**。真实树上两种序给出同一个文件序列（六道门禁 `--json` 逐字节相同），差别只在
"同前缀路径对"的次序，那属于旧实现的平台偶然性。这里说的是「实树逐字节相同 + 次序跨平台确定」，不是
「任何输入都逐字节相同」。

各门禁只剩自己的特有点：dup 并 `tooling_suffixes`、trustpin 并 `ALWAYS_EXCLUDE` 与开发专用名单、authgate 的
`include_globs`（`.md`/`.ps1`/`.sh` 按路径点名收）、metrics 的嵌套共享目录与文档后缀、boundary 的共享层剔除。

## WSL 那条（#93 人审 low）

**机制**：WSL 里仓库挂在 `/mnt/c`、`/mnt/d` 这类 DrvFs 上，而 DrvFs 不上报 POSIX 权限位。
`common-gcc-debug` 的 `binaryDir` 在仓库内（`build/ci/common-gcc-debug`），于是
`tests/native/media_bmp_test.cpp` 的「不可读文件必须报 `AccessDenied`」造不出 `EACCES`，`all_suites` 连带红。

**实测（87/89，人审 NYCD-308 复核过 8 次）**：

```
/mnt/c、/mnt/d 检出 + common-gcc-debug（DrvFs，binaryDir 在仓库内）
  media_bmp .......***Failed  media_bmp_unreadable_file_is_not_not_found（status == AccessDenied 实际 0）
  all_suites ......***Failed  （连带）
  98% tests passed, 2 tests failed out of 89      → 87/89   （人审 8/8 次同结果）

同一树 + common-gcc-debug-wsl（binaryDir=/tmp）
  100% tests passed, 0 tests failed out of 89      → 89/89
```

> **`pin_store` 不是固定假红**：本线程第一次跑（DrvFs）时 `pin_store_replacement_is_invisible_to_readers`
> 也红过（`替换期间读取返回 IoError`，6 次），但人审用同一份二进制在 `/mnt/c` 五次 + `/mnt/d` 三次**全绿**。
> 那是**压测竞态**（读写抢同一文件，DrvFs 上偶发），不能写成固定失败 —— 按 87/89 报。
> 上一版 note 写的 86/89 与「pin_store 固定红」是拿单次结果外推，已被复核推翻，两处文字都改了。

远端 runner 的检出在本地盘上，不受影响；这条差异纯粹是**本地镜像口径**。修法按处置回帖的候选②：新增预设
`common-gcc-debug-wsl`（`native/CMakePresets.json`，`inherits: common-gcc-debug`，只覆盖
`binaryDir: /tmp/nycdesk-common-gcc-debug`，configure/build/test 各一条）。断言一条没动 —— 它们测的是真实的
`EACCES` 与替换语义，在 ext4 上是对的。

**note 只写能兑现的话**：`ci_local.sh --wsl` 跑的是与 CI 逐字的命令（`steps.json` 的 argv 不许按平台改写，
`--verify-workflow` 会红），所以 DrvFs 检出下它照样会看到 `media_bmp` 与 `all_suites` 两条红。affected.json 的 note 与 `docs/ci.md` 都
把这一句写明了，避免留下第二条"永远绿不了、也没人验"的假验收。

## 人审（NYCD-308）三条 low 的处置

1. **authgate / trustpin 的排序语义**：不回退旧排序（旧的排 `Path` 对象，Windows 上大小写不敏感分段序，
   本身就是平台坑）。改为**修正声明**：gatelib 与调用处注释、本报告与 PR 正文都写明"实树逐字节相同、
   同前缀路径对的次序按 posix 字符串序、跨平台确定"——把"不改 `--json`"的标准从「任何输入都逐字节」
   收窄到能兑现的表述。
2. **两处被顺手统一的语义**：恢复旧行为。
   - `suffixes` 空集合 = **一个都不收**（旧版 `not in ()` 恒真）；"不按后缀过滤"单独用 `None` 表示，
     只有 metrics 用。
   - secret / dup 单文件 `scan_root` 仍然是**跳过**（`allow_file_roots` 默认 False），trustpin / authgate 收它。
   理由是这条重构自己立的原则：只抽遍历、不顺手统一语义；这两处在 `rules.toml` 一改就会暴露。
3. **注释与 `rules.toml` 矛盾**：`[authgate].source_suffixes` 本来就含 `.md/.ps1/.sh`（不是靠
   `include_globs` 点名收的），`auth_gate.py` 与 `gatelib.py` 的注释按实况改了；`include_globs` 保留成
   "将来把这三个后缀移出后缀表时的兜底"。

**边界输入的探针（证明"语义没搬家"，不只是"这棵树没变"）**：`/tmp/r18/probe.py` 造三种边界输入，
分别用 65c1fdd8d 版与当前版的模块跑：

```
secret-file-root:          old=[src/a.cpp]                  new=[src/a.cpp]                  SAME
dup-file-root:             old=[src/a.cpp]                  new=[src/a.cpp]                  SAME
trustpin-file-root:        old=[single.cpp,src/a.cpp]       new=[single.cpp,src/a.cpp]       SAME
authgate-file-root:        old=[single.cpp,src/a.cpp]       new=[single.cpp,src/a.cpp]       SAME
secret-empty-suffixes:     old=[<none>]                     new=[<none>]                     SAME
trustpin-empty-suffixes:   old=[<none>]                     new=[<none>]                     SAME
authgate-empty-suffixes:   old=[<none>]                     new=[<none>]                     SAME
boundary-empty-suffixes:   old=[files=0]                    new=[files=0]                    SAME
dup-tooling:               old=[src/a.cpp,src/b.kt]         new=[src/a.cpp,src/b.kt]         SAME
```

这个探针是**有判别力**的：拿它去跑"第一版"（把空集合当"不过滤"、文件 root 一律收），其中 5 条立刻 DIFF。
也就是说上面这九个 SAME 不是"两边都空所以相等"。

## 验证

**等价证据**：把 65c1fdd8d 版 `tools/ci` 解到 `/tmp/r18/old`，新旧脚本都用 `--root` 指向同一棵工作区：

```
secret_leak_check SAME   trust_pin_check SAME   auth_gate SAME
metrics SAME             dupcheck SAME          boundary_check SAME
secret / trustpin / authgate 的 --selftest --json 也 SAME
```

> 口径：这是"实树逐字节相同"。次序的跨平台确定性见上节的排序口径说明。

**门禁（本机 Windows）**：`python tools/ci/runall.py` → **11/11 PASS**：

```
PASS dup ratio=0.014527 files=1287 tokens=26272/1808497 cap=27127(ratio) headroom=855 blocks=10
        input_digest a06b8e898c7f25dee2fbae4b8bfd66d353df55ffe69e11868fe009221d3b80fb
PASS boundary files=227 violations=0 platform_loc={'native/win_media': 15935, 'native/linux_media': 7990, 'apps/android/app/src/main': 17961}
PASS common_sync common=91 win=92 excluded=4 missing=0 stale=0
PASS contract checks=31 files=83 schema_rev=31
PASS semantic pairs=44 drifts=0
PASS scancode 102 条共用期望 × dart 101 / vk 90 / evdev 91 / kotlin 21 常量 + 97 字符
PASS secret files=1394 leaks=0
PASS trustpin files=769 violations=0
PASS authgate files=1541 declarations=44 allowlisted=44 unlisted=0 stale=0 evidence=16/16
PASS metrics reuse=0.7242 (min 0.6) dup=0.014527 platform_loc=41886
PASS rules_guard files=6 keys=117 changed=0 added=0 removed=0
```

`python tools/ci/runall.py --selftest` → **67/67 DETECTED -> OK**。

> 口径：CREW 里写的「8/8」「selftest 36/36」已落后于仓库，本树实际是 11 道门禁 / 67 条 selftest。按实际数报，
> 没有改阈值、没有删断言。

其他：

- `python -m ruff check tools/ci` → `All checks passed!`
- `python tools/ci/ci_step.py --verify-workflow .github/workflows/ci.yml` → `workflow OK: 10 jobs, 26 steps`
- `python tools/ci/docs_drift.py docs/ci.md` → `0 drift(s)`
- `native/CMakePresets.json`：Windows 上 `cmake --list-presets` 正常（新预设被 `hostSystemName=Linux` 条件隐藏），
  `cmake --preset common-mingw-debug` 配置通过
- 远端 CI：最终 head `100c2b03` **19 个 check 全绿**（含 9 个必需，`native-common-linux` 在内）；`8dd480c4`、`6080a5f4` 也是 19/19。
  `faf9f3440`（纯 Python + 报告）上 `native-common-linux` 红过一次，失败点是 **`relay_pair_budget`**：
  `relay_prelude=failed reason=auth_timeout`、`relay_wait ms=7008 … budget_ms=7000 outcome=pair_timeout`
  （GitHub check-run 注释）。那是 7 秒预算的时序用例，同一份 C++ 在前两个 head 与本地两份树（DrvFs 11.02s、
  ext4 11.00s）都过；本线程在 ext4 上按车道原样重跑（`ci_step.py --platform linux --job native-common-linux`）
  是 `SUMMARY pass=3 fail=0`、`89/89`、117.59s。最终 head `100c2b03` 上这条车道直接绿，反证是抖动；
  没有为它改断言或放宽预算。

## 边界

- 只改 `tools/ci/*.py`、`tools/ci/affected.json`、`native/CMakePresets.json`、`docs/ci.md`；没动 `rules.toml`、
  没改任何阈值或断言。
- `metrics.py` 每次运行都会重写 `reports/stage-b-metrics.md`（HEAD 里那份已落后于当前树），本 PR 把它还原成
  HEAD 版本，避免混进与本次重构无关的数字刷新。
- 构建目录（`build/ci/common-gcc-debug`、`build/ci/common-mingw-debug`）与 WSL `/tmp` 下的两份已删除。

三问：必须=是（六份遍历已让排除表语义分叉）；客户需要=是（门禁是放行依据，口径分叉会静默漏扫）；
缺了达不到要求=是（R-18 的验收判据就是「一份遍历 + 输出不变」）。删掉的是六个函数体与三处 `fnmatch` 导入，
没有删任何判据。
