# R-13 失败语义修复取证（2026-11-24 10:38）

修复 E9 内部预审登记的 R-13 两项：
1. `InputPipeline::Flush()` 不再吞掉移动下发错误；
2. SRP 服务端在 M1 不匹配时不再把 `session_key`/`proof_m2` 交给调用方。

## 1. 行为变化

| 场景 | 修复前 | 修复后 |
|---|---|---|
| `Flush()` / 周期下发失败 | `void`，错误丢弃 | 返回 `Status`，`delivery_errors++` |
| 移动失败后收到 Button/Wheel/Key | 照常注入，点击可能落在旧坐标 | **先返回移动错误，不注入按钮** |
| 移动失败后收到 ReleaseAll | 照常释放 | 仍释放（安全动作），错误已计数 |
| SRP M1 不匹配 | `Ok` + `ok=false`，但 `session_key` 已写出 | `Ok` + `ok=false`，`session_key`/`proof_m2` **全零** |

## 2. 新增测试（4 例）

- `input_pipeline_move_failure_blocks_following_click`：失败移动阻断点击，`delivery_errors=1`、`applied=0`；
- `input_pipeline_flush_reports_move_failure`：`Flush()` 首次 `IoError`、再次 `Ok`（不重复下发）；
- `input_pipeline_release_all_survives_move_failure`：移动失败仍执行 ReleaseAll；
- `srp6a_wrong_password_is_rejected` 增补：`server_key`、`server_m2` 逐字节为 0。

## 3. 原始输出

| 文件 | 命令 | 结果 |
|---|---|---|
| `ctest.log` | `ctest --test-dir build/native --output-on-failure` | **25/25**（8.25s，0 失败） |
| `runall.log` | `python tools/ci/runall.py` | 5/5 PASS；dup `3750/229810`（0.016318）、secret 0、contract 21、boundary 0 |
| `win_media_build.log` | `build/coord-tmp/build_win_media_lf.sh` | MSVC `/W4 /WX` **零告警**，`nycdesk_host.exe` 链接通过 |

## 4. 边界

- 未改判据、未改线上协议、未动 TLS（R-11）与背压判定（R-12）；这两项仍待 E9 评审裁定。
- SRP 清零是纵深防御：`srp_handshake.cpp` 本身已在 `matched=false` 时提前返回。
