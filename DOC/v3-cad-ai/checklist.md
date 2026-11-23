# YCDesk v3 Checklist：CAD / 全平台信令 / AI 团队

> 每项必须有 Demo/日志/基准/安装包证据；G0 未过不进入 P1。

## A. 需求与范围

- [ ] Win/Linux 主控+被控；Android 仅主控
- [ ] 锁屏=远程解锁后继续控制
- [ ] 多屏=选择/切换；音频=系统音单向
- [ ] Linux 无人值守=登录后/自启动
- [ ] 文件/剪贴板/多屏/音频/无人值守均计入 v1
- [ ] 实时安全桌面/同时多路/双向音频/Android 被控/Wayland/pre-login 后置
- [ ] 团队=AI agents；人类产品/安全签收
- [ ] 决策冻结：Android 独立 APK；Android 不做 TURN；CAD 传输 PoC 后定；服务/凭据人类/外部签收
- [ ] 单客户端/安装包双 profile：普通 + CAD；不发布两个客户端
- [ ] 普通/CAD 仅手动开关，不做应用自动识别
- [ ] 传输只选一个主方案，另一种仅回退/兼容
- [ ] 测试条件具备：Windows GPU+SolidWorks/Linux X11/Android 真机/可控网络
- [ ] 工期按 5–7 个月（CAD/安全 6–8 个月）

## B. G-CAD-0 可见性（P0 生死门）

- [ ] SolidWorks 3D 视口非黑；模型/边线/RealView 可见
- [ ] 微信聊天/图片可见；Chrome/Office/视频等常见应用可见
- [ ] WGC 显示器/WGC 窗口/DXGI 三路径至少两条可用；默认全桌面捕获
- [ ] 捕获在交互用户会话；不在 Session 0/RDP 会话；双显卡/4K/全屏矩阵
- [ ] 与本地截图对比 SSIM/非黑像素
- [ ] 黑帧检测 + 自动回退（WGC 显示器 → DXGI → WGC 窗口 → GDI 桌面）；会话不断
- [ ] 1080p30 可读可用即可；不要求 4K/60fps

## B2. G-Screen-0 黑屏/锁屏（P0 生死门）

- [ ] 显示器关闭/息屏：会话保持；远程唤醒恢复；无需本地按键
- [ ] Win+L 锁屏：显示“已锁屏”；远程解锁；恢复完整桌面
- [ ] 会话期间阻止显示器/系统睡眠
- [ ] 30 分钟稳定；不实时抓安全桌面
- [ ] RDP/会话 0/无显示器场景有明确处理/提示

## B3. G-CAD-1 性能（P2+ 优化，不阻塞 P0）

- [ ] 硬件编码 NVENC/AMF/QSV/MF；CBR/无 B 帧/低延迟
- [ ] 传输方案 A/B/混合至少各一条最小链路，选定主方案
- [ ] 1440p60；4K 30–60 自适应
- [ ] LAN 玻璃到玻璃 ≤80ms；输入到画面 ≤100ms
- [ ] 文本/边线清晰；旋转/缩放/平移无拖影/块状
- [ ] 相对鼠标/中键/滚轮/快捷键；无粘键/错位
- [ ] CPU/GPU 不干扰 SolidWorks 渲染

## C. G-Server-Android

- [ ] Go 核心单包；Linux/Windows 二进制跑通
- [ ] gomobile AAR + 独立 APK 前台服务；通知/唤醒锁/端口/二维码
- [ ] 两台客户端经 Android 服务器注册/连接/offer/answer/ICE
- [ ] 不做 TURN；TURN 外置说明
- [ ] 锁屏/切 Wi-Fi/24h 长稳/耗电

## D. G-Service

- [ ] Windows 服务自启/登录前/远程解锁最小链路
- [ ] 凭据提供程序/解锁演示
- [ ] IPC 鉴权设计（ACL/PID/签名/白名单）
- [ ] 人类/外部安全评审可行

## E. P1–P3 功能

- [ ] 角色切换/互控矩阵
- [ ] 文件/文件夹/续传/CRC/SHA
- [ ] 剪贴板文本+图片/去重/防回环
- [ ] 多屏切换/DPI/坐标
- [ ] 系统音频/音画同步
- [ ] Windows 服务/自启动/登录前/解锁
- [ ] Linux systemd/自启动/会话解锁
- [ ] Android 信令服务器 APK

## F. AI 协作

- [ ] 接口契约/验收标准先于代码
- [ ] 小 PR + 契约/单测/集成/性能门禁
- [ ] 每日集成；冲突由 Orchestrator 裁决
- [ ] 硬件在环：Win GPU+SolidWorks/Linux/Android/网络
- [ ] 服务/凭据/解锁人类/外部安全签收
- [ ] CAD 视觉/流畅度人类验收
- [ ] 依赖/许可/SBOM 检查

## G. 发布

- [ ] 安全评审/渗透测试通过
- [ ] 全连接矩阵：Win↔Win/Win↔Linux/Linux↔Win/Linux↔Linux/Android→Win/Linux（直连+信令）
- [ ] 角色切换/断网重连/托盘/服务重启/重新登录
- [ ] 30 分钟长稳 + 音频/文件/CAD 并发
- [ ] 安装/卸载/升级/回滚/签名
- [ ] Win 安装包/Linux AppImage/deb/Android APK/Go 服务器二进制/Android 服务器 APK
- [ ] 文档/用户手册/隐私/安全说明
