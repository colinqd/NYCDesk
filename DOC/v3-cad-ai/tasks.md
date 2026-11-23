# YCDesk v3 Tasks：CAD / 全平台信令 / AI 团队

> 依据：[spec.md](spec.md) / [Rev.3 实施计划](../YCDesk-v3-CAD与AI团队-实施计划.html)
> 先 P0 三 PoC，通过 G0 再并行铺功能；AI agents 按接口契约小步提交。

## P0：可见性/锁屏 + 三 PoC 与接口冻结（第 0–3 周）

### G-CAD-0 可见性（最高优先）

- [ ] WGC 显示器 / WGC 窗口 / DXGI Desktop Duplication 三路径；本地预览 1080p30 即可
- [ ] SolidWorks 旋转/装配/工程图/RealView/全屏/4K/双显卡；微信聊天/图片；Chrome/Office/视频
- [ ] 非黑像素/SSIM；黑帧检测 + 自动回退（WGC 显示器 → DXGI → WGC 窗口 → GDI 桌面）
- [ ] 确认捕获在交互用户会话，不在 Session 0/RDP 会话；检查 WDA_EXCLUDEFROMCAPTURE/双显卡 adapter
- [ ] 输出可见性报告；黑屏即停，不进入编码/传输/UI 大规模开发

### G-Screen-0 黑屏/锁屏

- [ ] 显示器关闭/息屏：会话保持；远程唤醒恢复；无需本地按键
- [ ] Win+L 锁屏：显示“已锁屏”；远程解锁；恢复完整桌面
- [ ] 会话期间阻止显示器睡眠/系统睡眠（ES_DISPLAY_REQUIRED/ES_SYSTEM_REQUIRED 或 Power Request）
- [ ] 30 分钟稳定；锁屏只做解锁后恢复，不实时抓安全桌面

### G-Server-Android

- [ ] Go 信令核心抽包；Linux/Windows CLI 跑通
- [ ] gomobile 编 AAR；独立 APK“YCDesk Signaling”前台服务（通知/唤醒锁/端口/二维码）
- [ ] 两台客户端经 Android 服务器注册/连接/offer/answer/ICE
- [ ] 不做 TURN；TURN 外置说明
- [ ] 锁屏/切 Wi-Fi/24h 长稳/耗电记录

### G-Service

- [ ] Windows 服务最小验证：开机自启/登录前/远程解锁
- [ ] 凭据提供程序/解锁链路演示；IPC 鉴权设计评审
- [ ] 人类/外部安全评审可行性确认

### 接口冻结

- [ ] Flutter ↔ 原生媒体接口（帧/音频/输入/控制）
- [ ] 信令协议 v1（register/connect/offer/answer/ice/ping/error）
- [ ] 服务 IPC 协议/鉴权模型
- [ ] G0 评审：可见性/锁屏不通过不进入 P1；画质不作为 P0 阻塞

## P1：核心（第 4–10 周，v1.0 Early Access）

- [ ] Flutter UI/会话/信令/直连；角色切换
- [ ] 性能模式：手动普通/CAD 开关（不做应用自动识别）+ 硬件编码能力检测/提示
- [ ] Win/Linux 原生媒体引擎接入；Android 主控接收
- [ ] 捕获回退/黑帧检测接入会话；全桌面默认捕获
- [ ] 输入/相对鼠标/托盘/密码/日志
- [ ] 文件/剪贴板基础；Linux X11 被控/主控
- [ ] Win/Linux/Android 连接矩阵；Early Access 包

## P2：功能（第 11–16 周，v1.1）

- [ ] 文件/文件夹/续传/CRC/SHA/进度/取消
- [ ] 剪贴板文本+图片/去重/防回环
- [ ] 多屏选择/切换/DPI/坐标
- [ ] 系统音频单向/音画同步
- [ ] Windows 服务/自启动；Linux systemd
- [ ] Android 信令服务器 APK
- [ ] G-CAD-1 性能：硬件编码 + 传输 A/B 最小链路对比 + 1440p60/≤80ms（P0 不阻塞）

## P3：无人值守/锁屏（第 17–22 周，v1.2）

- [ ] Windows 登录前/凭据提供程序/远程解锁
- [ ] 锁屏→解锁→恢复采集/输入
- [ ] 服务 IPC 安全：ACL/PID/签名/白名单/审计
- [ ] Linux 会话解锁/自启动
- [ ] CAD 4K/高画质/GPU 矩阵

## P4：硬化与 v1（第 23–30 周）

- [ ] 安全评审/渗透测试（服务/凭据/解锁/信令/文件）
- [ ] 全连接矩阵/角色切换/30 分钟长稳
- [ ] 单安装包双 profile：普通模式回归 + CAD 模式切换/降级；不出现第二客户端
- [ ] 安装/升级/回滚/签名/崩溃上报
- [ ] 文档/用户手册/隐私说明
- [ ] 功能完整 v1 发布

## AI 协作规则

- [ ] 每模块先接口/验收，再写代码；禁止跨模块重构
- [ ] 小 PR + 单测/集成/性能门禁；每日集成
- [ ] 硬件在环：Win GPU + SolidWorks、Linux X11、Android 真机、网络 lab
- [ ] 服务/凭据/解锁由人类/外部安全评审签收
- [ ] CAD 视觉/流畅度由人类 Product Owner 验收

## 明确后置

- [ ] 实时安全桌面/UAC 画面与操作
- [ ] 同时多路高清多屏
- [ ] 双向语音/麦克风
- [ ] Android 被控
- [ ] Linux Wayland / pre-login
- [ ] Web 控制台/账号/云中转计费
