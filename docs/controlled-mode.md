# 桌面被控端：GUI 入口与显式授权（COL-23）

> 状态：**已实现**（`feat/controlled-end-ui`）。原文需求见任务书 COL-23。
> 关联：`apps/desktop_ui/lib/src/controlled/*`、`apps/desktop_ui/lib/src/tray/app_tray.dart`。

## 1. 为什么被控不走 FFI

`native/ffi/nycdesk_ffi.cpp` 里 `nycdesk_listen*` 的 `config.echo_only = true` 是硬编码的，
`allow_control != 0` 直接返回 `NYCDESK_ERR_UNSUPPORTED`。这不是没做完，而是刻意的：
桌面壳作为**主控端**运行，一旦它能把键鼠注入自己的机器，「看着别人屏幕」和「被别人操作」
就只剩一个布尔值的距离。**这条线不动。**

被控走的是另一条显式路径：GUI 起一个独立的
`nycdesk_host.exe`（与 CLI 用的同一份 `host_runner`），参数只有四条：

```
--listen 0.0.0.0:0 --print-port --video --require-code <本次会话的 6 位码>
```

- 绑定 `0.0.0.0` 只发生在**这次授权存活的这段时间**里（局域网里的主控端要连得进来）；
- `--require-code` 是闸门：没有码握不上手，注入后端不会收到任何消息；
- 注入能力只活在**这个进程**内。断开 = 杀进程 = 注入能力消失，不存在「UI 关了但还能注入」的残留。

## 2. 授权流程（一步一步）

| 步骤 | 谁发起 | 代码 | 结果 |
|---|---|---|---|
| 1 | 本机用户点「被控端」→「允许被控（开始等待连接）」，或托盘菜单「允许被控…」 | `ControlledSessionController.allow()` | 起宿主；状态 `starting → waiting` |
| 2 | 页面把 **端口 / 配对码 / 会话 pin** 摆出来 | `ControlledPage` 的值行 | 用户口头或其它渠道转给主控端 |
| 3 | 主控端连入，TLS 1.3 + SPKI pin + SRP 配对 | 宿主 | `srp_ok` → 状态 `controlling` |
| 4 | 用户点「立即断开」/ 顶部条的「断开」/ 托盘「断开被控」 | `ControlledSessionController.deny()` | 杀宿主，端口立刻不可达，状态回 `idle` |

- **默认关闭**：`main()` 只构造状态机，不构造进程；App 启动后既不起宿主也不监听端口。
- **不持久化**：状态只在内存里，重启 App 回到 `idle`；授权也**不能**被远端唤起。
- **一条授权一条会话**：`host_runner` 服务完一条会话就退出，宿主退出即授权用尽，回到 `idle`。
  代码里没有「断开后继续等下一个」的状态，这是有意的。

## 3. 可见指示（消失 = 不知道自己被控，所以三处同时给）

1. **托盘图标**：未被控是灰环（`assets/tray/tray_idle.ico`），等待/被控是红点
   （`assets/tray/tray_controlled.ico`），tooltip 同步变化。
2. **顶部常驻条**：挂在 `MaterialApp.builder` 上，跨页面可见——灰色「等待控制端接入」、
   红色「本机正在被远程控制 · 已注入 N 条输入 · 已持续 mm:ss」，右侧带「断开」。
3. **被控页**：状态卡的标题与颜色（未被控 / 等待连接 / 正在被控制 / 正在断开 / 被控未启动）。

「已注入 N 条输入」来自宿主真实推送的 `input_stats applied=`，不是动画占位。

## 4. 托盘菜单

只有四项（不做设置面板）：显示主窗口 / 当前状态（只读项）/ 允许被控… 或 断开被控 /
退出 NYCDesk。允许与断开互斥：任何时刻只有一个授权入口、一个断开入口。

窗口关闭按钮 = 最小化到托盘；只有菜单「退出 NYCDesk」会真的退出，退出前先 `deny()`，
否则宿主会留在后台继续监听而 GUI 已经不在了。

## 5. 验收现状

| 验收项 | 结果 | 证据 |
|---|---|---|
| 1. 默认不被控、不可连接 | ✅ 二进制度 | 启动 `nycdesk_desktop_ui.exe` 后无 `nycdesk_host` 子进程，App 自身只监听 Dart VM service（Debug 构建）；无宿主时探测端口不可达 |
| 2. 显式开启后能连入并真实注入 | ⚠️ **部分**：连入/握手/注入计数已实测，**按键落到目标窗口 = DEFERRED** | 见 §6 |
| 3. 被控期间托盘与界面指示可见 | 逻辑与 widget 测试 ✅；**托盘外观 = DEFERRED**（当前会话锁屏） | `test/controlled_page_test.dart` 覆盖指示条的三种状态 |
| 4. 一键断开后远端立即失效 | ✅ 进程级 | 杀宿主后同一端口 `TcpClient` 立刻连不上、进程已退出 |
| 5. 重启 App 回到未授权 | ✅ 结构上（状态只在内存）+ 默认态实测 | 无落盘、无自动恢复 |
| 6. `flutter analyze` / `flutter test` | ✅ 干净 / 237 通过（基线 210 + 新增 27） | |

## 6. 未完成：GUI 交互实测（DEFERRED，锁屏）

本机验收时 `LockApp.exe` / `LogonUI.exe` 在跑（会话锁屏）。`tools/test/e2e/w_w_input_e2e.ps1`
在第一步就停：`目标窗口没拿到前台（tag=click），为免误伤其它窗口，中止`（exit 3）。
锁屏下 `SetForegroundWindow` 拿不到前台，注入的按键不可能落到目标窗口，因此：

**DEFERRED：** GUI 上「点允许 → 主控端连入 → 在 Notepad 里打出字符 → 点断开」这一段。
解锁后按下面四步验收（每步的判据都在「目标窗口自己写出的状态」，不看注入计数）：

1. 起 App：`C:\Users\DHL\.capy\work\col23\app\nycdesk_desktop_ui.exe`
   （`nycdesk_host.exe` 已在同目录；其它布局用 `NYCDESK_HOST_EXE` 指定）。
2. 点右上「被控端」→「允许被控（开始等待连接）」。判据：页面出现端口 / 6 位配对码 / 64 位 pin；
   托盘图标变红点；顶部出现灰色「等待控制端接入」。
3. 另起一路主控端连进来：
   `nycdesk_client.exe --host <本机LAN IP> --port <端口> --code <配对码> --peer-tls-pin <pin> --input-script <按键 NDJSON>`
   判据：宿主打印 `srp_ok`；顶部条转为红色「本机正在被远程控制」；目标窗口（Notepad 等）
   **收得到具体字符**（不是只看 `input_stats applied=`）。
4. 点顶部条「断开」（或托盘「断开被控」）。判据：目标窗口立即不再收到输入；同一端口
   `TcpClient` 连不上；托盘图标回到灰环；顶部条消失；关掉 App 重开仍是「未被控」。

## 7. 已知边界（如实写在前面）

- **会话 pin 靠本机用户转交**：GUI 把 64 位 SPKI pin 显示出来，主控端手动带上。按 PKI/端点配置
  下发身份是另一条线（`docs/endpoint-config.md`），本任务不扩。
- **`0.0.0.0` 绑定**：只在授权存活的这段时间内开放，断开即关闭；不做白名单（本任务明确不扩）。
- **托盘不可用不致命**：Linux 缺 AppIndicator 时 `tray.init()` 抛错会被吞掉并降级，
  页面与顶部条仍然可用（但那一台机器就没有托盘指示，属于平台限制）。
