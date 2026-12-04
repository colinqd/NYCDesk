# NYCD-140 — Windows 桌面主控端「打开被控端摄像头」按钮

## Outcome

主控端现在真的能打开对端摄像头：按钮出现在控制面板里、点下去会发 `session.camera_start`、
小窗显示对端画面、关窗发 `camera_stop`；对端未授权时显示「对方未允许打开摄像头」且不自动重试。
被控端（桌面 App）新增「允许远程查看本机摄像头」开关，默认关，打开才给宿主传 `--allow-camera`。
任务书的前提「用现有的 FFI 通道」是错的 —— C ABI 里没有摄像头，本批把 FFI 抬到 v1.20（纯追加）。
真机 + 真摄像头未验（DEFERRED，§6）。

## PR

无（按 CREW：不 push、不开 PR）。分支 `feat/desktop-camera-toggle`，head `ea2ad0a0`
（基 `54366d0a`；main 已被别的批推进到 `296b59f5`，合并时按当前 main 解冲突）。
改动 28 个文件、+2232/−46，清单见 §2。

## Needs

1. 用户按 §6 的三步自己验一遍真机（桌面主控 → 真实被控机摄像头，以及关窗后设备释放）。
2. 合并者决定：`dup_baseline.json` 需要按规矩刷新（本轮 digest `0d1c2580b3a8` 与基线不同，
   门禁判 stale 不报警；红线禁止我在本批动它）。headroom 578，够用但不宽裕。

## Cost

一轮实施：MinGW 构建 3 次、MSVC 零告警构建 4 次、flutter 全量 3 次（每次约 1~2.5 分钟）、
门禁 2 次、端到端 3 次（合成摄像头，共 ~40 秒会话）。最大的一笔是**发现前提错误**后的返工：
先按"只补 Dart 接线"读了一圈才发现 FFI 没有入口，于是重排为「共用层 → FFI → Dart」。
没有跑 Android（不在本批范围）。

## Lesson

**「下层都有」不等于「这条路上有」。** 协议、宿主、客户端会话层三处都有摄像头，于是任务书
和后来的人都会以为只差一行接线；而真正缺的是 C ABI —— 桌面壳唯一说话的那一层。
同一类病在 `bindPeer` 上又出现一次（状态机有、接线没有），是被一条端到端用例抓出来的。
以后判「某功能是否接通」只认一条：**有没有一条用例从用户动作开始、跨过进程边界、看到对端的效果**。
`grep` 到零件齐全不算。


> 基线 main `54366d0a`，分支 `feat/desktop-camera-toggle`。任务书里的三条"现状"我逐条复核过，
> **有一条是错的**（§1.2），它决定了这批活的实际范围。

## 0. 结论（先说重要的）

1. **任务书说「用现有的 FFI 通道发 camera_start/camera_stop」——这条 FFI 通道不存在。**
   `grep -i camera native/ffi/*` 在改动前**零命中**：协议（schema_rev 21）、宿主侧
   （`camera_session.cpp`、`camera_mf.cpp`）、客户端会话层（`client_runner` 的
   `request_camera` + 独立解码器 + `stream_id==1` 分支）全都齐了，**唯独 C ABI 没有一行摄像头入口**，
   而桌面壳只通过 C ABI 说话。所以「按钮不显示」有两层原因：Dart 侧没传网关（任务书说的），
   **以及网关就算传了也没有后端可调**。
2. 因此本批把 FFI 抬到 **v1.20**（纯追加：8 个导出 + 2 个事件，老导出/老事件一个字节没动），
   再把 Dart 网关接到这条真实通道上。**没有改协议、没有改 schema_rev（仍是 22）、没有新环境变量。**
3. 端到端自验通过（合成摄像头、本机回环、独立身份目录、非 7812 端口）：
   `camera_start → camera_list allowed=1 → camera_state Streaming → 解码出 5 帧（3780 字节）
   → camera_stop → 宿主 camera_state Stopped`，两侧日志都在 §5.4。
4. **真机 + 真摄像头那一步是 DEFERRED**（§6），因为要用户自己在自己的机器上点：
   抢他的前台窗口去驱动桌面 App 是 CREW 明令禁止的。

## 1. 复核任务书的三条现状

### 1.1 「协议与宿主侧已经通了」——成立

- `native/common/src/session/camera_session.cpp`、`native/win_media/camera_mf.cpp` 都在；
- 宿主 `--allow-camera` 是唯一放行入口：`native/host/main.cpp:840`，未授权时
  `main.cpp:1340` 打 `camera_authorization=denied reason=no-allow-camera`，会话层回 `Denied`
  （`camera_session.cpp:112`，错误码 `CAMERA_DENIED`，注释明写"不许按可重试处理"）；
- 第二路流按 `MediaHeader.stream_id == 1` 分流，客户端用**独立解码器**
  （`client_runner.cpp:1136` 起），混用会让两路互相顶掉参考帧。

### 1.2 「用现有的 FFI 通道」——**不成立**

改动前 `grep -i camera native/ffi/nycdesk_ffi.h native/ffi/nycdesk_ffi.cpp apps/desktop_ui/lib/native/ffi.dart`
**零命中**。`ClientConfig` 里那组摄像头字段（`request_camera` / `camera_frames` /
`save_camera_frame` / `on_camera_frame`）**没有任何调用方设置过**：既没有 FFI 入口，CLI 也没有
`--camera*` 参数。也就是说"主控端能看对端摄像头"在这条产品路径上完全没接通，
连一条端到端用例都写不出来。

### 1.3 「UI 有窗口和状态机但没接线」——成立，而且不止一处

- `session_shell_page.dart:186` 是 `widget.cameraGateway ?? const UnavailableCameraGateway()`，
  全仓库没有一处给 `cameraGateway` 传值 → `available=false` → 入口隐藏。**这是任务书说的那条。**
- 还有一条它没提到：`CameraController.bindPeer()` 在生产路径上**也没人调用**，
  所以窗口标题永远是"远端摄像头"而不是"DESKTOP-X 的摄像头"。
  这是我在写用例时被抓出来的（§4.3 红证据 H2），已补在 `session_shell_page.dart:315`。
- 控制面板里那个 `SwitchListTile` 只有三种文案（未接入 / 正在看 / 打开），
  `denied` 与 `failed` 在面板上看不出区别 —— 与 `camera_window.dart` 的注释契约（"denied 与 failed 必须分开"）不一致。

## 2. 改了什么（文件:行号）

### 2.1 共用层：请求从 UI 线程进会话线程

| 位置 | 改动 |
|---|---|
| `native/common/include/nycdesk/session/client_runner.hpp:276` | `CameraRequest` + `CameraControl`：UI 线程登记、会话线程取走，与 `DisplayTarget` 同形（同一把锁里写参数与"待发送"标志，避免拿到上一次的参数） |
| 同上 `:466` | `ClientConfig::camera_control`：非空时**建解码器但不自动起流**（起流是按钮的事） |
| `native/common/src/session/client_runner.cpp:244` | 解码器创建条件 `request_camera \|\| camera_control != nullptr`（CLI 行为不变） |
| 同上 `:1044-1090` | 每拍泵出起/停请求；通道忙则 `MarkPending` 下一拍重发；解码器懒创建（建不出来也打印原因） |
| 同上 `:245 / :833 / :1176` | `camera_finished`：CLI 收满 N 帧摄像头帧时**主循环**收工（只 break 内层排空循环永远退不出去） |
| 同上 `:1546` | `--camera-frames` 也进视频接收路径 |
| `native/client/main.cpp:900-940` | 新增 `--camera / --camera-id / --camera-size / --camera-fps / --camera-kbps / --camera-frames / --save-camera-frame`。**理由**：`ClientConfig` 那组字段本来就是为"证明画面真的出来了"准备的，却一直没入口；没有它，这条链连端到端验证都做不了 |

### 2.2 FFI v1.20（纯追加）

| 位置 | 改动 |
|---|---|
| `native/ffi/nycdesk_ffi.h:30 / :48` | `VERSION_MINOR = 20`、`ABI = 0x00010014`，changelog 新增 v1.20 一行 |
| 同上 `:522-578` | 事件 `CAMERA_STATE(11)` / `CAMERA_FRAME_READY(12)`；状态码 `OFF/STARTING/STREAMING/DENIED/ERROR`；`NycdeskCameraStatus` 快照；8 个导出 |
| `native/ffi/nycdesk_ffi.cpp:140-160` | `State` 增加：`camera_control`、**独立的** `camera_renderer`、状态快照、帧计数、两个事件 payload 缓冲 |
| 同上 `:490-505` | 常驻会话挂 `CameraControl`；新会话清上一次的摄像头状态（否则"没起流却显示正在看"） |
| 同上 `:556` | `on_camera_state`：把它翻成 FFI 状态码并发事件；`denied` / `error` 保持两种 |
| 同上 `:598` | `on_camera_frame`：Present 进**摄像头那块**纹理并计数（与桌面纹理分开，§3.7c 写了为什么） |
| 同上 `:986` | `OnCameraFrameReady`：摄像头纹理落帧 → `CAMERA_FRAME_READY` |
| 同上 `:1962-2160` | 8 个导出：`available / start / stop / status / message / texture_create / texture_shared_handle / texture_release` |
| `native/win_media/tests/ffi_smoke_test.cpp:586` | 新段 7b：无常驻会话时 `available=0`、`start/stop=UNSUPPORTED`、状态 `OFF`、非法尺寸当场拒、句柄 0、`release` 幂等；ABI/版本断言改到 1.20 |
| `docs/desktop-ffi-v1.md:426` | 新 §3.7c 摄像头：事件语义表、边界、两块纹理的理由 |

**协议本身没动**：`python protocol/codegen/gen.py --check` → 12 文件 up to date（schema_rev=22）。

### 2.3 Dart：网关、接线、按钮

| 位置 | 改动 |
|---|---|
| `apps/desktop_ui/lib/native/ffi.dart:60-75 / :243 / :1315-1400` | 事件与状态常量、`NycdeskCameraStatus`、`CameraStatusSnapshot`；整组符号一起绑（半套符号 = "点了没反应"，比没有入口更糟） |
| `apps/desktop_ui/lib/native/desktop_native.dart:322-370` | 新接口 `CameraChannel` + `CameraStateEvent`；`FfiDesktopNative` 实现它（单独一条接口而不是塞进 `DesktopNative`：老 DLL 只有前者，且 `implements` 不继承默认实现） |
| `apps/desktop_ui/lib/src/camera/camera_ffi_gateway.dart`（新） | `FfiCameraGateway`：`start()` 入队并**等到** streaming/denied/error（12 s 超时）；`stop()` 入队 + 注销并释放纹理；不自动重试；纹理注册失败时不摆假画面 |
| `apps/desktop_ui/lib/src/camera/camera_window.dart:32 / :245-270` | 新接口 `CameraTextureSource`（`textureId` 可听）；小窗 `on` 态有纹理画 `Texture`，没有就显示占位说明 |
| `apps/desktop_ui/lib/src/session/control_panel.dart:580-620` | 摄像头入口从开关改成**写明动作的按钮** + 状态行（`controlPanelCameraStatus`）：打开对端摄像头 / 正在启动… / 正在看… / 对方未允许打开摄像头 / 打开失败，可以再试一次；不可用时按钮禁用并写"本版本未接入摄像头后端" |
| `apps/desktop_ui/lib/src/session/session_shell_page.dart:315` | `_camera.bindPeer(session.deviceName)`：窗口标题终于能写清是谁的摄像头 |
| `apps/desktop_ui/lib/src/platform/platform_gateway.dart:56`、`main.dart:289/378/438/450`、`app_shell.dart:90/307`、`pairing_page.dart:554` | 把网关一路传到会话页（**这就是任务书要的那段接线**） |
| `apps/desktop_ui/lib/src/settings/desktop_settings.dart:206/245/283/310/325/366` | `allowRemoteCamera`，**默认 false**，落盘键 `allow_remote_camera`；读不懂的值回落 false（绝不把"读不懂"当成"同意"） |
| `apps/desktop_ui/lib/src/controlled/controlled_host.dart:373-377` | 打开时给宿主加 `--allow-camera`（唯一放行入口，默认不加） |
| `apps/desktop_ui/lib/src/settings/settings_page.dart:1146` | 设置页开关：「允许远程查看本机摄像头」+ 一句"开启等于允许对端打开并看你这台电脑的摄像头。默认关闭" |

## 3. 根因（为什么以前是"有功能没按钮"）

- **表象**：控制面板没有摄像头入口。
- **第一层**：`SessionShellPage` 的 `cameraGateway` 从没有调用方传值 → `UnavailableCameraGateway`
  → `available=false` → 面板按契约隐藏入口。这一层是任务书找到的。
- **第二层（真正的根因）**：**C ABI 里压根没有摄像头**。所以任何"Dart 侧补个网关"的修法都只能
  得到一个 `available=true` 但 `start()` 必然失败的按钮 —— 那正是 `camera_window.dart` 注释里
  禁止的东西（"不显示一个永远失败的按钮"）。这也解释了为什么下层测试全绿而功能不存在：
  被测的是状态机与假网关，**没有任何一条用例跨过 FFI**。
- **为什么以前的修法没碰到它**：NYCD-75 把"摄像头 id 重排 + 客户端 abort"当作摄像头的收口，
  而那份工作只覆盖到 `native/client` 与 common；FFI 与 Dart 之间的这一段从来没被赋给谁。
  `ClientConfig` 里那组字段甚至写好了"CLI 验收靠它证明画面真的出来了"的注释，却没有 CLI 参数。
- **顺带**：`bindPeer` 与"denied/failed 在面板上分不开"是同一类问题——契约写在注释里，
  没有一条用例或接线去落实它。

## 4. 测试与红证据

### 4.1 新增用例（19 条）

| 文件 | 条数 | 覆盖 |
|---|---|---|
| `apps/desktop_ui/test/camera_ffi_gateway_test.dart` | 8 | start 发出 camera_start；streaming 后建纹理/注册/markFrame；denied 抛 `CameraDeniedException` 且 `starts==1`；error 与 denied 分开；超时；stop 发 camera_stop + 注销/释放；起流被拒立刻报错；会话未建立时不发请求 |
| `apps/desktop_ui/test/camera_entry_wiring_test.dart` | 8 | 接网关后入口出现；没网关时写"未接入"且按钮禁用；点按钮触发 start 并开窗；denied 显示拒绝且不重试；关窗触发 stop 且状态回到可开；失败时状态行说失败；无纹理显示占位；有纹理画 Texture |
| `apps/desktop_ui/test/controlled_host_arguments_test.dart` | 3 | 默认不传 `--allow-camera`；打开才传；设置落盘/读回（默认关、脏值回落关） |
| `tests/native/input_injector_test.cpp` | 4 | `CameraControl`：初始无请求；连点只发最新一次；stop 覆盖待发 start；发送失败后重排 |

夹具：`apps/desktop_ui/test/support/camera_fakes.dart`（假通道 + 假网关 + 记录型纹理注册器），
`session_page.dart` 的 `pumpSessionShellPage` 增加 `cameraGateway` 参数（复用既有骨架，不另写一份）。

### 4.2 绿

| 命令 | 结果 |
|---|---|
| `cd apps/desktop_ui && flutter analyze` | No issues found! |
| `cd apps/desktop_ui && flutter test -j 1` | **628 通过 / 2 跳过**（基线 609/2 + 新增 19），0 失败 |
| `cd native && cmake --build --preset common-mingw-debug` + `nycdesk_tests.exe` | **652 用例，0 失败**（基线 648 + 新增 4）；新用例名逐条出现在输出里：`camera_control_has_no_request_until_requested` / `camera_control_start_carries_latest_request` / `camera_control_stop_overrides_pending_start` / `camera_control_requeue_after_send_failure` |
| MSVC `tools/build/build_win_media.sh` | **PASS，/W4 /WX 零告警** |
| `ctest`（D:/CapyData/build/nycd140/win_media） | **28/28 passed**（含带新 7b 段的 `ffi_smoke`） |
| `python tools/ci/runall.py` | **10/10 PASS**；dup ratio **0.014453**、cap 15869、**headroom 578**、input_digest `0d1c2580b3a8`（与基线 `d34b4127f490` 不同 → ratchet 判 stale，本轮不报警；按红线**没有**改 `dup_baseline.json`） |
| `python tools/ci/runall.py --selftest` | **44/44** |
| `python protocol/codegen/gen.py --check` | 12 file(s) up to date（schema_rev=22，messages=49，errors=31） |

> 说明：`reports/stage-b-metrics.md` 被 `metrics` 门禁重算（复用率 69.2% → 69.4%），随代码一起提交，
> 与前几批的做法一致。

### 4.3 红证据（每条新断言都实际红过）

| # | 做了什么输入 | 观察到的红 |
|---|---|---|
| R1 | `session_shell_page.dart:186` 改回 `const UnavailableCameraGateway()`（= 恢复"没接线"） | `camera_entry_wiring_test.dart` **5 条红**：`接入网关后控制面板出现摄像头入口`、`点「打开摄像头」触发 start…`、`对方拒绝时…`、`关窗触发 stop…`、`起流失败时…` |
| R2 | `CameraController.start()` 里把 `CameraDeniedException` 归到 `failed` | **1 条红**：`对方拒绝时显示拒绝文案，且不会自己重试` |
| R3 | `CameraWindow._close()` 不再调 `stop()` | **1 条红**：`关窗触发 stop（否则用户以为关了，其实摄像头还开着）` |
| R4 | 网关在 denied 分支里再调一次 `cameraStart`（伪造"自动重试"） | **1 条红**：`denied 抛出 CameraDeniedException，且不会自动重试` —— `Expected: <1> Actual: <2>` |
| H1 | （修复前）面板只看 `on = on\|\|starting` | 面板上 denied 与 failed 同文案 → 新状态行断言写不出来，改成状态行后才成立 |
| H2 | （修复前）`CameraWindow` 标题 | `Expected: 'DESKTOP-ABC 的摄像头' Actual: '远端摄像头'` —— 接线用例当场抓到 `bindPeer` 从未被调用 |

四条变异都在跑完立刻还原，最后的绿是还原后重跑的（§4.2 的数字就是最后那一轮）。

## 5. 端到端自验（能自己验的部分）

### 5.1 环境

```
宿主：D:/CapyData/build/nycd140/win_media/nycdesk_host.exe   （54366d0a + 本批改动，MSVC 构建）
客户端：同目录 nycdesk_client.exe
参数：--profile test --identity-dir D:/CapyData/build/nycd140/e2e/ident3
      --listen 127.0.0.1:17843（非 7812） --video --fps 15 --allow-camera --camera-synthetic
      --require-code 864209
```
`--camera-synthetic` 是**产品自带**的合成摄像头后端（`camera_synthetic.cpp`，只在显式加这个参数时创建），
所以这一轮验的是"协议 + 宿主 + 客户端解码"这条链，**不是**真实摄像头（见 §6）。

### 5.2 客户端（`client2.log`）

```
camera_start_sent camera_id= width=640 height=480 fps=15 kbps=800
camera_list allowed=1 cameras=1
camera_device id=synthetic:pattern name=Synthetic camera (NYCDesk) formats=3
camera_state state=Streaming camera_id=synthetic:pattern error= width=640 height=480 fps=15 kbps=800
camera_rx frames=5 bytes=3780 first_frame_ms=182 decode_errors=0 state=Streaming width=640 height=480 fps=15 kbps=800
```

### 5.3 宿主（`host2.log`）

```
camera_backend ok=1 synthetic=1
camera_request camera_id= width=640 height=480 fps=15 kbps=800 allow=1
camera_state state=Streaming camera_id=synthetic:pattern
camera_encoder ok=1 size=640x480 fps=15 kbps=800 encoder=mf_software
camera_tx frames=7 bytes=4027 keyframes=1 dropped_stale=0 send_failures=0 state=Stopped
camera_stop camera_id=synthetic:pattern detail=client closing
camera_state state=Stopped camera_id=synthetic:pattern
```

**通到哪一跳**：`camera_start` 发出 → 宿主授权判定 `allow=1` → 合成设备枚举 → MF 编码
（`camera_encoder ok=1`，7 帧 4027 字节，含 1 个关键帧）→ `stream_id=1` 分片 → 客户端**独立解码器**
解出 5 帧（3780 字节，首帧 182 ms）→ 客户端退出前发 `camera_stop`（`detail=client closing`）→
宿主回 `Stopped` 并释放设备。
**没通到的**：FFI/Dart 那一段（这一轮用 CLI 跑，不走 FFI）与真实摄像头像素（合成后端）。

### 5.4 denied 路径（第二个宿主，**不带** `--allow-camera`）

宿主：`camera_authorization=denied reason=no-allow-camera`（端口 17842）
客户端：
```
camera_state state=Denied camera_id= error=CAMERA_DENIED width=640 height=480 fps=15 kbps=800
camera_rx frames=0 bytes=0 first_frame_ms=0 decode_errors=0 state=Denied
```
即"对面拒绝"在线上是一个**具名状态**，不是超时、也不是断线。

### 5.5 首帧落盘（证明解码出了像素）

`cam1.bmp`：`BM`，1228854 字节，640×480，32bpp，采样 200000 字节里 9 种取值全部非零 —— 不是全黑。
转出的 `cam1.png` 在报告附件里。

### 5.6 收工

两个宿主都在会话结束后自行退出（`tasklist` 只剩用户自己安装的 `nycdesk_desktop_ui.exe`，
17841–17843 只剩 TIME_WAIT）。**没有残留进程、没有动用户 7812 的宿主与已安装目录。**

## 6. DEFERRED：真机 + 真摄像头（要用户自己点）

以下**没有验证**，也不打算用 widget 测试或 CLI 冒充：

1. **DEMO-D1：桌面 App 作主控端看一台真实机器的摄像头。**
   用户操作（三步）：
   1) 被控机：设置 → 高级 → 被控端参数 → 打开「允许远程查看本机摄像头」，保存后重新点「允许被控」；
   2) 主控机：连上后默认链路是 TLS + SRP，随后按 ESC；打开右侧新按钮「打开摄像头」，
      5 秒内在会话里出现小窗（标题应为「<被控机名> 的摄像头」），小窗里有画面；
   3) 被控机：等 ≥10 帧后点小窗右上角 ×，被控机宿主日志应出现
      `camera_stop … detail=client closing` 与 `camera_state state=Stopped`，
      且被控机摄像头指示灯熄灭。
2. **DEMO-D2：真实摄像头首帧延迟与分辨率夹取。** 上面流程里小窗里的画面比例与
   宿主 `camera_encoder size=` 行一致；首帧延迟用宿主/客户端日志时间差读。
3. **DEMO-D3：对端关掉「允许远程查看本机摄像头」后重连**，主控端点按钮应看到
   「对方未允许打开摄像头」，且**不会自己再试**（等 30 秒，客户端日志里 `camera_start` 只出现一次）。

> 为什么不当场做：驱动桌面 App 需要抢用户当前的前台窗口（CREW「取证工具的生存期 = 取证动作本身」
> 与「绝不向用户真实桌面注入输入」），而且真实摄像头会采集用户环境画面。

## 7. 没做 / 边界

- **没做**：摄像头设备选择 UI（协议有 `camera_list`，本批一律发空 id 让被控端选第一台）；
  画面尺寸/帧率的用户可调（固定 640×480@15/800kbps）；Linux 主控端画面（没有共享纹理，
  `cameraTextureSharedHandle==0` 时日志写明"本平台暂无画面通道"并显示占位）。
- **Linux**：`nycdesk_camera_*` 的控制面是平台无关的，但**画面**只走共享纹理；
  Linux 桌面主控这一轮没验证，也没自称支持。
- 没有 push、没有开 PR、没有合分支；没有改 `dup_baseline.json` / `rules.lock.json`；
  没有 `worktree prune`；没有新环境变量。

## 8. 复核者可以直接跑的三条

```bash
cd apps/desktop_ui && flutter analyze && flutter test -j 1 test/camera_entry_wiring_test.dart test/camera_ffi_gateway_test.dart
cd native && cmake --build --preset common-mingw-debug && ./../build/ci/common-mingw-debug/nycdesk_tests.exe | tail -2
python tools/ci/runall.py && python tools/ci/runall.py --selftest | tail -1 && python protocol/codegen/gen.py --check
```
