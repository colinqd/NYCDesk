# NYCD-112（批次 1-c 质量护栏）本轮复跑证据

- 树：`ci/batch1c-quality-guards` @ `502593ef`（main `5b5b03cd` + 本线程 status_probe 之后的合并）。
- `runall.out`：`python tools/ci/runall.py` 全量 10 道输出（exit 0）。行内数字与 `DOC/STATUS.md` §1 门禁行逐字对应，status_probe 直接 grep 本文件。
- `selftest.out`：`python tools/ci/runall.py --selftest` → 44/44 DETECTED。
- 门禁行的 dup cap / 余量 / input_digest 同步出现在 `reports/stage-b-metrics.md`（metrics.py 每次重跑自动刷新）：
  cap 14998 / 余量 868，input_digest `5af9b43125b9`。
- 本次复跑对应的三个判据红（怎么让它红过）：
  1. rules_guard：`rules.toml` 的 `dup.abs_cap_ratio` 0.015 → 0.02（一个字符）→ runall FAIL，first=`dup.abs_cap_ratio`；`--update-lock --why` 后 PASS（提交 `46369b66` 的提交信息附两次输出）。
  2. dup 棘轮：把 `dup_baseline.json` 的 `dup_tokens` 14130 改成 18116（digest 不动）→ `runall --only dup,boundary` FAIL，`ratchet[drift] 基线 18116 -> 现在 14130（掉 22%）`；还原基线后 PASS（提交 `489136fa` 的提交信息附两次输出）。
  3. status_probe 首跑：`:28`/`:61` 的视口四项（0.9961 / 47 ms / 1.00 颗 IDR / 1:1 命中 8/8）全部「无证据」——全仓没有 bench 产物；本批将四项标 `未验证`，批次 4 补 bench 后回填。
- STATUS 收口记录（2026-12-03）：视口四项标未验证；`:31`/`:58`/`:41` 的「Linux 全目标 BLOCKED-EXTERNAL」矛盾按 2026-12-02 WSL2 实测口径统一；secret 731 → 733（实测）；门禁道数 9 → 10、selftest 38/38 → 44/44 全部散落处更新；`head_commit` 对齐 `5b5b03cd`。
