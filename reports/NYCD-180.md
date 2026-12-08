# NYCD-180 更新 `DOC/STATUS.md`（当前状态 + 下一步）

## Outcome

**已改，本地提交，未 push、未开 PR。** 分支 `docs/NYCD-180-status`，基点 main `678dbae0`。
只改 `DOC/STATUS.md`，并新增本报告；没有动 `tools/ci/dup_baseline.json`、`rules.lock.json`、阈值或断言。

本批三件事已合入 main：NYCD-177 `ab1cc767`（`--no-ff`）、NYCD-178 `416099dd`（fast-forward）、
NYCD-179 `d37a90ee`。白屏修复后用户已于 2026-12-08 13:14 本地确认「屏幕显示恢复正常」。

## 验收（原文输出）

`python protocol/codegen/gen.py --check`：

```
codegen check: 12 file(s) up to date (schema_rev=25, messages=55, errors=34)
```

`python tools/ci/runall.py`（2026-12-08，head `678dbae0`）：

```
PASS dup [yellow] ratio=0.014968 threshold=0.03 files=958 tokens=20802/1389810 cap=20847(ratio) headroom=45 blocks=10
PASS boundary files=165 violations=0 platform_loc={'native/win_media': 15099, 'native/linux_media': 7192, 'apps/android/app/src/main': 10991}
PASS common_sync common=80 win=81 excluded=4 missing=0 stale=0
PASS contract checks=29 files=11 schema_rev=25
PASS scancode 102 条共用期望 × dart 101 / vk 90 / evdev 91 / kotlin 20 常量 + 97 字符
PASS secret files=1046 leaks=0
PASS trustpin files=568 violations=0
PASS authgate files=1164 declarations=40 allowlisted=40 unlisted=0 stale=0 evidence=16/16
PASS metrics reuse=0.7169 (min 0.6) dup=0.014968 platform_loc=33282 report=reports/stage-b-metrics.md
PASS rules_guard files=2 keys=50 changed=0 added=0 removed=0
```

`python tools/ci/runall.py --selftest` 结尾：

```
SELFTEST 44/44 DETECTED -> OK
```

dup 余量 **45**（YELLOW，低于 200）。`native/win_media` 当前 **15099 / 15100** 行，只剩 1 行。
下一批动代码前必须先抽公共段，或给 `native/win_media` 腾 LOC；**不抬阈值**。

## 本批其余数字的来源

以下数字由 Captain 在合并 head `678dbae0` 上实测，或由本批报告/任务书给定；本线程没有复跑它们：

| 项 | 值 | 出处 |
|---|---|---|
| MinGW ctest | **87/87**（`ctest --preset common-mingw-debug -E local_input`，140 s） | 本批任务书（Captain 在 `678dbae0` 实测） |
| Flutter | `flutter analyze` No issues；`flutter test -j 1` **722 通过 / 2 跳过** | [NYCD-179](NYCD-179.md) §验收 |
| Android | **1050 用例 / 0 失败 / 3 跳过**（2026-12-07；本批未复跑） | [NYCD-175](NYCD-175.md) |
| 独立 e2e | `used=1 server_pin_verified=1 lookup_ms=231 channel=打洞 session_pin_from_lookup=1`、`first_frame_ms=6000`、`video_rx frames=3 decode_errors=0`、PASS | 本批任务书（Captain 实跑 `tools/test/signaling_ffi_e2e.py`） |
| 交付（head `678dbae0`） | `nycdesk_desktop_ui.exe` `4b1e08b6894ecdd7`、`nycdesk_host.exe` `340b37195d91c10f`、`data/app.so` `891e9669dcce8ec7`；`nycdesk_ffi.dll` 见交付目录；`Programs\NYCDesk*` 两份已装且 sha 一致 | 本批任务书（Captain 实测） |
| 生产信令 | `100.27.204.28:8443` 仍为 **0.4.1**，本批未部署 | 本批任务书 |

## 改了哪几行

`DOC/STATUS.md`：

- front matter：`head_commit: 931cb984` → `678dbae0`。
- §1 协议事实源、代码生成：`schema_rev 22→25`、消息 `49→55`、错误码 `31→34`、`SESSION_COUNT 37→41`，
  补麦克风族 38–41 与信令 101–114。**这是本批顺带修正的旧数**：不改会与同表 contract 行的
  `schema_rev=25` 自相矛盾；出处为 `protocol/gen/manifest.json` 与 `gen.py --check` 原文。
- §1 门禁、门禁自测：换成 2026-12-08 实测（10/10、44/44、dup 20802/20847 headroom=45，
  boundary/common_sync/secret/trustpin/authgate/metrics 各分项按当次输出）。
- §1 Windows 原生：MinGW ctest `61/61→87/87`；FFI `v1.18→v1.21`、ABI `0x00010015`、导出 `54→67`。
- §1 Flutter 桌面：`716/2→722/2`，补 NYCD-178/179 用例来源。
- §1 新增「桌面 App 启动路径（白屏，NYCD-179）」行：根因 + 修法 + 先红后绿 6 例 + 用户确认。
- §1 三端连接界面：删掉「桌面主控信令 lookup」缺口，缺口只剩 Android 两项。
- §1 Android：`608→1050/0/3`（2026-12-07 口径，注明本批未复跑）。
- §1 新增「交付（2026-12-08，head `678dbae0`）」行：三个 sha + 两份已装 + 生产仍 0.4.1。
- §2：协议版本、消息数/错误码、契约门禁项数、FFI、ctest、门禁、Flutter、Android 按上面数字一次改全；
  旧 608 与 548 行标注「历史」。
- §3.0：改成「2026-12-08 第二批」，已落地 177/178/179 各一行（带合并提交）；下一批三项
  （dup 止血 → Android 补测 → 生产部署记 head/版本）；补「已定决策：被控端不另设显式开关」。
  原 170–177 表降为「3.0-旧 历史批次（2026-12-08 第一批）」，证据链接未删。

## 没做到 / 未验证

- 本线程没有复跑 MinGW ctest、Flutter、Android、独立 e2e、交付打包；这些数字按上表出处引用，
  不是本线程实测。
- 协议族边界中「会话控制 15–19、远程解锁 20–24、文件互传 26–31、摄像头 32–35、可视区 36–37」
  沿用旧文档描述，只补了 38–41 与信令段；逐条族语义未重新核对。
- `docs/desktop-ffi-v1.md` 仍停在 v1.20 / `0x00010014`，与 `native/ffi/nycdesk_ffi.h:51` 的
  `0x00010015` 不一致；本批只改 STATUS，未动该文档。另：`NYCDESK_FFI_VERSION_MINOR` 仍是 20
  （宏当前无调用点，ABI 常量才是实际判据），一并留待下一批处理。
