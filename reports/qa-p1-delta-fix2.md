# F-6 闭合确认与最终回归（qa-delta 第三轮 / 最后一道门）

- 执行者：qa-delta（独立复验）
- 日期：2026-11-23
- 前序报告：`reports/qa-p1-delta.md`、`reports/qa-p1-delta-fix.md`（均不覆盖）
- 本轮范围：仅 F-6 轻量闭环 + 全套回归复跑，未重做前两轮已闭合项。
- 方法修正说明：上一轮我在自有命名空间用 `OUT_DIR` 副本验证漂移门禁；本轮按 team-lead 要求改用**默认参数**（真实 `reports/evidence/gcad0-local/`），以下结果以本轮为准。该命令会重算并覆盖 `metrics.tsv`（生成物，经 team-lead 明确授权）。

## 最终总判定：PASS

**F-1 ~ F-6 全部闭合；本轮未发现新问题。**

| 项 | 前轮结论 | 本轮确认 |
|---|---|---|
| F-1 interop 仓库内临时目录 | PASS | 默认调用 6/6、EXIT=0（本轮复跑） |
| F-2 Linux 未验证声明 | PASS | 未改动，沿用上轮确认 |
| F-3 证据 README 两代区分等 | 曾 FAIL | 正确内容保留，未误删（本轮逐项核对） |
| F-4 证据等级说明 | PASS | 未改动，沿用上轮确认 |
| F-5 black_frame 可推导地板 | PASS | 未改动，源码仍为 `CHECK(lowest >= grid_floor)`（本轮复跑全量 ctest 绿） |
| F-6 README 手抄派生数字回归 | 曾 FAIL | **PASS（闭合）**：漂移正则零命中、默认参数门禁 EXIT=0 |

---

## 1. 真实 README 漂移正则零命中 — PASS

```
$ grep -nE '(非黑比|均值) [0-9]+\.[0-9]{3,}' reports/evidence/gcad0-local/README.md reports/stage-c-gcad0-local.md
GREP_RC=1        # 零命中
```
（含门禁同时检查的 `stage-c-gcad0-local.md`。）

## 2. 默认参数漂移门禁 EXIT=0，metrics.tsv 与现存 BMP 一致 — PASS

```
$ bash tools/hil/gcad0_metrics.sh
已生成 D:\MyProg\NYCDesk\reports\evidence\gcad0-local\metrics.tsv
name    resolution  non_black  mean_luma  stddev  bytes     sha256_16
gdi                 1920x1080  0.9994     244.54     33.65  8294454   d1e10e4761b8f5dc
wgc-display         1920x1080  0.9993     244.17     35.02  8294454   7c7d4fde7423ae30
wgc-window-chrome   1920x1032  0.9997     243.63     26.58  7925814   b40f377320350331
wgc-window-stimulus 240x180    0.9998     103.63     36.90  172854    1c63b4d879520ae4
wgc-window          240x180    0.9985     100.41     36.84  172854    ce848632d2ffa711
METRICS_RC=0
```
5 行数据与现存 5 张 BMP 一致，且与我第一轮独立只读复算（`ssim_compare.py --ref X --shot X`）的逐项结果一致：
```
gdi 0.9994/244.54/33.65 · wgc-display 0.9993/244.17/35.02 ·
wgc-window-chrome 0.9997/243.63/26.58 · wgc-window-stimulus 0.9998/103.63/36.90 ·
wgc-window 0.9985/100.41/36.84
```
重算前后 `metrics.tsv` **逐字节相同**：
```
before: 663c4f3d96c901df5d468294e3f0c9cc270cf66f92227aaf74923b8e6f41579c
after:  663c4f3d96c901df5d468294e3f0c9cc270cf66f92227aaf74923b8e6f41579c
```
说明此前磁盘上的 TSV 已与现存 BMP 同步，无隐藏漂移。

## 3. F-3 正确内容未被误删 — PASS

逐项核对 README：
- **两代证据区分**：`:8-12` 保留「11-23 13:09 解锁后重抓」「当前 gdi/wgc-display 是真桌面（派生指标见 metrics.tsv）」「probe-run/selftest/accept-prefix 仍是 11-22 锁屏态旧日志」「以 accept.log + 现存 BMP 为准」；
- **pattern_mismatch 236→0**：`:40` 保留 `accept.log` 的 `236/43200`（注明光标合成覆盖）与关光标后 `0/43200`；`:41` 保留 `wgc-window-stimulus.bmp` 的 `0/43200`；
- **两张新 BMP 清单**：`:41` `wgc-window-stimulus.bmp`、`:42` `wgc-window-chrome.bmp` 均在表内；
- **旧日志标注**：`:45` `probe-run.log`、`:47` `selftest.log` 均为 ⚠ 锁屏态旧日志；`:49` `accept-prefix.log` 仍标 ⚠ 修复前；
- **派生数字确已清除**：`:9/:38/:39/:42` 改为「派生指标见 `metrics.tsv`」，`:45` 改为「探针口径数字见该日志原文」。

没有发现误删：证据性质列、免责声明、G0 人工签收限制、DXGI 无图说明（`:57-62`）均完整。

## 4. 全套回归 — PASS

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
Total Test time (real) = 1.80 sec
CTEST_RC=0

$ bash tools/test/interop-codec.sh
check  register id=101 180 bytes fixpoint OK
PASS：6 条消息 Go→C++→Go 逐字节 fixpoint
PASS：Go ↔ C++ 协议互通成立（6 份 fixture）
INTEROP_RC=0
```

## 5. 写入与还原确认

- 本轮唯一新增文件：`reports/qa-p1-delta-fix2.md`。
- `tools/hil/gcad0_metrics.sh` 按默认参数重算并覆盖了生成物 `reports/evidence/gcad0-local/metrics.tsv`（内容逐字节未变）；未修改任何产品源码或原始证据（BMP / 日志 / README）。
- `runall.py` 按配置重写了生成物 `reports/stage-b-metrics.md`。
- F-5 变异源码早已还原：`tests/native/black_frame_test.cpp:536` 仍为 `CHECK(lowest >= grid_floor);`，SHA-256 `98784a6d7fcd0d0540b18dd6c7c0dd62772f587b6ddab3697cf08b3890f81b51`。
- `tools/ci/rules.toml` 仍为 `abs_max_tokens = 4000`（SHA-256 `3fbe72a1d1208e29e705b7ab9a123cddf801ecd9eedeeea08481266def90b6a7`）。
- 临时文件仅在 `build/qa-delta/`。

## 结论

最后一道门 **PASS**：F-1 ~ F-6 全部闭合，无新发现。项目可就本批变更向用户收口。
