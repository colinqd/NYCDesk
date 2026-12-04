# NYCD-133 全黑帧被当「静止」、指标仍报健康

## Outcome

**「抓到全黑却不说话」这条通用缺陷已复现、已归因、已修**。复现不依赖 WSL：注入一个总是交出
全零帧的假捕获后端，跑**真的** `RunHost`（真 TCP / 真 SRP / 真静止判定），改前宿主自己打出来的
就是 NYCD-130 在 WSLg 上看到的那一行：`capture_degraded=0` + `video_static enter` +
`video_tx frames=3 ... skipped=18`。

- **复现（改前，一棵树一个用例）**：`viewport_ack_truth_tests.exe --filter=host_black_frame`
  → 2 个用例红、12 处断言失败；现场三行见 §2。对照组（一直有内容）在**同一棵树**上绿，
  所以它不是「这条用例永远红」。
- **根因**：会话层的**两条判据**各自都没做错事，但都不看「帧里有没有内容」——
  静止判定只问「这一帧与上一次发出去的比有没有变」，而全黑帧对它来说毫无变化；
  `capture_degraded` 只由「捕获级别降级 / 捕获硬错误 / 编码器建不起来」产生。
  引擎里那份判黑（`media_engine_linux.cpp:374-376` 的 `out->black`）在产品里**一次都没被调用过**：
  宿主拿引擎只为取 `capture()` 端口（`native/host/main.cpp:1398` `config.capture = &engine->capture()`），
  视频循环走的是 `capture->Acquire`（`host_runner.cpp:1567`）。
- **修**：判黑放到会话层、**静止判定之前**（`host_runner.cpp:1606`），判据复用 common 的
  `BlackFrameDetector`，连黑阈值复用 `LadderPolicy::black_frames_to_fallback`（8）；
  连黑到阈值 → `capture_degraded=1` + 一行 `capture_black degraded=1` + 补一行
  `host_state ... capture_degraded=1 reason=black_frames`。全黑帧**不进静止的账**
  （不 `video_static enter`、不涨 `video_skipped_frames`），自己的账是
  `capture_black frames=/skipped=/degradations=`。
- **判据会变红**：把那一行判黑改成 `false &&` 之后，同一条用例 12 处断言变红、对照组仍绿（§4）。
- **验证**：MinGW ctest **67/67**（原 66 + 本任务 1 条）｜MSVC ctest **28/28**｜门禁 **10/10**
  （dup 14939 / cap 15624 / headroom 685，input_digest `b9bc9b9d2dfa`，ratchet[stale]）｜
  selftest **44/44**｜`gen.py --check` 12 文件 up to date（**协议未改**）。

## 1. 现场事实（继承 NYCD-130，未重跑 Linux）

NYCD-130 在 WSL2 + WSLg 上实测：`XShmGetImage(root)` 回全零 → 1920×1080 帧 `mean=0 colors=1`；
宿主 `capture_degraded=0`、`video_static enter`、`video_tx frames=3 bytes=6232`；客户端首帧全黑。
同一批二进制在 Xvfb `:130` 上 `mean=0.355 colors=65`、ctest 15/15。

本任务**不重复**那些数字，只在 Windows 上用注入后端复现同一形状（§2）。两边共同点不是平台，
而是「合法但没有任何内容的一帧进入了同一条视频路」。

## 2. 复现（Windows，不依赖 WSL）

```
cmake -S <repo>/native -B C:/Users/DHL/.capy/work/nycd133/mingw -G Ninja \
      -DCMAKE_BUILD_TYPE=Debug -DNYCDESK_WERROR=ON
cmake --build C:/Users/DHL/.capy/work/nycd133/mingw
C:/Users/DHL/.capy/work/nycd133/mingw/viewport_ack_truth_tests.exe --filter=host_black_frame
```

夹具：`tests/support/uniform_capture_backend.hpp`（前 N 次 `Acquire` 交全零 BGRA，之后交 8px 棋盘）。
用例：`tests/native/host_black_frame_test.cpp`（三条：全黑 / 全黑后回内容 / 一直有内容）。

**改前（`main` 的 host_runner.cpp）**，三条用例里第一条的现场：

```
  acquires=21 host_state=[host_state capture_level=wgc capture_degraded=0 encoder=none]
  capture_black=[]
  video_tx=[video_tx frames=3 bytes=2700 keyframes=1 forced_idr=0 ... skipped=18]
  FAIL ... CHECK 失败: !Has(run.log, "video_static enter")
```

`acquires=21` 说明宿主确实在取帧（不是"什么都没跑"）；`frames=3` 与 NYCD-130 的
`frames=3 bytes=6232` 是同一件事：首帧 + 静止判定"进入静止"之前的 2 帧发出去，其余 18 帧被当静止跳过。

## 3. 根因

```mermaid
flowchart LR
  A[capture->Acquire 交出一帧全零] --> B{静止判定 Analyze<br/>与上一次发出的一样吗？}
  B -- 一样 --> C[video_static enter<br/>skipped++]
  C --> D[capture_degraded 不变 = 0]
  E[capture_degraded 的产生点<br/>级别降级/捕获硬错误/编码器/激励图读失败] -.从不看帧内容.-> D
```

1. **静止判定的语义是「客户端屏幕上那张图有没有变」**（`frame_change.hpp` 文件头：
   基线只在发送成功后提交）。同一张全黑帧与基线逐格相同 → `changed=false` → 跳过。
   这是**正确**的带宽决策，错的不是它。
2. **`capture_degraded` 与帧内容无关**。改前它只在这几处被置真：`host_runner.cpp:626`（激励图读失败）、
   `:670/674`（捕获级别全部失败 / 根本没有捕获）、`:713`（编码器建不起来）、`:1592`（捕获硬错误）、
   `:2426`（切屏回滚失败）。一个**合法**的全零帧一路绿灯，因为没有任何一处问过「这帧里有没有东西」。
3. **判据存在，但不在产品路上**。`BlackFrameDetector` 与 `LadderPolicy` 早就写好了（G0「黑屏可恢复」），
   但唯一调用它的是 `LinuxMediaEngine::PumpFrame`（`media_engine_linux.cpp:374`）；宿主只用引擎的
   `capture()` 端口，`PumpFrame` 在生产里没有调用者。于是 Windows 侧根本没有判黑，
   Linux 侧有判黑但跑不到 —— 两端在「假健康」这件事上殊途同归。
4. 为什么以前的修法没碰到它：NYCD-130 的 ctest 15/15 与「帧数 > 0」都只看**有没有帧**，
   不看**帧里有没有内容**；`media_engine_black_frames_are_counted_not_hidden` 又只在
   Xvfb 的**纯黑根窗口**上成立（有窗口就红），所以它既到不了产品路、也换不到真桌面上跑。

## 4. 修法（`native/common/src/session/host_runner.cpp`）

- `:551-561` 状态与阈值：`BlackFrameDetector` + `LadderPolicy{}.black_frames_to_fallback`。
  **不另立第二个数字**：`capture_ladder_test.cpp:58` 已经把「七帧不降、第八帧降」钉住一次。
- `:1606-1668` 判黑，位置在**取到像素之后、静止判定之前**：
  - 判**源帧**（采集或激励），不判缩放后的图 —— 缩放/裁剪不会凭空造出内容，空的缩完还是空的；
  - `UniformBlack` → `capture_black enter`（一条）、连黑计数、到阈值时
    `capture_black degraded=1 black_frames= streak= threshold= level=` + 补一行
    `host_state ... capture_degraded=1 reason=black_frames`；
  - `Content` → `capture_black leave ... after_ms=`，清连黑计数（**自愈**；`capture_degraded`
    保持「本会话出现过降级」的口径，与捕获级别降级同一语义）。
- `:1981-1996` 跳过分支：全黑帧**不进**静止的账 —— 不用 `static_active`、不涨
  `video_skipped_frames`，改涨 `capture_black_skipped`；每 5 秒一行 `capture_black skipped=`。
  **带宽行为不变**（仍然不重复编码一张一模一样的黑图），变的只是说法。
- `:1349` `note_stall` 加上 `capture_black_active`：连黑已经有自己那行（带帧数与静默毫秒），
  再叠 `video_stall` 只是同一件事说两遍；锁屏/关显示器这种**合法**的黑会因此每 2 秒刷一条。
- `:994-1003` 收工行 `capture_black frames= skipped= threshold= degradations=`（新行，
  不往 `video_tx` / `video_quality` 里塞字段：那两行都有老脚本按前缀解析）。
- 现有解析器兼容性：`tools/test/e2e/android_control_e2e.ps1:88` 用
  `Select-String ... | Select-Object -Last 1` 读 `host_state`，所以补报那一行会被正确读到（degraded=1）。

阈值 N=8 的理由：①它是本仓库对「连黑到什么程度算故障」的唯一既有判据（`LadderPolicy`，
CaptureLadder 与 LinuxMediaEngine 都用它），第二个数字就是第二处真相；②30fps 下 8 帧 =
267ms，短于用户能察觉的画面停滞；③帧节奏由 `video_fps` 定（`next_frame_us` 每拍一帧），
所以「8 帧」在任何 fps 下都是同一个秒级量（20fps ≈ 400ms，实测见 §5）。

## 5. 红 / 绿记录

| # | 动作 | 结果 |
|---|---|---|
| ① | `main` 的 `host_runner.cpp` + 新用例 | **红**：2 用例 / 12 断言；`capture_degraded=0`、`video_static enter` 在、`skipped=18`（复现） |
| ② | 同上，对照组（一直有内容） | **绿**：`capture_degraded=0`、`frames=0`、`video_static enter` 在（证明①不是"永远红"） |
| ③ | 修后三条用例 | **绿**：`capture_black frames=21 skipped=18 threshold=8 degradations=1`、`video_tx skipped=0`、`host_state ... capture_degraded=1 reason=black_frames` |
| ④ | 恢复场景（12 帧黑→内容） | **绿**：`capture_black leave ... streak=12`，之后内容静止仍 `video_static enter`（修法没弄死静止检测） |
| ⑤ | **把判黑改成 `false &&`**（造红） | **红**：同 2 用例 / 12 断言，对照组仍绿 —— 新断言确实在检查那一行 |

数字：全黑 1s@20fps → 21 帧全黑，第 8 帧跨阈值（≈350–400ms），3 帧被发送（首帧 + 静止进入前的 2 帧，
与改前一致），18 帧记为 `capture_black skipped`，`video_skipped_frames` 从 18 变 0。

## 6. 验证（本机，2026-12-04）

| 项 | 命令 | 结果 |
|---|---|---|
| MinGW ctest | `ctest` in `~/.capy/work/nycd133/mingw` | **67/67**（66 + `host_black_frame`），零告警（`-Werror`） |
| MSVC 构建 | `bash tools/build/build_win_media.sh` | **199/199 目标、零告警**（`/W4 /WX`） |
| MSVC ctest | `ctest` in `~/.capy/work/nycd133/msvc` | 第一次 **26/28**；复跑 **28/28**（见"未验证/风险"第 1 条） |
| 门禁 | `python tools/ci/runall.py` | **10/10 PASS** |
| dup 三数 | 同上 | dup **14939** / cap **15624** / headroom **685**，ratio 0.014342，`input_digest=b9bc9b9d2dfa`，`ratchet[stale]`（代码变了，与旧基线不可比；**未**跑 `--update-baseline`，`dup_baseline.json` 按任务书不动） |
| selftest | `python tools/ci/runall.py --selftest` | **44/44 DETECTED** |
| 协议 | `python protocol/codegen/gen.py --check` | 12 文件 up to date（schema_rev 22）—— **没改协议** |

## 7. 未验证 / 风险

1. **MSVC ctest 第一次跑红的两条不是本改动**：`host_parent_gone`（子进程 `child_ready lock=acquired`
   没出现）与 `ffi_smoke`（`host_instance pid=0 lock=refused ... profile=test reason=held_without_metadata`），
   两条都是**主机实例互斥体被占**，与本改动（帧内容判据）无关；复跑 28/28、单跑 0.28s/7.98s 全过。
   若再出现第二次就按 CREW 的规矩停下来归因（是不是某个用例的宿主进程退出偏慢在拖下一任）。
2. **Linux 侧未重跑**：本机没有 WSL/Xvfb，`media_engine_black_frames_are_counted_not_hidden` 没有复跑。
   该用例仍然**只在纯黑根窗口上成立**（文件里写明"不画任何窗口"），有窗口就红、无 X 就 skip——
   仍然是一条「绿但没跑」的窄用例。本任务的判据落在 Windows 也能跑的会话层用例上，覆盖了它覆盖不到
   的那一跳，但**没有**改它（改了在这里跑不了 = 未验证的改法）。建议单独排期：给它一个引擎级注入点
   （假 capture 后端）或把它降级成"只在 Xvfb 上跑的集成用例"并在文档里注明。
3. **合法全黑会报降级**：锁屏隐私屏、关显示器、全屏黑视频连黑 8 帧都会 `capture_degraded=1`。
   这是**有意的方向**（宁可说"我看不见"，不要"看起来一切正常"），而且与 CaptureLadder 对锁屏的
   既有豁免不一致 —— 宿主侧没有可靠的"本机已锁屏"事实（`SessionLockMonitor` 只把状态推给对端，
   不落本地标志）。要做豁免得先在会话层落一个本地锁屏标志，那是另一张卡。
4. **每帧一次判黑的成本**：`BlackFrameDetector::Inspect` 1080p 实测 33.7µs（Release）/126.8µs（Debug）
   （见 `black_frame.hpp` 文件头），30fps 下占单帧预算 0.1%～0.4%。
5. 没做**WSLg 真机复验**：本改动对 WSLg 的那条路径的结论是"同一条产品路、同一个判据"，
   不是"在 WSLg 上又跑了一遍"。要闭环得有人在 WSL 里起 Xvfb `:130` 之外的真 `:0`。

## 8. 待拍板

1. `host_parent_gone` / `ffi_smoke` 的主机实例互斥体碰撞要不要单独排一张卡（现在还只有一次现场）。
2. `media_engine_black_frames_are_counted_not_hidden` 是留窄用例还是加引擎注入点（§7 第 2 条）。
3. 合法全黑（锁屏/关屏）要不要在本机落一个锁屏标志来豁免降级（§7 第 3 条）——动的是会话层事实，
   不是这一张卡的范围。

## PR

无（用户 2026-11-26 的规矩：暂不同步 GitHub）。本地分支 `fix/black-frame-not-healthy`，基于 `main@2804556e`。
