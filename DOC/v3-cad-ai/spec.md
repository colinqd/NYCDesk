# YCDesk v3：CAD 实时操控、全平台信令、AI 团队 Spec

## Why

在 Rev.2.1 已确认的角色与边界之上，新增两项硬需求：

1. **实时显示/操控 SolidWorks 等 3D 绘图软件**；
2. **信令服务器可运行在 Linux、Windows、Android**。

同时确认 **团队/预算全部由 AI 承担**。这使媒体架构从“Flutter 插件优先”升级为“Windows 被控端原生 GPU 媒体引擎”，并需要把 AI agents 作为主要实施力量、人类负责产品与安全签收。

完整分析见 [YCDesk-v3-CAD与AI团队-实施计划.html](../YCDesk-v3-CAD与AI团队-实施计划.html)；角色/边界见 [Rev.2.1 报告](file:///D:/MyProg/YCDesk/docs/YCDesk-v2-全功能v1-修订计划.html)。

## What Changes

- Windows 被控端：原生媒体引擎（DXGI/WGC 零拷贝捕获 + NVENC/AMF/QSV/Media Foundation 硬件编码 + 低延迟传输）；Flutter 只做 UI。
- 传输层：WebRTC / 自定义 QUIC/UDP / 混合三种方案，由 **G-CAD PoC** 决定，不提前锁死。
- 信令服务器：一份 Go 核心；Linux/Windows 独立二进制/服务；Android 通过 gomobile AAR + 前台服务 APK。
- 团队：AI agents 并行实现/测试/文档；人类 Product Owner 与 Security Reviewer 负责范围、硬件/CAD 验收、签名与安全签收。
- Android：v1 仅主控；信令服务器为独立 APK（已确认）。
- 文件/剪贴板/音频/多屏/无人值守边界沿用 Rev.2.1。

## 推荐口径（已确认）

| 项 | v1 口径 |
|---|---|
| 角色 | Windows/Linux 主控+被控；Android 仅主控 |
| 锁屏 | 远程解锁后继续控制 |
| 多屏 | 选择/切换显示器（非同时多路） |
| 音频 | 系统音单向 |
| Linux 无人值守 | 登录后/自动启动 |
| CAD | P0：SolidWorks/微信可见、1080p30 可操作；P2+ 优化 1440p60/4K、≤80ms、4:4:4 |
| 信令服务器 | Linux/Windows 二进制/服务；Android 独立前台服务 APK；Android 仅信令+STUN，不做 TURN |
| CAD 传输 | G-CAD PoC 后决定；先做 WebRTC 与自定义各一条最小链路，混合作为对比/回退 |
| 团队/安全 | AI agents 实现/测试；Windows 服务/凭据/解锁由人类/外部安全评审签收 |
| 测试条件 | Windows GPU + SolidWorks、Linux X11、Android 真机、可控网络（已具备） |

## Decisions Frozen

- Android 信令服务器为**独立 APK**，不嵌入主客户端。
- Android **不做 TURN**；仅信令+STUN，TURN 外置 Linux/Windows。
- CAD 传输层由 **G-CAD PoC** 决定；先各做 WebRTC/自定义最小链路，混合作为对比/回退。
- **一个客户端/安装包、两种 profile**：普通远程操控与 CAD 模式共用 UI/会话/信令/文件/剪贴板/服务，仅媒体参数/输入模式/传输调优不同；不发布两个客户端。
- **普通/CAD 仅手动开关**：不做“检测到 SolidWorks 就自动切换”的应用识别。
- 传输层只选一个主方案；另一种只作为可选回退/兼容开关，不构成第二个产品。
- Windows 服务/凭据提供程序/解锁必须有人类或外部安全评审签收。
- 测试条件已具备（Windows GPU+SolidWorks、Linux X11、Android 真机、可控网络）。
- **P0 优先级：可见性/黑屏/锁屏可用 > 画质**；默认全桌面捕获；黑帧自动回退；1440p60/4K/≤80ms 后置优化。

## 工期

- AI agents 6–8 路并行、硬件/CAD 就绪、G-CAD 一次通过：**5–6 个月**。
- CAD 4K/60fps 调优 + 服务安全评审 + Android 服务器：**6–8 个月**（推荐按此计划）。
- 硬件/SolidWorks/真机不可用或安全评审排队：**8–12 个月**。
- 1–2 个月完成全功能：不现实。

## ADDED Requirements

### Requirement: 单客户端双 profile

v3 SHALL 在同一个客户端/安装包内提供普通远程操控与 CAD/3D 性能模式；两种模式共享 UI、会话状态机、信令、角色、文件、剪贴板、音频与服务，仅媒体参数、输入模式和传输调优不同；不得发布“普通版/CAD 版”两个客户端。模式切换 SHALL 仅由用户手动触发，不做应用自动识别。

#### Scenario: 切换性能模式
- **WHEN** 用户在同一客户端手动选择普通或 CAD 模式
- **THEN** 同一会话按 profile 重建/重协商，画面与输入恢复；文件/剪贴板/服务不重启

#### Scenario: 硬件不支持 CAD
- **WHEN** 机器无硬件编码或 GPU 不足
- **THEN** 自动降级普通模式/软件编码并提示，不要求安装第二个客户端

### Requirement: 可见性与黑屏/锁屏桌面可用性（P0 最高优先）

v3 SHALL 优先保证 SolidWorks、微信等应用正常显示，并默认捕获完整桌面（而非只抓单窗口）；显示器关闭/息屏、Windows 锁屏后会话不得断开，应能唤醒/远程解锁并恢复桌面操作。

#### Scenario: SolidWorks/微信可见
- **WHEN** 被控端打开 SolidWorks 3D 视口或微信聊天/图片窗口
- **THEN** 主控端可见且可操作；不得出现整屏黑死

#### Scenario: 显示器关闭/息屏
- **WHEN** 被控端显示器关闭或息屏
- **THEN** 会话保持；远程唤醒后恢复完整桌面，无需本地按键

#### Scenario: Windows 锁屏
- **WHEN** 被控端处于 Win+L 锁屏
- **THEN** 显示“已锁屏”状态而非黑屏；远程解锁后恢复完整桌面；不实时抓安全桌面

#### Scenario: 捕获黑帧
- **WHEN** 某应用/某捕获路径连续黑帧
- **THEN** 自动回退到下一级捕获（WGC 显示器 → DXGI → WGC 窗口 → GDI 桌面），会话/输入/文件不中断

### Requirement: CAD 实时体验（P2+ 优化目标）

v3 SHALL 在 P2/P3 优化 Windows 被控端原生 GPU 管线的分辨率/帧率/延迟/画质；P0 只要求 1080p30 可读可用，不因 4K/60fps 未达标阻塞。

#### Scenario: SolidWorks 旋转/缩放
- **WHEN** 主控端在 1440p60 会话中旋转/缩放/平移 SolidWorks 模型
- **THEN** 画面连续、无明显拖影/块状、文本/边线可读；LAN 玻璃到玻璃 ≤80ms、输入到画面 ≤100ms

#### Scenario: SolidWorks 视口可见
- **WHEN** 被控端用 WGC/DXGI 捕获 SolidWorks 窗口/显示器
- **THEN** 3D 视口非黑，模型/边线/RealView 可见；不得使用 GDI/BitBlt/RDP 会话捕获；窗口/全屏/4K/双显卡矩阵通过

#### Scenario: 4K/多屏
- **WHEN** 被控端为 4K 或切换显示器
- **THEN** 4K 可 30–60fps 自适应；切换后输入坐标/DPI 正确，不重建整个会话

### Requirement: 传输层由 PoC 决定

v3 SHALL 在 G-CAD 中对比 WebRTC、自定义 QUIC/UDP、混合方案，按延迟/画质/工程量选择；不得在 PoC 前绑定单一传输。

#### Scenario: 方案选择
- **WHEN** G-CAD 完成
- **THEN** 记录三种方案的延迟/画质/CPU/复杂度，选择并冻结传输接口

### Requirement: 全平台信令服务器

v3 SHALL 用同一 Go 核心提供 Linux/Windows 独立服务与 Android 前台服务；Android 仅做信令+STUN，TURN 外置。

#### Scenario: Android 信令
- **WHEN** Android 启动“YCDesk Signaling”前台服务
- **THEN** 两台客户端可通过手机 IP/端口注册、连接、交换 offer/answer/ICE；锁屏/切网/24h 长稳可用

### Requirement: AI 团队执行

实现/测试/文档 SHALL 由 AI agents 按接口契约并行完成；Windows 服务/凭据提供程序/解锁 SHALL 有人类或外部安全评审签收；硬件/CAD 视觉验收由人类 Product Owner 完成。

#### Scenario: 安全签收
- **WHEN** 服务/凭据/解锁代码准备发布
- **THEN** 有独立安全评审记录；AI 自审不能作为发布依据

### Requirement: 既有 v1 功能

角色互控、文件/剪贴板、音频、多屏、无人值守/锁屏、直连/信令 SHALL 按 Rev.2.1 口径保留；新增 CAD/服务器不得破坏这些功能。

#### Scenario: 回归
- **WHEN** CAD 媒体引擎升级
- **THEN** 文件/剪贴板/音频/多屏/解锁回归通过

## MODIFIED Requirements

- Windows 被控媒体从 Flutter 插件改为原生媒体引擎。
- 信令服务器新增 Android 形态。
- 团队模型从 5 人改为 AI agents + 人类签收。

## REMOVED Requirements

无（后置项仍后置：实时安全桌面、同时多路、双向音频、Android 被控、Wayland、Linux pre-login）。
