# COL-252（续）：`native-mingw` ctest 重试止血 + 重试必须可见

分支 `ci/col-252-ctest-retry`（基于 `release/0.5.11`）。

## Outcome

1. `steps.json` 的 `mingw.ctest` 加 `--repeat until-pass:2`（只这一条车道；`msvc.ctest` 没加，理由见下）。
2. **重试留痕**：`ci_step.py` 新增 `_ctest_retries()`，任何一次「首跑没过、重跑才过」都会
   - 在 job 输出里打 `WARNING ctest-retry <用例名>（首跑未通过，重跑通过；见 COL-257）`；
   - 把 `retried=<用例名>` 追加进该步骤的 `GATE` 明细行；
   - 在 annotation 里打 `::warning title=<job>::ctest-retry <用例> (step=<id>) 首跑未通过，重跑通过`；
   - `SUMMARY` 行带 `retried=N`。

**这是止血，不是根治。** 根治是 COL-257：把 `p2p_host_link_udp_session_end_to_end`、
`host_audio_stop_keeps_video_flowing`、`camera_synthetic_backend_emits_changing_frames`、
`video_wire_receiver_slow_keyframe_at_real_pace_assembles` 这些「真实时间/节奏」断言改成可控时钟或容差带。
重试只是让一次抖动不再花掉一轮 CI，**同时保证抖动被看见**：不重试也一样会红。

## 根因

CI runner 是共享的，忙起来时墙钟会被拉长；`host_audio` 的 `audio_after <= 1`、p2p 打洞的
`srp_ok` / `session_link=udp` 这类断言读的是真实时钟与真实网络回环，机器一忙就抖。
Captain 本机连跑 5 遍、2 遍红且红的不是同一条 —— 这排除了「某个用例有确定性 bug」，
指向「这一批用例对时间敏感」。

## 证据：人为造一次「首跑失败、次跑通过」

在不新增测试的前提下做证据：临时给 `unlock_service_json` 加一个探针用例 —— 第一次跑时写标记文件并
`CHECK_EQ(1, 2)` 失败，第二次读到标记就通过（模拟抖动）。重建后跑
`ci_step.py --step mingw.ctest`（已带 `--repeat until-pass:2`）：

```
WARNING ctest-retry unlock_service_json（首跑未通过，重跑通过；见 COL-257）
GATE mingw-ctest=PASS detail=100% passed failed=0/89 retried=unlock_service_json
```

`ci_step.py --annotate native-mingw`（同一次运行）：

```
::warning title=native-mingw::ctest-retry unlock_service_json (step=mingw.ctest) 首跑未通过，重跑通过
::notice title=native-mingw::SUMMARY job=native-mingw pass=1 fail=0 skip=0 retried=1
```

底层 ctest 输出（重跑那行**没有** `N/M` 前缀，这是解析器的关键细节）：

```
    Start 88: unlock_service_json
1/1 Test #88: unlock_service_json ..............***Failed    4.57 sec
    Start 88: unlock_service_json
    Test #88: unlock_service_json ..............   Passed    0.02 sec
```

解析器三种输入的单元检查：
- 上面这段 → `['unlock_service_json']`（检出）
- 只跑一次且通过 → `[]`（不误报）
- 两次都 `***Failed` → `[]`（不把「稳定红」伪装成重试成功；那种情况仍是 FAIL）

撤掉探针后重建：`用例 5 个，失败 0 个，断言失败 0 处`。

## 为什么 `msvc.ctest` 没加

它跑的是 `native/win_media` 的 33 例（`unlock_service` / `frame_assembler` / `idr_gate` 等），
2026-12-10 与 12-11 的多次全量里都是 `100% passed failed=0/33`，没有抖动证据。
按「没有实测数字的结论不算」，先不加；哪天它也抖动，同一行加 `--repeat` 即可，重试痕迹是现成的。

## 代价与风险（如实）

- `--repeat until-pass:2` 在**稳定红**的用例上会让 ctest 多跑一遍（时间翻倍的是那一条用例，
  不是整套）；`all_suites` 这种汇总入口如果红了，整套会跑两遍（本次实测 89 例从约 150s 拉到约 280s）。
- 重试**不是放行**：两次都失败仍然 FAIL，且 annotation 里会同时出现失败现场与（若发生过）重试警告。
- 判据没有变松：没有任何阈值、断言、cap 被改动。
