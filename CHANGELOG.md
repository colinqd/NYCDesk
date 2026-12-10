# CHANGELOG

本文件由 `git-cliff` 从仓库真实的提交历史生成，**不要手改**。
重新生成：`bash tools/release/changelog.sh`（装 git-cliff 的方式见 `docs/release.md` §2）。

每次交付必须同时满足三件：`VERSION`/`versionCode` 已升、本文件有该版本的实质条目、`v<版本>` 注解 tag 已打。

## [0.5.5] — 2026-12-10

### 交付要点
- 光标通道兜底：3 秒收不到光标消息（或通道被拒）自动回退到本地烘焙，两端各发一条 `session.cursor_fallback`（schema_rev 27）；原因码只保留 `IdleTimeout` / `SendFailed`
- 零警告 lint 门禁：Kotlin detekt + ktlint、Python ruff 接进 CI，存量冻结成棘轮（detekt baseline 283 条、ktlint 豁免 42 行），新增告警直接判红
- 本机构建无源码回归：Android 1393 / 0 失败 / 3 跳过、Flutter 809 / 2 跳过、门禁 10/10（COL-228 批实测）

### 新功能
- feat(protocol): schema_rev 27 —— 新增 session.cursor_fallback(45) (5e3a65d)
- feat(cursor): 运行期回退 —— 3 秒空窗/通道被拒就切回烘焙并发 cursor_fallback (1530231)
- feat(android): 接住 cursor_fallback —— 抬水位、按 baked 决定画不画本地光标、1 秒重协商 (01bd960)

### 重构
- refactor(cursor): 原因码砍到两个 —— 没有生产者的枚举值就是永远走不到的分支 (d720d61)
- refactor(android): 平台层 LOC 压回 15087 —— 删 4 个零引用常量 + 把 BGRA 换算搬进共享层 (a0e513b)

### 文档
- docs(cursor): 运行期回退从「未实现」改成「已实现」，STATUS 数字跟到 schema_rev 27 (36757ac)
- docs(cursor): rebase 到 9753e788 后的口径 —— 行数账、原因码两个、验收数字全部换成本轮实测 (3f5a434)

### 合并批次
- merge: COL-238 CHANGELOG + tag 发布面 (d10cc51)
- merge: COL-237 Kotlin/Python 零警告 lint 门禁（baseline 283） (f37cf9a)
- merge: COL-228 光标兜底 session.cursor_fallback（schema_rev 27） (a76571b)

### 发布
- chore(release): 版本 0.5.4 -> 0.5.5（versionCode 505） (a5daea2)

### 其他
- chore(lint): Kotlin detekt/ktlint + Python ruff 零新增门禁（COL-237） (74a54e8)
- chore(lint): detekt 禁用理由按实测改写（协程 0 处，去掉跨语言口径断言） (e10fa9e)

## [0.5.4] — 2026-12-10

### 交付要点
- 声音端到端 p50 **358 → 172 ms**（实测区间 172–175 ms，p95 368 → 181–202 ms）：播放端缓冲改成设备最小值，喂帧先取输出再等
- 主控端峰值电平 **−12.0 → −3.0 dBFS**：采集侧 AGC 把内容抬到 −3 dBFS；音量键一直是有效的，之前是内容本身太小
- 长驻监听只开一次：**已信任地址再连可用**（该修复在 0.5.3 落地，0.5.4 一并包含）

### 新功能
- feat(audio): 采集侧 AGC 把内容抬到 -3 dBFS，音频不再只剩 0 dB 增益 (b17779e)

### 修复
- fix(android): 播放端延迟 358→174 ms——缓冲只要设备最小值，喂帧先取输出再等 (c6e63f4)

### 合并批次
- merge: COL-230 声音延迟 358→174 ms（设备最小缓冲 + 采集侧 AGC） (6683daf)

### 发布
- chore(release): 版本 0.5.3 -> 0.5.4（versionCode 504） (9753e78)

## [0.5.3] — 2026-12-10

### 修复
- fix(host): 长驻监听只开一次，会话之间不再关端口 (1ca0030)
- fix(android): 握手期关链说关链；身份变了给新旧指纹 (a05404f)
- fix(host): 认证前离开按取消收工，探测不再抬退避 (1b1d238)

### 合并批次
- merge: NYCD-202 长驻监听只开一次（已信任地址再连必失败） (9ac7b19)

### 发布
- chore(release): 版本 0.5.2 -> 0.5.3（versionCode 503） (68f2d46)

## [0.5.2] — 2026-12-10

### 新功能
- feat(pairing): 配对码要求统一成一条（≥6 位、字符不限） (5920092)
- feat(audio): 电平/增益/分段延迟可观测 + 走系统媒体音量 (63a323e)
- feat(protocol): schema_rev 26 光标通道三条消息（NYCD-201） (2a2760d)
- feat(common): 光标通道发送侧/接收侧/合成源 + 单测（NYCD-201） (c5785f7)
- feat(win+ffi+壳): 光标烘焙开关、只读光标来源、FFI 快照、宿主/客户端接线（NYCD-201） (fa261a6)
- feat(desktop): 桌面壳本地合成光标（NYCD-201） (18e5ec1)
- feat(android): 主控端本地合成光标（NYCD-201） (42825ec)

### 修复
- fix(android): 摄像头画中画 + 声音可观测（NYCD-198） (503f2d1)
- fix(pairing): 配对码规则按评审重做（6–64 码点、只折 ASCII、四端共读一份向量） (46980d7)
- fix(video): 摄像头单独一条发送道 + 保底配额 + 逐流计数 (cc44f95)
- fix(camera): 关键帧位 + Surface 复用，画面终于出得来（两个根因都在上一批） (48eb01b)
- fix(srp): 失败原因分档，Android 侧口令走同一套规范化 (bb8e489)
- fix(cursor): 指针真的会动、也只见一个 —— 现场四处断点全修 (f413a7c)

### 文档
- docs: 光标通道 §3 改已实现 + 如实标出运行期回退未实现（NYCD-201） (fb89dd4)

### 合并批次
- merge: NYCD-198 Android 主控摄像头画中画 + 声音可观测 + 配对码四处统一 (5e76c19)
- merge: NYCD-200 编码器默认硬编 + 自适应单一决策器 + 指针移动强制出帧 (90e809a)
- merge: NYCD-198 第二批（配对码四处统一 + 摄像头独立发送通道 + 声音可观测） (4231f0f)
- merge: NYCD-198 摄像头最后一跳闭环 + 直连文案 (eeda1d1)
- merge: NYCD-201 光标通道闭环（schema_rev 26） (a868829)

### 发布
- chore(release): 版本 0.5.1 -> 0.5.2（versionCode 502） (b3ce26a)

### 其他
- NYCD-200 B+C：硬编默认 + 单一自适应决策器 + 指针强制出帧 (cd24e57)

## [0.5.1] — 2026-12-09

### 新功能
- feat(android): NYCD-197 被控端屏幕录制默认整屏捕获 (ce01c0f)

### 合并批次
- merge: NYCD-197 Android 14+ 屏幕录制默认整屏捕获 (2f95636)
- merge: NYCD-197 版本 0.5.1 / 501 (ef0108b)

### 发布
- chore(release): 0.5.1 / 501 (7f02e8d)

## [0.5.0] — 2026-12-09

### 新功能
- feat(android): NYCD-161 连接页重排为「角色 × 连接方式」，直连与信令分开 (fed8568)
- feat(android): NYCD-163 直连（不经信令）+ 发布签名接管道 (8d85103)
- feat(desktop): NYCD-169 被控端「直连」区块：端口就地可改（默认 7812） (ca83dff)
- feat(session): 被控端打洞与中继并发（打洞独占线程 + 取消信号）NYCD-170 (d0eb2f8)
- feat(ui): NYCD-172 被控页分段布局，媒体授权搬到被控页并补齐 --allow-audio (62082f5)
- feat(host): 会话 TLS 身份持久化，pin 跨重启不变（NYCD-171） (7799513)
- feat(icons): NYCD-173 三端图标换成 ycdesk 的 YC 字形 (a39ea81)
- feat(controlled): NYCD-174 媒体授权卡移出分段，两种连接方式共用一张卡 (c635f9a)
- feat(android): 服务器列表可见化，任意一台可删/改名/一键存建议值（NYCD-175） (1a05a5f)
- feat(ui): NYCD-176 说明文字收进问号图标（InfoTip） (6f94229)
- feat(desktop): 桌面主控端经信令服务器连接（NYCD-178） (7bf6087)
- feat(ui): NYCD-177 被控页文案压缩——说明进问号（6 处 + 媒体授权两页同口径） (6dfbab1)
- feat(ui): NYCD-182 桌面端信令服务器列表，删掉设置里的信令设置 (948cc52)
- feat(android): NYCD-183 信令服务器列表补 name/pin，删掉重复的信令设置 (10ebabf)
- feat(android): 界面改成 ycdesk 布局（令牌 + 顶栏/底部导航 + 设置按角色重排） (2ef3b26)
- feat(android): 主控页改下拉选择信令/直连，设置页收口（NYCD-186） (82e6d97)
- feat(ui): NYCD-184 桌面端换成 ycdesk 界面与布局 (be4b0d6)
- feat(ui): NYCD-184 第三批（版本号/配对码/设备信息/日志入口/媒体开关） (29dc4dc)
- feat(ui): NYCD-184 服务端身份不用手填（内置配置 / 已保存 / 高级手填 / 未确认） (c2debe4)
- feat(ui): 被控端的信令服务器列表搬进「经服务器注册」这张卡（NYCD-184） (11263da)
- feat(android): NYCD-193 被控端无障碍注入（手势合并 + 坐标换算） (5a91c0f)
- feat(android): NYCD-193 被控端信令注册（TLS + pin、断线重连、安全失败终态） (53f6c10)
- feat(android): 被控端契约与 HostSession（TLS 1.3 + SRP + 前台服务）（NYCD-191） (a0b4e53)
- feat(android): 被控页接线端口/配对码/指纹/权限与通知断开（NYCD-191） (ebf6f84)
- feat(android): NYCD-193 AccessibilityInputSink 直接实现 net/host/InputSink (8ec208d)
- feat(android): 按规格落地 FrameSource 契约（191 未落地前的占位，NYCD-192） (9fb2341)
- feat(android): 采集几何与编码参数映射（纯 Kotlin，可 JVM 单测） (df87054)
- feat(android): Annex-B 参数集前缀与缓存 (bc1a51a)
- feat(android): 采集相位状态机与媒体授权闸门 (d079bb7)
- feat(android): 音频口径（48k/16bit/单声道/10ms 块）与块时间戳 (1f317e2)
- feat(android): 编码器重建策略（降规格真的重建） (f011a31)
- feat(android): 屏幕采集 + H.264 编码 + 麦克风采集 + FrameSource 拼装 (d87b648)
- feat(android): AndroidHostFrames 接上 191 的 HostFrames 接缝（getMediaProjection 那一跳） (168e43e)
- feat(android): 被控端接上 NYCD-192 帧源，能力位按实际交付上报（NYCD-191） (0ec08a0)
- feat(android): 接上 NYCD-193 输入注入与信令注册（NYCD-191） (b39cba8)
- feat(android): 会话结束自动回 IDLE，版本提到 0.5.0/500（NYCD-191） (58b6f82)

### 修复
- fix(android): 版本推导与 NycdVersion 逐条一致；新测试去掉重复头部 (52f7548)
- fix(upgrade): SHA256SUMS 认 sha256sum 的二进制模式与 coreutils 转义（NYCD-162 生产 --apply 失败） (6df7485)
- fix(p2p): 客户端真正提交 punch_offer，两端会话走 UDP（NYCD-166） (6182876)
- fix(desktop): NYCD-168 被控端给出可复制的连接串，端口 0 的文案与行为一致 (5be2b65)
- fix(desktop): NYCD-168 信令那一行改成一个状态一句话（消除「(未配置)（已注册）」） (45a4742)
- fix(android): 蜂窝网选路竞速——判定不再 fail-open、中继不再排在打洞/直连后面（NYCD-167） (71f19d1)
- fix(ui): NYCD-179 信令记忆路径不再切字符串——修 Windows 启动即白屏 (d37a90e)
- fix(android): NYCD-183 编辑对话框的身份状态与列表行同一口径（manifest 来源要说出来） (1d17f7a)
- fix(android): NYCD-183 信令身份判据与已合并的桌面端对齐（任何服务器没有 pin 都不连） (b39fba5)
- fix(android): NYCD-183 拒绝文案与桌面端统一（…，不能使用） (b01d155)
- fix(ui): NYCD-182 升级不再失效——迁移带上建议值 pin，身份来源收窄到列表/manifest (072a6d7)
- fix(desktop_ui): NYCD-187 可执行文件解析与进程盘点按平台取候选 (87c9b82)
- fix(android): 修下拉只一条/添加即覆盖/默认服务器删不掉/新建预填，pin 改自动驾驶（NYCD-186） (65ec31f)
- fix(android): 日志盒可收起、去掉三角、记住展开态；角色选择改名主页；返回手势改两级（NYCD-186） (9d394da)
- fix(android): 整页日志能关掉了、删掉日志盒的展开/收起（NYCD-196） (769a6f6)
- fix(linux): 让 Linux 宿主工程真的能建出 nycdesk_client 与可加载的 FFI .so（NYCD-194） (6e5cd78)
- fix(linux): X server 重启不再带走被控端，重开连接后按键落在新尺寸的屏上（NYCD-194） (61b9dfa)
- fix(linux): 补齐信令两源文件，Linux 主控端才链得上 (4c64811)
- fix(desktop): Linux 上 CPU 帧被 Texture 分支挡掉（白屏），并修正两份 smoke 的版本字面量 (4a8bd59)
- fix(android): NYCD-193 DEVICE_OFFLINE 属于可重试（服务端 Sweep 后要重新注册） (ae4e25c)
- fix(android): 被控端夹具的记账容器改用 COW，消掉测试线程迭代竞态（NYCD-191） (ff46b4b)
- fix(android): 模拟机上跑通被控端 TLS + 首帧，三处状态接上被控状态（NYCD-191） (410c612)

### 重构
- refactor(dedup): NYCD-165 抽 8 处公共段，dup 余量 19 → 1140 (ba6e190)
- refactor(dup): 抽公共段把 dup 从 21843 降到 20503（NYCD-188） (4755f85)
- refactor(android): 删直连地址/端口输入框、主控页详情卡、设置启动段（NYCD-186） (d6df37d)
- refactor(ui): NYCD-189 删重复输入框与详情卡、清设置「启动」小节 (de1140c)
- refactor(ui): NYCD-189 收尾——诊断并进日志、预览搬到设置、ui-ia 文档对齐 (b2cf779)
- refactor(net): NYCD-193 抽出 TlsWire，注册/主控共用一条 TLS+NDJSON 传输 (4d14e2c)

### 文档
- docs(win_media): 补回 DefaultAppDataDirectory 的「为什么不用 getenv」注释 (f386f4c)
- docs: NYCD-168 报告 (3b7144c)
- docs(android): 把日志盒展开态的 KDoc 挪回它自己的函数上（NYCD-186） (2013c24)
- docs(linux): 把 Linux 桌面壳从「未验」改成实测数字（NYCD-195） (2e54199)

### 合并批次
- merge(cleanup): NYCD-165 去重——8 处公共段抽出，dup 余量 19 → 1140（阈值未动） (a449436)
- merge(android): NYCD-163 真·无信令直连（TOFU pin + SRP，结构上不建信令）+ 发布签名管道 (6dc05fb)
- merge(upgrade): NYCD-162 第七批——SHA256SUMS 二进制模式/转义行 + 退出码 7 + 接缝端到端用例 (d46dd2f)
- merge(native): NYCD-166 打洞真的走通——emu 下客户端提交端点、悬垂时钟、空 SNI、探测串行四类根因 (d49eeeb)
- merge(desktop): NYCD-168 被控端端口文案与可复制连接串 + 信令状态一句话 (ce3896a)
- merge(android): NYCD-167 候选可达性判据 + 互斥传输腿竞速（中继让位 300ms）+ 诚实的进度文案 (e97bbc7)
- merge(desktop): NYCD-169 被控端直连区块——端口就地改/实际生效值/占位显式失败/一键重启被控 (1bf3cbf)
- merge(native): NYCD-170 宿主打洞与中继真正并发（PunchLeg 独线程 + 可取消），session_race 仲裁 (fe7b522)
- merge(desktop): NYCD-172 被控端分段布局 + 摄像头/麦克风授权上页面 + --allow-audio 通路 (c518636)
- merge(native): NYCD-172 宿主持久身份（PKCS#12 单文件）——pin 不再随重启变，损坏不静默重建 (bc38080)
- merge(brand): NYCD-173 ycdesk 图标上三端（mipmap+adaptive、桌面 ico、托盘两态、生成脚本与出处） (f027003)
- merge(desktop): NYCD-174 媒体授权卡移出分段——两种连接方式都可见 (bb8e35b)
- merge(android): NYCD-175 服务器列表可见化——每台一行、独立改名/删除、建议值一键保存 (0771e79)
- merge(desktop): NYCD-176 说明文字收进问号 tooltip（14 处搬迁 + 1 处重复删除） (6000227)
- merge(desktop): NYCD-177 被控页文案压进问号 + DOC/STATUS.md 进度更新 (ab1cc76)
- merge(chore): NYCD-181 抽公共段止血（dup 余量 45→1474，win_media LOC 余量 53） (9a42e50)
- merge(desktop): NYCD-182 信令服务器列表（三端同口径）+ 删掉设置里的信令设置 (a76679c)
- merge(android): NYCD-183 信令服务器列表补 name/pin 与缺 pin 不可选判据 (b6f2a0d)
- merge(desktop): NYCD-182 v2 迁移带上 pin + 身份来源收窄到列表/签名 manifest (a692daa)
- merge(android): NYCD-185 界面改成 ycdesk 布局 + 设置按角色×模式重排去重 (7a7d6b7)
- merge(android): NYCD-186 下拉选择信令服务器与直连目标 + 设置页精简 + 连接历史迁移 (b7cd753)
- merge(desktop): NYCD-184 界面改成 ycdesk 布局 + 设置按角色×模式重排 (d968744)
- merge(desktop): NYCD-187 可执行文件解析与进程盘点支持 Linux (33dfdf0)
- merge(android): NYCD-186 修下拉覆盖/删不掉建议值/新建预填 + pin 自动驾驶 (328c7d2)
- merge(android): NYCD-186 首次确认中止握手抽成唯一实现 + 两条断言 (d848563)
- merge(chore): NYCD-188 抽公共段（dup 余量 -317→1068） (7486d3e)
- merge(android): NYCD-186 删直连输入框与重复详情行、清启动设置段 (5fbe50b)
- merge(desktop): NYCD-189 删信令手填框与详情卡、清启动设置、界面预览移到诊断 (361a766)
- merge(android): NYCD-186 日志盒可收起、角色选择改主页、返回手势两级确认 (64c5563)
- merge(android): NYCD-186 KDoc 归位（零行为变化） (f394bc5)
- merge(desktop): NYCD-184 服务端 pin 自动填写 + 被控端信令列表并入注册卡 (7a47800)
- merge: NYCD-196 整页日志可关闭、删掉日志盒展开/收起 (b808735)
- merge: NYCD-194 Linux 被控端 × 桌面主控端交叉验证（W→L、L→L） (842b84a)
- merge: NYCD-195 Linux 主控端 × Windows 被控端交叉验证（L→W） (b057471)
- merge: NYCD-191 Android 被控端会话宿主 (16a9965)
- merge: NYCD-192 Android 屏幕采集与 H.264 编码 (8b1c556)
- merge: NYCD-193 Android 输入注入与信令注册 (e827481)
- merge: NYCD-193 输入注入与信令注册进 191 接线分支 (8c3617d)
- merge: NYCD-191 竞态修复 + 192 帧源接线 + 193 注入/信令接线 (17c74c7)
- merge: NYCD-191 被控端在模拟机上跑通（TLS 1.3 + SRP + 30 帧） (081c366)
- merge: NYCD-191 收尾（会话结束自动回 IDLE + 版本 0.5.0/500） (73b2bb6)

### 其他
- build(linux): ffi_linux_smoke 补 tests/support 头文件搜索路径 (7fb3d4f)
