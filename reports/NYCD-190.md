# NYCD-190 更新 `DOC/STATUS.md`：2026-12-08 全天批次收口

- 分支 `docs/NYCD-190-status`（从 `main@121ada43` 起，本地，**未 push、未开 PR**）
- 只改 `DOC/STATUS.md`，加 `reports/NYCD-190.md`；不碰阈值、基线、断言、生成物
- 取码：`git -C D:/MyProg/NYCDesk worktree add -b docs/NYCD-190-status <worktree>/repo main`，确认 head `121ada43`

## Outcome

`DOC/STATUS.md` 按 2026-12-08 第三批（NYCD-184 / 186 / 187 / 188 / 189）的实测收口：

| 位置 | 改了什么 |
|---|---|
| front matter | `head_commit: 678dbae0` → `121ada43`（`as_of: 2026-12-08` 不变） |
| §1 门禁行 | 换成本轮 `runall.py` 的原文数字：dup `20783/1439263`（1.44%）、cap `21589`、headroom `806`、`input_digest 4a68cf85…`；boundary files=176、secret files=1095、trustpin files=597、authgate files=1213、metrics reuse=0.714 / platform_loc=34930；「余量 45 是 YELLOW」与「`native/win_media` 15099/15100」两处按实测改写（15047/15100，余 53 行） |
| §1 门禁自测行 | 证据换成本轮报告，日期/head 跟上 |
| §1 Flutter 桌面行 | Windows **793 通过 / 2 跳过**（NYCD-184 最终树）、Linux WSL2 **789 通过 / 2 跳过**（NYCD-189 那棵树，184 后未复跑） |
| §1 新增「Linux 桌面」行 | WSL2 可 `flutter build linux --release` + 单测 789/2；真机桌面 `DEFERRED`（WSLg 下 X 抓图不可用，Weston） |
| §1 三端连接界面行 | 改成「服务器列表 + 下拉/列表选择 + 增删改」的统一口径；桌面 pin `resolveSignalingPin`（内置 → 已保存 → 高级手填 → 未确认）、Android `ServerPinPolicy.decide`（已保存 → 内置配置 → 首次连接确认）；未确认条目的实际行为分侧写清 |
| §1 Android 行 | **1162 用例 / 0 失败 / 3 跳过**（123 类，NYCD-186 分支实测）；真机仍是 2026-11-27 的 13/13；`.217` 最后一次成功安装 `5fbe50b9`（17:10），`121ada43` 未装 |
| §1 交付行 | head `121ada43`；desktop `0ce9357048620a57`、host `b06bfd3790bc2ad4`、apk `54d3a78f2d6de09c`、`data/app.so` `b95502194028d4ca` |
| §2 | 门禁 / ctest / Flutter / Android 四行按同一批数字重写，表尾新增交付行；只把 2026-12-02 的两行标成历史，数字没删 |
| §3.0 | 换成「2026-12-08 第三批（界面统一与精简）」：184/186/187/188/189 各一行 + 合并提交；下一批三条（Android 被控端 / 桌面 TOFU / 生产部署 0.4.1）；三个如实缺口 |
| §3.0-旧 | 原「第二批（NYCD-177/178/179）」降为历史，并注明它的三条下一批各自去哪了（dup 止血 → NYCD-188、Android 复跑 → NYCD-186、生产部署仍未做） |

## 每个数字的出处

| 数字 | 出处 |
|---|---|
| 门禁 10/10、dup 20783/1439263、cap 21589、headroom 806、各门禁文件计数 | 本轮 `python tools/ci/runall.py` 原文（下面贴了 10 行）；`tools/ci/dup_baseline.json` 的 `input_digest` 与本轮一致 |
| `--selftest` 44/44 | 本轮 `python tools/ci/runall.py --selftest`：`SELFTEST 44/44 DETECTED -> OK` |
| Flutter Windows 793/2 | [NYCD-184](NYCD-184.md)：`flutter test -j 1`「793 通过 / 2 跳过」（并入 main 之后的最终树） |
| Flutter Linux 789/2 | [NYCD-189](NYCD-189.md) 的 WSL 实测行（WSL2 Ubuntu 22.04）；[NYCD-188](NYCD-188.md) 同一棵树 Windows + Linux 都是 789/2 |
| 789 与 793 差 4 | NYCD-184 收尾批新增的 4 条桌面用例；188/189 的树在 184 收尾批之前，故仍是 789 |
| Android 1162/0/3 | [NYCD-186-logbox-home-back](NYCD-186-logbox-home-back.md)：`1162 通过 / 0 失败 / 3 跳过`（123 个类；基线 1152/0/3） |
| MinGW ctest 87/87 | [NYCD-188](NYCD-188.md) 报的（`7486d3ef` 上跑）；本批未复跑，按「未复跑」写 |
| 真机 13/13、3.67 ms、31.1 fps | [真机证据](evidence/realdevice/20261127/android-control/summary.json)（2026-11-27，本批无新真机数据） |
| 交付四个 sha | 本轮现场复核，命令与输出见下 |

## 交付 sha 是本轮自己算的

```
$ cd ~/.capy/work/NYCDesk-release && sha256sum nycdesk_desktop_ui.exe nycdesk_host.exe nycdesk-android.apk data/app.so
nycdesk_desktop_ui.exe  0ce9357048620a57…
nycdesk_host.exe        b06bfd3790bc2ad4…
nycdesk-android.apk     54d3a78f2d6de09c…
data/app.so             b95502194028d4ca…

$ head -2 ~/.capy/work/final-build.log
===== head =====
121ada43 chore(ci): 刷新 dup 基线与 rules.lock（NYCD-184 收尾批合并后）
```

两份安装目录（`AppData\Local\Programs\NYCDesk`、`NYCDesk-latest`）的 `nycdesk_desktop_ui.exe` /
`nycdesk_host.exe` / `data/app.so` 三个 sha 与上面逐份一致。

## 任务前提与代码不符（如实写，没有按任务书硬写）

任务书要求三端连接界面写成「没有 pin 来源的条目不可选」。**Android 不是这样**：

- `apps/android/app/src/main/java/com/nycdesk/app/net/ServerListModel.kt:42` 的 KDoc（`Option` 之上）写明「未确认身份的那些**仍然可选**……若在这里就禁用，用户永远走不到『首次连接确认』那条路」；
- 真正的拦截在连接这一步：`ServerPinPolicy.firstUse(confirmed, remember)`（`ServerPinPolicy.kt:98-99`）
  取消即抛 `FirstUseDeclinedException`，握手立刻中止、不落盘。
- 桌面才符合「不可选/不可用」：`signaling_servers.dart:28` 的 `kSignalingMissingPinReason` 与
  `:87` 的 `pinStatus`（「未确认身份，不能使用」），因为桌面还没有 TOFU（`native/client/main.cpp:1119`
  强制 `--tls-pin`，本批禁改 `native/`）。

所以 STATUS 里按平台分开写：桌面「可保存但不可选/不可用」，Android「可见可选、确认之前不建会话」。
这也顺带说明：**Android 侧的 TOFU 已经做了**，缺的是桌面那一侧 —— 任务书的「桌面 TOFU 没做」成立，但
不能拿它概括三端。

其它三处旧数字与实测不符，都按实测改：

| 旧写法 | 实测 | 依据 |
|---|---|---|
| `native/win_media` **15099/15100，只剩 1 行** | **15047/15100，余 53 行** | `metrics` 报告 §1.2 与 `runall` 的 boundary 行（`native/win_media: 15047`）；NYCD-188 报告也写 15047 |
| metrics `reuse=0.7169 / platform_loc=33282` | **0.714 / 34930** | 本轮 `runall` 的 metrics 行 |
| boundary 165 / secret 1046 / trustpin 568 / authgate 1164 | **176 / 1095 / 597 / 1213** | 本轮 `runall` 原文 |

## 验证原文（本轮，`121ada43` + 只改文档）

`python tools/ci/runall.py`：

```
PASS dup [pass] ratio=0.01444 threshold=0.03 files=1002 tokens=20783/1439263 cap=21589(ratio) headroom=806 blocks=10
PASS boundary files=176 violations=0 platform_loc={'native/win_media': 15047, 'native/linux_media': 7184, 'apps/android/app/src/main': 12699}
PASS common_sync common=80 win=81 excluded=4 missing=0 stale=0
PASS contract checks=29 files=11 schema_rev=25
PASS scancode 102 条共用期望 × dart 101 / vk 90 / evdev 91 / kotlin 20 常量 + 97 字符
PASS secret files=1095 leaks=0
PASS trustpin files=597 violations=0
PASS authgate files=1213 declarations=40 allowlisted=40 unlisted=0 stale=0 evidence=16/16
PASS metrics reuse=0.714 (min 0.6) dup=0.01444 platform_loc=34930 report=reports/stage-b-metrics.md
PASS rules_guard files=2 keys=50 changed=0 added=0 removed=0
```

`python tools/ci/runall.py --selftest` 末行：`SELFTEST 44/44 DETECTED -> OK`。

`python protocol/codegen/gen.py --check`：`codegen check: 12 file(s) up to date (schema_rev=25, messages=55, errors=34)`。

`reports/stage-b-metrics.md` 是 `metrics.py` 的生成物：本轮跑完 `git status` 为空，说明它与当前代码对应的
内容已经是最新（没有可提交的字节变化）；真变了就该原样提交生成结果，不手改。

## 没做到的 / 未验证

1. **Flutter 793/2、789/2 都是转引**：本轮没有跑 `flutter test`（任务书给的就是这两个数，出处是 NYCD-184/189
   报告）。要当轮实测就得多跑 20 分钟以上两棵树的 Flutter 测试，本批按「文档收口」的范围没做。
2. **Android 1162/0/3 是 NYCD-186 分支的数**，合并到 `121ada43` 后没有再跑；STATUS 里写清了「本批未复跑」。
3. **MinGW ctest 87/87 是 NYCD-188 报的**，本批未复跑，STATUS 里同样标了出处。
4. **Linux `flutter build linux --release` 只有任务书口径**，仓里没有该命令的存档日志；STATUS 里写成
   「任务书事实 + WSL 单测实测」，没有把它当存档证据。
5. **真机一律 `DEFERRED`**：按 CREW 2026-12-04 口径默认不碰手机；`.217` 这批的安装状态来自任务书。
6. `status_probe.py`：**改前 13 处「数字不符」→ 改后 0 处**（154 个数字：ok 79 / 无证据 75 / 数字不符 0）。
   剩下的「无证据」是历史行（视口 / 文件互传 / 摄像头等 2026-11-24 至 12-02 的旧口径没有存档产物），
   按探针的定义那是「待补证据」而不是冲突；本批只保证改过的行数字都对得上证据。
