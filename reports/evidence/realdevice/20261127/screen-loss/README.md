# 会话中途「画面丢失」：证据与判据（2026-11-27）

用户报的第 2 条：连上之后**会话中途画面丢失**（黑屏/定格/断开），没有更细描述，也没有对应日志。
这份目录把「画面丢失」拆成三类可复现的故障、给出修复前后的实测数字，以及每条判据的原始输出。

分支：`fix/screen-loss`。基线 `008d292`。**本目录里的每张截图与每份日志都是本机实跑产物**，
没有任何一项是推断出来的。

---

## 1. 先分清「谁丢了画面」

三条链路上都可能让用户看到「画面没了」，但它们的证据完全不同，修法也不同：

| # | 形态 | 谁坏了 | 用户看到 | 修复前有没有日志 |
|---|---|---|---|---|
| A | 捕获通道掉线后**永不重建** | 宿主会话层 | 画面定格在故障前最后一帧，直到重连 | 只有一行 `捕获失败（…），视频降级`，之后什么都没有 |
| B | 编码器出错后**永久停发** | 宿主会话层 | 同上 | 只有一行 `编码失败（…），视频降级` |
| C | 分辨率/DPI 变了但采集表面没重建 | 宿主会话层 + 平台后端 | 画面被裁在旧分辨率的一角、比例全错 | **完全静默**，一个错都没有 |
| D | 切后台回来，解码器仍绑在**已销毁的 Surface** 上 | Android 客户端 | 帧还在收（「收帧 N」还在涨）但屏幕全黑 | 客户端一行错误都没有 |

A/B/C 三条在 `native/win_media/tests/session_recovery_test.cpp` 里有确定性复现（脚本化的假采集
后端照抄真后端在接口上的契约），D 在真机上复现（见 §3）。

---

## 2. A/B/C：宿主会话层（确定性复现）

`recovery/before-unfixed.log` 与 `recovery/after-fixed.log` 是同一个测试可执行文件分别链接
**修复前/修复后**的 `host_runner.cpp` 跑出来的。三个用例的断言都是「故障窗口过去之后，
客户端还能继续收到帧」。

| 用例 | 制造什么故障 | 修复前实测 | 修复后实测 |
|---|---|---|---|
| 粘性捕获失效（DXGI ACCESS_LOST 语义：只有重新 Init 能解开） | 第 20 帧起 Acquire 一直返回 IoError | `decoded=19`，之后 5 秒 **0 帧**；`inits=1`（从未重建） | `decoded=138`，最后 3 秒 **93 帧**；`inits=4`，`capture_recover` 3 次，`video_gap silent_ms=1533` |
| 显示器几何变化（GDI 陈旧 DIB 语义：分辨率变了表面不重建） | 第 20 帧起显示器 1280×720 → 960×540 | 全部 182 帧都是 **1280×720**（旧几何），一个错误都没有 | 最后一帧 **960×540**，`inits=2` |
| 编码失败（坏 stride 帧：BgraToNv12 判非法） | 第 20–23 帧 stride 少 8 字节 | `decoded=19`，之后 **0 帧**（`video_done` 永久置位） | `decoded=158`，最后 3 秒 **91 帧**，`encoder_recover why=encode ok=1` |

修复只做两件事：**该重建的重建**（重新 Init 捕获 / 重建编码器 / 重新比几何），
**什么时候重建交给 `FaultBackoff`**（连续 2 次故障才动手，之后 250ms→500ms→…→4s 退避）。

---

## 3. D：Android 客户端（真机复现，本机 Windows 宿主）

设备 `192.168.110.7:5555`（M2012K10C / Android 13），宿主是本机 `nycdesk_host.exe`
（`--capture gdi --video --fps 30`，经信令 + SRV 配对；会话通道明文，与既有 e2e 同口径）。

一轮的固定动作：连上 → 12s 后截屏 → `KEYCODE_HOME` 切后台 5s → 拉回前台 → 等 6s 截屏 →
再等 4s 截屏。判据是**像素**（`adb exec-out screencap`）+ **UI 文本**（`uiautomator dump`）。

### 修复前（`before/`，设备上是基线 APK）

| 时点 | 整屏非黑占比 | 颜色数 | 与下一张的差异 |
|---|---|---|---|
| 连接中（01-live） | 28.1% | 603 | 25.4% 像素变化 |
| 回到前台（02-after-resume） | **2.8%** | 147 | **0.0000%**（与 +10s 那张逐像素相同） |
| 再等 10s（03-after-10s） | 2.8% | 147 | — |

同一次 dump 里的 UI 文本：`收帧 860 · 丢弃 0` —— **帧一直在到**，屏幕却是黑的，且 10 秒不变。
宿主侧 `before/host.log` 显示 `video_tx frames=868`、全程没有 `video_stall`/`video_gap`：
链路与宿主都健康，问题在客户端。

### 修复后（`after/`，`DecoderSlot` + `surfaceDestroyed` 拆解码器）

| 时点 | 整屏非黑占比 | 颜色数 | 与下一张的差异 |
|---|---|---|---|
| 连接中（01-live） | 91.4% | 1867 | 18.6% 像素变化 |
| 回到前台（02-after-resume） | **73.7%** | 489 | **42.6%**（画面在动） |
| 再等 10s（03-after-10s） | 96.7% | 631 | — |

UI 文本：`画面已上屏 … 收帧 860 · 丢弃 0`。宿主侧 `after/host.log`：`video_tx frames=867`。

> 两张「连接中」的绝对值不可直接比（桌面内容不同），所以判据取**同一轮内部**的对比：
> 修复前 02 与 03 逐像素相同（定格），修复后 02 与 03 有 42.6% 像素在变（活画面）。

---

## 4. 「WGC 只有 19.7fps」这条线索的实测对照

NYCD-49 报「本机 wgc_display 只有 19.7fps、10 帧里 2 次 timeout」。本机用同一台机器、
同一个宿主重新量了三条路径（`capture/`，宿主 + C++ 客户端，各 20s，回环）：

| 路径 | 激励 | 客户端实测 | 掉帧 | `capture_recoveries` |
|---|---|---|---|---|
| 默认阶梯 → **wgc** | 一个 30fps 换色的窗口（`host-wgc.log`） | **30.0 fps**，601 帧 | 0 | 0 |
| `--capture gdi` | 同上（`host-gdi.log`） | **30.1 fps**，602 帧 | 0 | 0 |
| 默认阶梯 → **wgc** | 桌面安静（`host-wgc-final.log`） | 前 15s 30.0 fps，后 3s **4.8 fps** | 0 | 0 |

第三条是关键：WGC/DXGI 是**内容变化驱动**的，桌面不动就没有新帧。
「10 帧里 2 次 timeout」这种短样本在安静桌面上必然出现，它衡量的是桌面变化率，不是捕获健康度。
所以本轮没有把「WGC 帧率低」当作画面丢失的根因；`Acquire` 返回 `Timeout` 在会话层按「本拍没有新帧」
处理（不重建、也不报 `video_stall`），真正会丢画面的是 `IoError`/`Internal`/`NotFound` 那三类硬错误。

---

## 5. 怎么复跑

```bash
# 宿主会话层的三条故障（确定性，无 GUI）：
bash tools/build/build_win_media.sh          # 或 tools/test/android-control-e2e.md §1 的手工命令
ctest --test-dir build/win_media -R session_recovery --output-on-failure

# 真机那一轮：先起信令 + 宿主（默认阶梯或 --capture gdi 都行），再
adb -s 192.168.110.7:5555 shell am start -n com.nycdesk.app/.MainActivity \
  --es host 192.168.110.228 --ei port 39000 --es code <pair_code> \
  --es pin c4086715c4d1ebb1570bc104892f94b8ba0fddd517b9b2655186a94ab303b559 \
  --ez auto_connect true --ez devtrust true
# 12s 后 screencap → KEYCODE_HOME → 5s → 拉回前台 → screencap → 再 10s → screencap
```

> 注意 `--es pin` 必须是**签发 CA** 的 SPKI（这里 `c4086715…`，来自 `server-chain.pem` 的第二张证书），
> 不是叶子的（`7a6707d8…`）。`tools/test/android-control-e2e.md` 里那个 `--tls-pin` 值给的是叶子，
> 现在会以 `TLS_PIN_MISMATCH（对象=中间CA）` 失败；APK 界面上那个字段的文案也还写着「叶子 SPKI」。
> 这是文档/文案滞后，不是本轮改动引入的。

---

## 6. 第二轮真机：换成修复版 APK 之后暴露的两处残余（2026-11-27 晚）

§3 那轮之后又跑了十几轮真机，先把两个方法论错误记在这里，再记数据 —— 因为这一节里
**有一条早期的「修复后」结论正是被这两个错误污染的**。

### 6.1 先证明设备上装的是哪个包（否则「修复后」验的是同一个旧对象）

安装时 `adb install -r` 在 MIUI 上会被拦（`INSTALL_FAILED_USER_RESTRICTED`）。
有一轮我据此以为「已经换上修复版」，其实设备上是**基线包**，于是那轮的截图
被当成「修复后」写进了结论。判据现在固定在两步：

```bash
adb shell pm path com.nycdesk.app        # → /data/app/…/base.apk
adb pull <上面的路径> inst.apk && unzip -o -q inst.apk 'classes*.dex'
cat classes*.dex | grep -ao "video surface destroyed: release if bound" | wc -l   # 必须是 1
```

修复版命中 1，基线命中 0。**「装上了」和「装的是新包」是两件事。**

这一轮正好拿到一份干净的「修复前」对照（设备上=基线包，宿主=带恢复逻辑的新 exe）：

| 时点 | 舞台区（letterbox 后的 1920×1080）主色 | 同一时刻的桌面截图 |
|---|---|---|
| 会话中 | 13,356 色，与桌面同构（250,250,250 占多数） | 4822 色，主色 250,250,251 |
| 切后台 5s 回前台 | **1,766,400/2,073,600 纯黑（85.2%）** + 118,926 像素的灰带 | 同上，**亮的** |

同一时刻 App 自己的 `收帧 640` 与宿主 `video_tx frames=641` 对得上 —— 帧一直在到，
屏幕是黑的，客户端一行错误都没有。这就是用户报的第 2 条，形态 D。

### 6.2 修复版暴露的残余：新解码器拿 delta 帧起解

装上修复版后，`surfaceDestroyed` 与重建都按预期发生了（真机 logcat）：

```
17:49:51.819 I NycDeskMain: video surface destroyed: release if bound
17:49:51.900 D VideoInfo: destroy c2.mtk.avc.decoder … input num 405 output num 405 render num 405
17:49:54.513 D VideoInfo: create c2.mtk.avc.decoder
17:49:55.338 I NycdeskVideo: codec aligned on keyframe: dropped=25 frameId=510
17:49:55.395 I NycdeskVideo: first output rendered (flags=0)
```

**闸门加上之前**这一跳是：

```
17:43:06.150 I NycdeskVideo: first input queued: bytes=515 keyframe=false frameId=654
```

新解码器第一个输入是 delta 帧 —— MediaCodec 没有 SPS/PPS、没有参考帧，这一帧解不出
任何可显示的内容。也就是说「解码器重建成功」到「用户看到画面」之间还差一整个 GOP
（被控端 `keyframe_interval` 60 @ 30fps = 2s）。
修法：`media/KeyframeGate.kt`（纯逻辑，4 条 JVM 单测）—— 丢 delta 直到 IDR，最多等
120 帧（4s）后放行，保证「对端万一不给 IDR」也不会永黑。真机实测等了 **25 帧 / 0.8s**。

### 6.3 第二类「画面丢失」：系统在后台掐断 socket

同一批轮次里 MIUI 在切后台约 5s 时把会话 socket 中止了（这不是 App 主动断的：
宿主侧一直是 ESTABLISHED，客户端读到 `Software caused connection abort`）。
修复前这条只能让画面悄悄定格，连一行日志都没有。修复后：

```
17:37:01.996 W NycDeskMain: session read loop died: SocketException: Software caused connection abort
```

随后 `leaveSession()` + `showError("会话已断开：…（对端是单会话模型，重新连接需要新的配对码）")`。
**这一类不是「解码器坏了」，是会话真的没了** —— 两者的用户文案与状态必须不同，
否则用户会一直看着一张定格画面等它自己好。

### 6.4 判据口径（这一节是我踩过的坑，写下来免得下一个人再踩）

* **不要为了「摆正画面」去强改 `user_rotation`**：App 的 `pad_rect` 仍是竖屏坐标
  （`172,1763,2312,2203`），而 `screencap` 给的是 2400×1080，两者方向不一致时
  截图里的舞台区位置是错的，任何按固定矩形裁出来的结论都不成立。
* **`uiautomator dump` 在 30fps 视频在播时会失败**（`could not get idle state`），
  失败时 `pull` 拿到的是**上一轮的旧文件** —— 我曾把一份 `收帧 860` 的旧 dump 当成本轮结果。
  要读 UI 文本，先确认 dump 是这一轮写的（比对 `stat` 时间或先 `rm`）。
* **「非黑像素占比」不能当判据**：App 自己的深色底（`#0D1117`/`#161B22`）
  也会被算成「非黑」。用**同一轮内**两张截图的像素变化率，或与同一时刻桌面截图做匹配。
* 残留的刺激窗口会把桌面染成纯色（我有一轮桌面是 100% `(220,40,40)`），
  这时「手机没显示红色」看起来像故障，其实是上一轮的 PowerShell 进程没退。
