# Android 主控 → Windows 被控：真实注入 E2E（可复现步骤）

这份文档回答一个此前**没有证据**的问题：**在 Android 上点一下，Windows 上是不是真的发生了一次点击？**

答案是「是」，而且四种输入（单击 / 拖动 / 滚轮 / 键盘）都在真实桌面注入下实测通过，判据不是目测，
是受控目标窗口写出的状态文件 + host 的 `input_rx` 日志。整套流程由
`tools/test/e2e/android_control_e2e.ps1` 驱动，一次跑完输出 PASS/FAIL 表并落盘证据。

> 同机（W↔W，不需要手机）的落点验收是另一条命令：`tools/test/e2e/w_w_input_e2e.ps1`
> （受控目标窗口 + `native/client --input-script`，判据同样是目标窗口状态，不是回显）。
> 两者都不进 `tools/ci/runall.py`：它们需要交互式桌面，是验收命令而不是单元测试。

> 历史：`NYCD-16` 验证过的输入链路用的是 `--echo-input --echo-only`（host 只回显、**不注入**）。
> `echo-only` 路径不经过注入后端，所以「点了有反应」这件事从来没有被证明过。本轮的结论直接来自
> 不带 `--echo-only` 的 host。

---

## 0. 结论速览（2026-11-26 实测，两轮连跑全绿）

| 用例 | 断言 | 实测值 |
|---|---|---|
| 单击 | 目标窗口按钮标题 `OFF → ON`，`clicks 0 → 1` | PASS |
| 滚轮 | 目标窗口 `wheel_notches 0 → 3`（事件 `delta=240`） | PASS |
| 拖动 | 目标窗口矩形 `0,0,1920,1080 → 120,69,2040,1149`（位移 120,69） | PASS |
| 键盘 | 目标 EDIT 文本 = `nycdesk42` | PASS |
| 注入时延 | host 解码 → 目标窗口收到点击 | **1.49 ms** |
| 帧率 | 稳态窗口中位数 ≥ 15 fps 且 p95 帧间隔 ≤ 66.7 ms（2026-12-03 起，见 §3.1） | 见 §3.1；上表那次是旧口径（取最大值）的历史数字，不再作为判据 |

一开始的四项全是红的，根因是 host 侧一处坐标字段读错（见 §7），修完才转绿 —— 这不是「跑个脚本就绿」。

---

## 1. 前置条件

| 项 | 值 / 说明 |
|---|---|
| 被控主机 | Windows，1920×1080（本机 DHL，LAN `192.168.110.228`） |
| 主控设备 | `192.168.110.7:5555`（M2012K10C / Android 13），先 `adb connect 192.168.110.7:5555` |
| 信令 | 仓库自带 devcert（`build/dev-tls/`），host 与 APK 内的 pin 一致 |
| 防火墙 | **只放行 47777**，所以 host 必须显式 `--listen 0.0.0.0:47777` |

构建（在装好依赖的 worktree 里，别在主工作区做）：

```bash
# 1) host + 平台层（MSVC，零告警）
#    注意 tools/build/build_win_media.sh 在非 D:\MyProg\NYCDesk 路径下会因 MSYS 路径失败，
#    用下面这两条等价命令（把路径换成你的 worktree）：
MSVC="/c/Program Files (x86)/Microsoft Visual Studio/2022/BuildTools/VC/Tools/MSVC/14.44.35207"
SDKV=10.0.26100.0; SDK="/c/Program Files (x86)/Windows Kits/10"
export INCLUDE="$(cygpath -w "$MSVC/include");$(cygpath -w "$SDK/Include/$SDKV/ucrt");$(cygpath -w "$SDK/Include/$SDKV/shared");$(cygpath -w "$SDK/Include/$SDKV/um");$(cygpath -w "$SDK/Include/$SDKV/winrt");$(cygpath -w "$SDK/Include/$SDKV/cppwinrt")"
export LIB="$(cygpath -w "$MSVC/lib/x64");$(cygpath -w "$SDK/Lib/$SDKV/ucrt/x64");$(cygpath -w "$SDK/Lib/$SDKV/um/x64")"
export PATH="$MSVC/bin/Hostx64/x64:$SDK/bin/$SDKV/x64:$PATH"
cmake -S "$(cygpath -w native/win_media)" -B "$(cygpath -w build/win_media)" -G Ninja \
      -DNYCDESK_WIN_MEDIA=ON -DCMAKE_BUILD_TYPE=Release
cmake --build "$(cygpath -w build/win_media)"

# 2) 信令
cd server/signaling && go build -o ../../bin/signaling-windows.exe ./cmd/signaling-windows && cd ../..

# 3) APK
cd apps/android && env -u HTTPS_PROXY -u HTTP_PROXY ./gradlew :app:assembleDebug --offline --no-daemon
```

---

## 2. 安全模型（会真的动本机键鼠，先读这段）

注入是真的往桌面发事件。整套流程因此被限制在一个**受控目标窗口**里：

| 措施 | 实现 |
|---|---|
| 只许落在目标窗口 | `tools/test/e2e/win32_target.cpp` 编出的 `NYCDESK-E2E-TARGET` 以 **0,0 1920×1080 置顶** 铺满主屏，任何注入坐标都命中它 |
| 前台被抢回 | 目标窗口收到 `WM_APP+1` 时用 `AttachThreadInput` + `SetForegroundWindow` 抢回前台（后台进程直接调 `SetForegroundWindow` 会被系统静默忽略） |
| 键盘有确定落点 | 进程内 `ImmDisableIME(0)` + `ImmAssociateContext(edit, nullptr)`，并让主窗口 `WM_SETFOCUS` 时把焦点交给 EDIT |
| 跑完恢复 | 脚本只关自己起的 `nycdesk_host` / `win32_target`，不动其它进程；目标窗口每次重新拉起都是干净状态 |
| 拒绝裸跑 | 脚本没有 `-AllowRealInjection` 时直接退出（退出码 2） |

> **别在有人的时候把光标交给它**：注入会移动真实光标、点击、打字。目标窗口虽然铺满屏幕，
> 但如果它被别的窗口盖住（例如用户切到别的应用），注入就会打进那个窗口。跑之前确认桌面空闲。

---

## 3. 一次跑完（推荐）

```bash
# 若信令没在跑，脚本会自己起一个；已经跑着就复用
powershell -NoProfile -ExecutionPolicy Bypass -File tools/test/e2e/android_control_e2e.ps1 \
    -AllowRealInjection -HostIp 192.168.110.228
```

脚本分三轮，原因是**几何、默认后端、兜底后端要分开取**：

1. **几何轮（fps=2）**：`uiautomator dump` 在 30fps 视频下必然 `could not get idle state`，
   所以先用 2fps 跑一轮，把采集板（按 `content-desc="输入采集板"`）、「按住左键」按钮的位置读出来。
   几何与帧率无关，读的就是同一份布局。
2. **测量轮（fps=30，不传 `--capture`）**：走**产品自己的捕获阶梯**
   （Windows：wgc → dxgi → wgc_window → gdi，`native/host/main.cpp:242`），真注入跑四个用例 + 时延 + 稳态帧率。
3. **显式 GDI 轮（fps=30，`--capture gdi`）**：只量稳态帧率，覆盖「WGC 不可用时会走的那条兜底路」。
   `--capture` 会把 `capture_forced` 置真（`main.cpp:752`），阶梯只剩一级、失败也不降级
   （`host_runner.cpp:542`），所以这一轮同样在验兜底路径本身还起得来。

**两轮的帧率分开报，不取优、不平均**：它们是两条后端路径的两种能力。判据名分别是
`video_fps_steady_default` 与 `video_fps_steady_gdi`，两行都带 `capture_level=` / `fps_target=` /
`adaptive_level=`。每一条判据行（含几何、注入、时延）都挂着这三个字段。

> 为什么以前没发现：旧脚本第 161 行写死 `--capture gdi`，于是每轮量的都是「WGC 被策略禁用时才用」
> 的兜底路径，而日志里 `capture_level=gdi capture_degraded=0` 与「主动选了 GDI」长得一模一样，
> **阶梯降级在这条链路上完全不可见**。

## 3.1 帧率判据（2026-12-03 改口径）

```
中位帧间隔 ≥ 下限 15 fps           —— 中位窗口（不是最好的那一秒）必须真的到 15
p95 帧间隔 ≤ 上限 1000/15 ≈ 66.7ms —— 95% 的稳态窗口不许掉到下限以下
稳态窗口 ≥ 6 个                     —— 样本不够直接判红，不许用 1 个窗口算出「p95」
```

- **下限不动**：15 fps 就是自适应阶梯的第二档（`adaptive_rate.cpp:8` 的 `kFpsLadder = {30,15,10}`）。
  以前「贴着地板过」和「真的卡在 15」在日志里长得一样，现在判据行会同时打出
  `fps_target=` 与 `adaptive_level=第N/3档`：是抓屏只能到 15，还是自适应把节拍按到了 15，一眼能分开。
- **稳态窗口** = host 的 `video_live` 采样（每个 ≥1 s）；剔除第一个（建链/首帧）与**任何**出现过
  静止跳过（`video_static enter/leave`）的窗口 —— 后者量的是「有没有在动」，不是吞吐。
- **激励**：一次 `input swipe` 连续拖 `-SteadyDragMs`（默认 2000 ms）× `-SteadyDrags`（默认 5），
  期间不抬手不复位。旧写法每次只拖 300 ms、中间约 2 s 抬手/复位，**每个窗口里都有静止跳过**：
  真机 `host-measure.log` 的 9 个窗口无一干净，稳态口径取不出样本。
- **离线重算 / 让它红**（同一份实现，`tools/test/e2e/video_fps_stats.ps1`）：

```bash
# 拿真机日志重算（与在线那一轮逐字同一份判定代码）
powershell -NoProfile -File tools/test/e2e/video_fps_stats.ps1 -Log build/e2e/android-control/host-measure.log
# 中位判据红：整段 14.9 fps
powershell -NoProfile -File tools/test/e2e/video_fps_stats.ps1 -Samples 14.9,14.9,14.9,14.9,14.9,14.9
# p95 判据红、中位仍绿：30 fps 里夹一个 5 fps 窗口
powershell -NoProfile -File tools/test/e2e/video_fps_stats.ps1 -Samples 30,30,30,30,30,30,30,30,30,5
# p95 判据红：逐帧「每三帧抖一次」
powershell -NoProfile -File tools/test/e2e/video_fps_stats.ps1 -IntervalsMs 33.3,33.3,150,33.3,33.3,150,33.3,33.3,150,33.3,33.3,150
```

输出是一张 PASS/FAIL 表，同时把证据写到 `build/e2e/android-control/`（默认；可用 `-WorkDir` 改）：
`host-measure.log`（含 `input_rx ... at_us=`）、`target-events.jsonl`（目标窗口逐事件）、
`target-state.json`（每步快照）、`geometry.json`、`summary.json`。

> 2026-11-27 起：证据目录从 `%USERPROFILE%\.capy\...` 移到仓库内——受控目标窗口由**子进程自己写**
> 状态文件，本机沙箱不允许子进程写工作区之外的路径。脚本还会在设备掉线时自动 `adb connect` 重试；
> APK 用 `--ez devtrust true` 显式开开发信任（当前 debug 壳只认验签 manifest）。

---

## 4. 手工步骤（脚本挂了也能照做）

```bash
# 1) 信令（TLS1.3 + devcert）
bin/signaling-windows.exe --listen "[::]:39000" \
  --tls-cert "D:/MyProg/NYCDesk/build/dev-tls/server.pem" \
  --tls-key  "D:/MyProg/NYCDesk/build/dev-tls/server.key" --require-tls

# 2) 被控端：真实注入（注意**没有** --echo-only）
build/win_media/nycdesk_host.exe --listen 0.0.0.0:47777 \
  --via-signaling 127.0.0.1:39000 \
  --tls-pin 7a6707d8933ea52dd50cdce1429746d8fa1b354332caf4012341e2224faddc80 \
  --pair-code 246810   --video --fps 30 --frames 0 --echo-input --print-port --allow-unauthenticated
# 不传 --capture = 产品阶梯（首选 WGC）。要复现兜底路径才加 `--capture gdi`。
# → 打印 pair_code=<redacted> pair_code_len=6（码值不进日志，NYCD-351 N-01；下面 --es code 用上面给的 246810）

# 3) 主控：intent 预填 host/port/code 自动连（省去手机上打字）
adb shell am force-stop com.nycdesk.app
adb shell am start -n com.nycdesk.app/.MainActivity \
  --es host 192.168.110.228 --ei port 39000 --es code <pair_code> --ez auto_connect true

# 4) 受控目标窗口（铺满主屏、置顶、IME 关闭）
build/win_media/.e2e/win32_target.exe --log %TEMP%\ev.jsonl --state %TEMP%\state.json --place

# 5) 注入：
#    单击 —— 在手机采集板上点一下
#    滚轮 —— adb shell am broadcast -a com.nycdesk.app.DEBUG_GESTURE --es gesture scroll --ei dy 400
#    键盘 —— adb shell am broadcast -a com.nycdesk.app.DEBUG_GESTURE --es gesture type --es text nycdesk42
#    拖动 —— 采集板上拖到标题区 → 点「按住左键」→ 在采集板上拖动 → 再点一次松开

# 6) 读证据：%TEMP%\state.json 的 clicks/button/wheel_notches/edit/rect
```

`win32_target.exe` 由脚本自动编译（MinGW）到 `build/win_media/.e2e/`；手工编译：

```bash
g++ -O2 -o build/win_media/.e2e/win32_target.exe tools/test/e2e/win32_target.cpp \
    -lgdi32 -luser32 -limm32 -static
```

---

## 5. 时延怎么量的（说清方法）

只报**同机同时钟**的段，不猜跨机段：

| 段 | 方法 | 值 |
|---|---|---|
| host 解码 → 目标窗口生效 | host 在 `input_rx` 行尾打印 `at_us`（`system_clock` 纪元微秒）；目标窗口给每个消息打同一时钟的 `t_us`。两者相减 | **1.49 ms** |
| 手机发出 → host 解码 | **未实测**。协议目前不回传「host 收到时刻」，手机侧也没有发送时间戳，跨机校时的误差（±20–40 ms）比被测对象大一个量级，报出来是假的 | 需要 `session.input_ack{seq, host_recv_us}`（另一分支的 schema_rev 7）才能实测 |

`at_us` 是本轮加在 host 侧的一处**日志字段**（不是协议字段）：追加在行尾，既有按 `input_rx `
前缀计数的 E2E 脚本不受影响；同时补了 `fflush(stdout)`，否则重定向到文件时只有进程退出才落盘，
联调看不到实时输入（`NYCD-16` 报告里的第 3 条建议）。

帧率**不再**用「帧数 ÷ 会话时长」：静止不发媒体是产品行为（`video_static`），端到端均值恒偏低，
量到的不是编码能力。现在取稳态窗口的中位数与 p95（见 §3.1），判定代码与离线重算共用
`tools/test/e2e/video_fps_stats.ps1`；`video_tx` 里的 `skipped=` 只作旁证打进同一行。

---

## 6. 复现时的坑（都踩过）

| 现象 | 原因 / 处理 |
|---|---|
| host 起来后手机连不上、日志停在 `capture.state` | 信令没在跑（`host: 连接信令服务失败（Timeout）`）。先起信令 |
| 第二轮会话永远连不上 | host 是**单会话**模型：客户端断开后 host 进程就退出。脚本按 host 的 **pid** 精确匹配 ESTABLISHED，避免把上一轮的连接当成本轮 |
| `uiautomator dump` 报 `could not get idle state` | 30fps 视频下必然失败；几何轮降到 2fps 再 dump |
| 采集板位置取成了视频 Surface | Surface 的 accessibility class 也是 `android.view.View`。脚本按 `content-desc="输入采集板"` 找，不按尺寸猜 |
| 拖动时页面跟着滚、光标只挪一下 | 采集板在 ScrollView 里，父容器把竖直拖动抢走了。已在 `InputPadView.onTouchEvent` 的 `ACTION_DOWN` 里 `requestDisallowInterceptTouchEvent(true)`（这是本轮修掉的真 bug） |
| 键盘注入「成功」但控件里没字 | 目标窗口挂了中文输入法上下文，扫描码被 IME 拿去组词。目标窗口进程内 `ImmDisableIME(0)` 后正常 |
| `adb shell input text` 丢字符 | 本机 ROM 上实测会丢（丢过 `esk`）；且搜狗把整串留在组合态，app 对组合态刻意不发包。所以键盘用例走调试注入通道（见 §8） |

---

## 7. 本轮修的真 bug（先红后绿）

| # | 位置 | 现象 | 根因 |
|---|---|---|---|
| 1 | `native/common/src/input/input_pipeline.cpp` `DeliverPendingMove` | 远端点什么都没反应 | 读的是 **`x`/`y`**（schema 里标了 DEPRECATED 的物理像素字段，所有生产者都不写），而线上坐标是 `x_norm`/`y_norm`。`x/y` 恒为 0 → 每次绝对移动都注入到屏幕左上角 `(0,0)`。`echo-only` 不经过注入后端，所以这条一直没暴露 |
| 2 | `apps/android/app/src/main/java/com/nycdesk/app/view/InputPadView.kt` | 在采集板上竖直拖动时光标只挪一下、页面反而滚动 | 未对父容器 `requestDisallowInterceptTouchEvent(true)`，ScrollView 抢走了手势 |
| 3 | `apps/android/app/src/main/java/com/nycdesk/app/MainActivity.kt` | **无法**拖动窗口/拖选文本 | 手势层把「拖动」定义成「只移动光标」，左键没有任何按住的手段。新增「按住左键」锁存开关（不动既有手势语义） |

对应单测夹具也修了：`tests/native/input_pipeline_test.cpp` 的 `MakeMove` 原来写 `in.x/in.y`，
和实现错在同一个假设上 —— 所以单测全绿、真机全废。`native/client/main.cpp` 的 `--input-selftest`
生产者同样是写 `x/y`，一并改成 `x_norm/y_norm`（否则修好消费者后它自己的回环断言也跟着错）。
**该入口已于 2026-12-01 整条删除**（它会往当前前台窗口打一个真实的 `A`）；本轮留下的判据是
「坐标生产端与消费端同口径」，现在由 `tests/native/input_pipeline_test.cpp` 与
`--input-script` + `host --echo-input --echo-only` 的回放承担，规则见 `docs/test-injection-gate.md`。

---

## 8. 调试变体注入口（为什么必须有，以及它替换了什么）

`apps/android/app/src/debug/java/com/nycdesk/app/DebugGestureProbe.kt`（2026-12-10 起在 **debug 源集**：
release 构建编的是 `src/release/.../DebugGestureProbe.kt` 的空实现，生产二进制里根本没有这条路径；
`attach()` 里另有一道 `ApplicationInfo.FLAG_DEBUGGABLE` 判断，两者都是"不存在"而不是"存在但关着"）。
为什么不在 `src/main`：那是平台目录，655 行 adb 注入口占着平台 LOC 预算，而它一行都不属于产品路径。

它只做两件系统层面无法从 adb 表达的事：

| 广播 | 被替换的部分 | **没有**被替换的部分（产品链路） |
|---|---|---|
| `--es gesture scroll --ei dy N` | 两根手指 | 真实的多指 `MotionEvent` → `InputPadView` → `TouchGestureTracker`（判定滚动还是捏合）→ 归一化 → 发 `MouseWheel` |
| `--es gesture type --es text ...` | 手指敲软键盘 / 系统输入法 | 键盘面板 `EditText` 文本变化 → `TextWatcher` → 本地草稿（COL-265 起**不再逐字符发送**） |
| `--es gesture send` | 点面板上的「发送」 | 本地草稿 → `KeyboardComposer` 按字符顺序切块 → `TextDiffPlanner` → `session.input`（ASCII 扫描码）/ `session.text` |

为什么不能不用它：`adb shell input` 只发单指；本机无 root，`sendevent` 写 `/dev/input` 被 SELinux 拒绝；
instrumentation 在这台机器上起不来（`NYCD-16` 已记录）。而 `adb shell input text` 在这个 ROM 上会
丢字符、并被搜狗输入法组合态吞掉 —— 那是输入法的问题，不是产品链路的问题。

同理，目标窗口的「拖拽区」做成客户区顶部 120px（`WM_NCHITTEST` 返回 `HTCAPTION`）：系统标题栏
只有 ~31px，而远端归一坐标映射到 1080 行像素时 31px 只占 `y_norm` 0..287，触摸滑动最后一步常差
一个插值步（~20px），点击就掉进客户区、窗口不动。120px 仍然是**真的**标题栏拖拽（`WM_NCLBUTTONDOWN`），
只是判据宽一点。

---

## 9. 未覆盖 / 已知限制

| 项 | 原因 |
|---|---|
| 手机发出 → host 生效 的单程时间 | 见 §5，需要协议回推（`input_ack`） |
| 真人双指滑动 / 真人软键盘 | 见 §8；已用进程内真实 `MotionEvent` / 真实 `TextWatcher` 覆盖语义，但「真人手感」未验 |
| 中文/emoji 文本通道 | 本轮只验 ASCII（验收要求）；`session.text` 有既有单测覆盖，未在真机端到端验 |
| Ctrl/Alt 组合键与长按连发 | 明确不在本线程范围（另派） |
| 桌面 Flutter 壳的注入 | 不在本线程范围（`apps/desktop_ui` 另有线程）；且 `native/ffi/nycdesk_ffi.cpp` 目前硬编码 `echo_only = true`，桌面壳路径当前**不具备**注入能力 |
| 多屏 | 本机只有一块屏（1920×1080），`display_id` 恒 0 |
