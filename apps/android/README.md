# apps/android — Android 主控端（纯 Kotlin 原生 View）

**完成度与测试数字只看 [`DOC/STATUS.md`](../../DOC/STATUS.md) §1「Android」与 §2**；
本文件写这个模块的结构、链路与联调方式，不复制状态。下面「已实现」指代码里有这条路径，
不等于本轮跑过——跑没跑、什么时候跑的，以 STATUS 表为准。

工程是标准 Gradle + Kotlin 原生 View（`app/`），包名 `com.nycdesk.app`，
`compileSdk=34` / `minSdk=24` / `targetSdk=34`。不是 Flutter 工程；不加载 native 库、不做 JNI。

## 已实现的真实链路

1. **信令握手**：`net/SignalingClient.kt` —— TCP + TLS 1.3 + devcert CA 链校验 + 叶子 SPKI SHA-256 pin
   （`net/TlsPin.kt`，pin 值来自 `server/signaling/cmd/devcert` 的 `server.pin`）。NDJSON 信封
   `{"id":...,"body":{...}}` 与服务端 `internal/app.Envelope` / `internal/wire` 对齐。
2. **配对**：`ping/ping_reply`（nonce 回显确认协议口径）→ `lookup(6 位配对码)` 拿 `lookup_reply.candidates`。
3. **输入发送**：`net/SessionClient.kt` 连 candidate 的 P2P TCP 通道，按 `native/common/transport/framing.hpp`
   的 `[u32 LE 长度][裸 JSON]` 帧发 `session.input`；坐标来自 `InputPadView` → `input/InputMapper`（0..10000），
   与协议 `x_norm`/`y_norm` 同口径；`ReleaseAll` 在抬起时发送。发送在单线程后台执行（UI 线程写 socket 会
   触发 `NetworkOnMainThreadException`），echo 回环读也在后台线程。
   - **会话层是裸 JSON（无 `{id,body}` 信封）**，与 native `codec::EncodeInput` 逐字段对齐；
     第一版曾错用信封导致 input 被对端丢弃（只靠 release_all 兜底），已修正为真机 `input_rx` 可见。
   - 输入类型齐全：`mouseMove`（绝对坐标）/`mouseButton`（左/右/中/X1/X2 down+up）/`mouseWheel`/`mouseRelative`/`releaseAll`，
     字段口径对齐 `protocol.toml [session.input]`。
4. **SRP-6a 会话握手（可选，纯 Kotlin）**：`crypto/Srp6a.kt` 用 `java.math.BigInteger` 实现 RFC5054-2048/SHA-256
   客户端（k/x/u/S/M1/M2），`net/SessionClient.kt::srpHandshake` 在同一 P2P 连接上跑
   `hello → auth_challenge → auth_response → start(M2 校验)`，只有验过 M2 才进入输入路径。
   - 仅当 intent 带 `srp_code`（对端开了 `--require-code`）才握手；走信令的默认路径不握手（配对码只做 lookup，
     与 `native/client/main.cpp:536-539` 口径一致）。
   - 真机与 native C++ host 双向互操作通过：正确口令打印 `srp_ok`、错误口令 `AUTH_FAILED` 且不进入会话。
   - RFC5054 附录 B 向量（SHA-1/1024）单测逐位复现 k/x/v/A/B/u/S 七项。
5. **画面解码上屏（已实现）**：媒体帧与输入 echo 走**同一条明文 TCP**，按首字节分流（`{`=JSON / `0x02`=媒体）。
   - `media/MediaHeader.kt`：20B 小端头解析（version/kind/flags/frame_id/frag_index/frag_total/timestamp_ms/stream_id/display_id）。
   - `media/VideoFrameAssembler.kt`：按 frame_id 分组、frag_index 归位、**frag_total 收齐成帧（不看 EndOfFrame）**、
     stream_id∈{0,1} 过滤、120ms 超时、frag_total 突变重置。
   - `media/VideoDecoder.kt`：`MediaCodec(video/avc)` 整帧 Annex-B 输出到 Surface，PTS=timestamp_ms*1000，
     后台单线程；首帧真正上屏才撤掉 PARTIAL 文案（此前保持 PARTIAL，不伪造成功）。
   - 真机验证：host `--video --stimulus-bmp` 持续推 271 帧，App 收 270 完整帧 / 丢弃 0，画面图案正确上屏（见证据目录）。
   - **画面几何（letterbox + 本地缩放）**：`view/LetterboxFit.kt` 算「画面内容矩形」，
     `view/RemoteViewport.kt` 在其上叠加缩放（0.5–4x，锚点为双指中心），两者都是纯 Kotlin、有 JVM 单测。
     **画面与输入面是同一块**：会话层是一块铺满屏幕的 `stage`，视频 Surface 按内容矩形摆在它里面
     （黑边留在 stage 底色上），`view/InputPadView` 是压在它上面的**透明**触摸层，两者共用同一个
     `viewport`；黑边内的触摸夹到画面边缘而不是丢弃。没有独立的输入板框与边距。
     转屏走 `configChanges`（不重建 Activity，会话不断），`onConfigurationChanged` 重算几何与相对位移增益；
     进会话自动沉浸式全屏（`FLAG_FULLSCREEN` + legacy flags + `WindowInsetsController` + cutout
     `shortEdges`，缺 cutout 那条时刘海屏顶部会留 84px 黑条），退出会话恢复。
   - **单指语义**（`input/PointerMotion.kt`，纯 Kotlin + JVM 单测）：默认**绝对定位**——指尖位置直接
     映射成远端落点（按住左键时即为拖动）；「触摸板」档为相对位移，带**误差扩散**（亚像素余量留到下一帧，
     慢速移动不会整段丢失）。**单指永远驱动远端光标**（放大态也一样），视口平移并入双指手势
     （放大态双指拖 = 平移视口，1x = 滚远端页面），没有按缩放态分流单指的路由策略。
     **按住即拖**：按下后停住超过 400ms 只记意图不发键——抬手 = 右键单击，越 12dp 移动 = 补左键按下 +
     位移流 + 抬手补抬起；左键锁存开关保留且优先。
   - **真实帧尺寸**：`media/VideoSize.kt` 从 `MediaCodec.INFO_OUTPUT_FORMAT_CHANGED` 的 `KEY_WIDTH/HEIGHT`
     与 crop rect（右/下边界**含**，`w = crop-right - crop-left + 1`）解出可见尺寸，喂给上面的几何。
     configure 时填的 1920×1080 只是缓冲分配提示，不是尺寸事实源。
   - 双指手势优先级：第二根手指落下后先进「未定性」，**间距先越过 24dp → 捏合缩放；中点先越过 12dp →
     滚轮**，定性后锁死到全部抬起（两者同时越阈值按捏合处理）。
6. **被控端**：仅置灰相机图标 + "暂未开发"，零捕获/注入代码（用户指令）。
7. **失败处理**：pin 不匹配 / 配对失败 / 网络异常 / SRP 失败 / 解码异常一律写入 `errorText`，不显示假的"已连接"。
   "界面预览（模拟）"始终标注为模拟，不建连接、不发包。

## 关键文件

```
app/src/main/java/com/nycdesk/app/
├── MainActivity.kt                 UI + 连接编排（后台握手、失败如实上报）
├── protocol/Json.kt                最小 JSON 编解码（纯 Kotlin，无第三方依赖）
├── protocol/Base64.kt              最小 Base64 编解码（SRP bytes 字段，minSdk 24 兼容）
├── protocol/Msg.kt                 MsgID / 信封 / 裸 JSON 输入消息 / reply 解析
├── crypto/Srp6a.kt                 SRP-6a 客户端（BigInteger，RFC5054-2048/SHA-256）
├── media/MediaHeader.kt            20B 小端媒体头解析 + 首字节判别
├── media/VideoFrameAssembler.kt    分片归位/成帧/超时/流过滤（纯 Kotlin）
├── media/VideoDecoder.kt           MediaCodec(video/avc) 解码上屏（后台线程）
├── media/VideoSize.kt              从 format 宽高 + crop rect 解出可见尺寸（纯 Kotlin）
├── net/Framing.kt                  [u32 LE][payload] 帧 + 增量 FrameReader
├── net/ServerBook.kt               信令服务器列表（名称 / 地址 / 服务端 pin / 最近使用）
├── net/ServerListModel.kt          列表该显示什么、「缺 pin 不能选」的唯一判据
├── net/TlsPin.kt                   devcert pin/CA + 链校验 & pin 固定 TrustManager
├── net/SignalingClient.kt          TLS1.3+NDJSON 信令握手
├── net/SessionClient.kt            P2P 混流：裸 JSON 输入/echo + 媒体分流 + 可选 SRP 握手
├── input/InputMapper.kt            纯 Kotlin 坐标归一化（0..10000）
├── view/LetterboxFit.kt            画面内容矩形（letterbox contain + 落点归一化，纯 Kotlin）
├── view/RemoteViewport.kt          画面几何状态：宽高比 + 本地缩放 + 归一化锚点（纯 Kotlin）
└── view/InputPadView.kt            触摸采集 + 手势判定接线 + 归一化回调
```

## 构建与测试

```bash
cd apps/android
./gradlew :app:assembleDebug :app:testDebugUnitTest --offline --no-daemon
# APK: app/build/outputs/apk/debug/app-debug.apk
```

JVM 单测覆盖 `InputMapper`、`Json`、`Base64`、`Msg`、`Framing`、`Srp6a`（RFC5054 向量）、
`VideoFrameAssembler`（完整帧/乱序/幂等/突变/超时/流过滤）、`VideoSize`（crop 闭区间/越界回退）、
`LetterboxFit`（contain/落点夹取/正反算互逆）、`RemoteViewport`（缩放锚点不漂移/倍数夹取/换分辨率）、
`TouchGestureTracker`（tap/长按/拖动/滚轮/捏合与优先级锁），不依赖 Android 框架。
**用例数与最近一次结果见 [`DOC/STATUS.md`](../../DOC/STATUS.md) §2**（必须带 `--rerun-tasks`，否则
`FROM-CACHE` 会给出「构建成功但一条没跑」的假绿）。

画面几何与缩放的**真机目测**（变形、黑边、落点准星、捏合手感）尚未验证——本批只保证 JVM 层的几何正确性。

## 真机联调（可选）

信令服务器只在**服务器列表**里维护（`net/ServerBook.kt`）：每台一条 `名称 / 地址 / 服务端 pin`，
选中即用它连接；没有 pin 的那台可以保存，但会被拒绝选中并提示「这台服务器没有 pin，无法校验
服务端身份」（判据见 `net/ServerListModel.kt`）——**连接串里临时粘的地址也一样**，没有身份就不发
请求（与桌面端同一口径）。连接页「详情」里不再有地址/端口/pin 输入框，
配对码与**会话** pin 仍在。

APK 支持 intent extras 预填/自动连接（配对二维码等深链场景）：

```bash
adb connect 192.168.110.7:5555
adb -s 192.168.110.7:5555 install -r app/build/outputs/apk/debug/app-debug.apk
adb -s 192.168.110.7:5555 shell am start -n com.nycdesk.app/.MainActivity \
  --es host <信令IP> --ei port <信令端口> --es code <6位配对码> --es pin <64位hex> --ez auto_connect true
```

`--es host/port/pin` 现在是把这台**加进服务器列表并选中**（地址没有第二个输入框）；`--es pin` 只
跟着同一个地址落盘，格式不对时丢弃 pin 并留一行日志（这台于是「缺 pin，不能使用」）。

服务端需先注册被控端（candidate 指向 host 控制通道），注册/TLS 参数见 `server/signaling/cmd/{signaling-windows,signtool,devcert}`。
防火墙放行规则：`NYCDeskSig39000`（信令）、`NYCDeskHost47777`（输入通道）。

**SRP 联调**（被控端 `--require-code <code>` 时，主控端追加 `--es srp_code <code>`）：
```bash
adb -s 192.168.110.7:5555 shell am start -n com.nycdesk.app/.MainActivity \
  --es host <信令IP> --ei port <信令端口> --es code <6位配对码> --es pin <64位hex> \
  --es srp_code <被控端require-code> --ez auto_connect true
```
host 正确口令打印 `srp_ok`，错误口令打印 `srp_failed ... AUTH_FAILED`；主控端失败时停止连接页并显示原因。

**画面联调**（被控端用 `--video` 主动推 H.264；媒体与输入共用同一 TCP，主控端无需额外参数）：
```bash
nycdesk_host --listen 0.0.0.0:47777 --print-port --video --fps 30 --bitrate 8000 \
  --frames 0 --stimulus-bmp <pattern.bmp> --via-signaling <ip:39000> --tls-pin <64hex> --advertise <LAN IP>
# 主控端 am start 同上（不带 srp_code），连上后自动收帧上屏；
# 首帧渲染前视频区保留 PARTIAL，上屏后右上角显示"收帧 N · 丢弃 M"。
```

## 纪律

- 只消费协议口径，不在本模块发明新字段；MsgID/枚举/字段名与 `protocol/schema/protocol.toml` 对齐。
- 不修改 `protocol/gen/**`（生成物）、`native/**`（win-agent 轨）、`server/**`（服务端轨）。
- 任何做不到真实的能力必须显式标注 PARTIAL，禁止伪造成功。
