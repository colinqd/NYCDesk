# CHANGELOG

本文件由 `git-cliff` 从仓库真实的提交历史生成，**不要手改**。
重新生成：`bash tools/release/changelog.sh`（装 git-cliff 的方式见 `docs/release.md` §2）。

每次交付必须同时满足三件：`VERSION`/`versionCode` 已升、本文件有该版本的实质条目、`v<版本>` 注解 tag 已打。

## [0.6.2] — 2026-12-13

### 新功能
- feat(desktop): 启动自证「只有虚拟显示器」并给出可操作提示（NYCD-243） (984cee2)
- feat(unlock): 锁屏安全桌面画面/输入通道 + Android Keystore 记住密码（COL-73/85） (9f70841)

### 修复
- fix(ci): changelog 分段只算 HEAD 可达的 tag，补两条回归用例 (da608df)
- fix(native): 会话通道 TLS 收口（COL-38/COL-40） (4efd063)
- fix(unlock): 人审修复助手 ready 时机与长文本截断；重锚 dup 基线 (a077e1d)
- fix(desktop): 提示条不带 UTF-8→UTF-16 转换，dup 余量归零（NYCD-243） (77ca204)
- fix(display): 0 条活动输出时不再请求 QueryDisplayConfig（NYCD-243） (0debfe4)
- fix(session): 四个会话建立窗口统一由单一预算派生（NYCD-250） (35e04d5)
- fix(transport): 可靠流回答本会话的打洞探测包（NYCD-250 的 CI 真根因） (912b012)

### 文档
- docs(changelog): 0.6.1 段补上发布提交本身 (f36d864)
- docs(unlock): NYCD-248 报告补 PR 与 head (37a2c1b)
- docs(display): 「间接显示拓扑 → Flutter 不出画」写进 docs（NYCD-243） (aceac8a)

### 合并批次
- merge: origin/main（0.6.1）into feat/col38-40-p2p-tls-hardening (0c0eb06)

### 发布
- chore(release): 版本 0.6.1 -> 0.6.2（versionCode 602） (6a05424)

### 其他
- Merge remote-tracking branch 'origin/main' into capy/dup-260-954cap (1923d32)
- ci: 重跑（native-mingw 的 candidate_race 计时 flake，本地同样出现过一次） (d4a4d97)
- Merge remote-tracking branch 'origin/main' into feat/col-73-85-remote-unlock (7102fa5)
- Merge remote-tracking branch 'origin/main' into fix/nycd-243-blank-first-frame (e539740)

## [0.6.1] — 2026-12-12

### 修复
- fix(release): pubspec 与 kAppVersion 跟上 0.6.0 (16a753f)
- fix(ci): changelog 门禁按「本版 tag 是否在检出里」分模式，cliff 版本收到一处 (f0dc4b0)
- fix(host): viewport 改尺寸时换新编码器并拒绝异步 MFT，转储移出崩溃进程 (b888a25)
- fix(host): 编码器重建后线上 frame_id 继续数，不许回退 (2f18f70)

### 文档
- docs(release): 0.6.0 的 CHANGELOG 段与交付要点（git-cliff 2.14.2 生成） (b18e6e8)
- docs: 四处「当前版本」跟着 VERSION 更新到 0.6.0（docs_drift 4 → 0） (db87003)

### 合并批次
- merge(fix/host-hang-viewport-reconfig): 宿主僵死根治入 0.6.1 (0df4f81)

### 发布
- chore(release): 0.6.1 版本四处 + CHANGELOG（git-cliff 2.14.2 生成） (eb1d5d0)

### 其他
- Merge remote-tracking branch 'origin/main' into fix/host-hang-viewport-reconfig (d6bab00)

## [0.6.0] — 2026-12-12

### 交付要点
- 摄像头「尚未连接」：控制页每点一次「摄像头」都弹「尚未连接，无法开关会话通道」，而宿主其实已经在推流。根因是发送端把「已发出」（`null`）当成了「没有会话」——五条媒体发送动作现在只有会话引用一个判据
- 直连首次失败不再要人手点第二次：拨号预算与握手读预算拆开，超时类失败自动重试一次；证书不匹配、配对码错这类身份失败**绝不重试**（免得把「证书变了」洗成「连接超时」）
- 锁屏解锁后黑屏（0.5.15 已含）：宿主的关键帧闸门不再把「对端自报收到过帧」当成「上一颗 IDR 能解开」
- 文件管理器：远端目录浏览、下载到手机、上传到指定远端目录；上传落点回到 `target_dir`，建目录失败保留成因
- 会话静默回收窗口由心跳推出，信令失败留痕（不再出现「看着连着、其实已被回收」和「失败原因只剩一句超时」）
- 下一版（0.6.1）预告：宿主崩溃（MF 编码器异步停用）与硬编回落 —— `encoder=mf_software` 是**有意的取舍**，不是退化；恢复正常硬编的路径见 COL-273

### 新功能
- feat(ci): 跨端同语义一致性门禁（COL-236） (c2a6a84)
- feat(camera): COL-241 合成摄像头画四角标记与 1px 贴边白框 (2107e69)
- feat(desktop): 配对码挪到被控端页两张卡片下，改完立刻生效 (47ad4a6)
- feat(ci): COL-250 验证流水线去重——affected/full 两档 + 内容摘要复用 + 失败现场进注释 (14b12d4)
- feat(desktop): 侧栏「角色选择」改名「首页」（COL-249） (2dc27eb)
- feat(desktop,host): 被控端媒体与注入默认授权，设置页只剩全局项（COL-249） (a1379d5)
- feat(protocol): signaling.peer_state（115）把对端状态变成事件（schema_rev 28） (c6cadb3)
- feat(signaling): peer_state 在三个撮合点推送（offering / peer_arrived / peer_lost / refused） (cab12b6)
- feat(host): 等中继配对的预算跟着票据寿命走，不再每拍阻塞（COL-248） (e455da2)
- feat(desktop): 会话意图状态机——连上即终态、逐腿原因、后台重试（COL-248） (a3fea60)
- feat(android): 握手预算改成活性预算，只按前台时间记账（COL-259） (50726fb)
- feat(session): COL-254 lane 状态机（camera/audio/desktop/mute） (1f6dddc)
- feat(camera): COL-254 起流参数由会话页给出（默认 640x480/15fps） (89576b3)
- feat(session): COL-254 控制器持有 lane，断开（用户/对端）全部回 off (108eef3)
- feat(session): COL-254 工具栏四路开关 + 空态卡 + 键鼠转发跟随远程桌面 (dcdb53c)
- feat(desktop): 被控页如实反映外部宿主在服务，点被控时先问接管（COL-266） (c419e6f)
- feat(protocol): COL-255 schema_rev 29 —— host_audio / host_audio_state + HOST_AUDIO_* (cd4673c)
- feat(host): COL-255 被控端外放静音 —— Windows Core Audio + Linux 如实不支持 (8b31c49)
- feat(client): COL-255 主控端播放 —— AAC-LC 抖动缓冲 + 状态机 + Windows MF/WASAPI 后端 (26b5122)
- feat(ui): COL-255 声音 / 静音按钮 —— FFI v1.22 + 真值驱动 (d179c04)
- feat(android): COL-255 支持 host_audio / host_audio_state（远端外放静音） (47ddccf)
- feat(ci): boundary/metrics 平台层 LOC 改为按目录预算表（[boundary].platform_loc_budget） (82b0e06)
- feat(COL-267): 会话控制页五通道独立启停，连上不自动进画面 (9bd5f09)
- feat(android): 键盘面板改成本地草稿+发送键、8 列键位表、可拖并记住位置（COL-265） (aadf311)
- feat(desktop): 信令服务器身份自动识别（TOFU）——不用再手抄 pin（COL-277） (9427c22)
- feat(android): 全键盘字母数字页 —— 组合键终于发得出来（COL-278） (faa3933)
- feat(android): 画面层底栏只留键盘/鼠标/解锁/更多（COL-279） (a7ccdd6)
- feat(android): 摄像头小窗可拖动，落点恒在 stage 内（COL-280） (8017db8)
- feat(android): 控制页改成两列网格、砍掉常显说明（COL-282） (f13fd63)
- feat(android): 通道改系统开关行；组合键改成一次性修饰（COL-284） (f69118f)
- feat(file-manager): 远端目录浏览 + 下载到手机 + 上传到指定远端目录（schema_rev 30） (cbe1d97)

### 修复
- fix(android): COL-241 摄像头小窗给控件留一条，画面不再被 × 与 label 盖住 (cf96ea8)
- fix(signaling): COL-242 设备重新注册时清掉该码的失败计数 (84152a3)
- fix(android): COL-242 断线文案只认错误码，限流不再说成「配对码无效」 (04c720a)
- fix(host): COL-242 会话判活移出媒体循环（peer_silent / host_stalled） (801151d)
- fix(android): COL-242 调试手势注入口移出平台目录（platform_loc android 15106→14451） (deb72c2)
- fix(ci): runall 每个门禁只跑一次，新增 --gate-lines (afeeb40)
- fix(ci): --platform wsl 只选 Linux 专属步骤 (2e725a8)
- fix(p2p): 打洞「打通」只认同一个地址上的两向证据（COL-243） (6e5fc30)
- fix(host): 打洞通道先要「对端开口」，并在握手失败时退回中继（COL-243） (b32590f)
- fix(android): 可靠流首包发往真正打通的地址；打洞有总预算并回落中继（COL-243） (b290957)
- fix(host): 退出漏斗 + 别让一次失败连接带走整条宿主 + 崩后保住授权 (27c2715)
- fix(native,ci): d3d_scale 无显卡时登记 SKIP；注解按关键字截取失败段落 (93a230b)
- fix(native,ci): d3d 用例按硬件适配器判跳过；flutter-build 加 VS 探针 (593f0b7)
- fix(desktop,android): MSVC 加 /utf-8；会话结束原因只记第一条 (c431994)
- fix(android): COL-247 每次启动回到竖屏，删掉方向偏好的跨启动落盘 (514a905)
- fix(ci): COL-250 返工——lint 车道进本地集合（ruff 红本地可见）+ CI job 覆盖表 (431c1ce)
- fix(ci): COL-250 PR review 5 条——执行器/依赖/--only/并发写缓存/摘要按车道输入 (be496a2)
- fix(ci): COL-250 车道摘要漏夹具输入——tests/ 进输入集合，声明不全的车道不进缓存 (117d129)
- fix(ci): COL-250 verify_test 在 linux 上的红 + 失败行进汇总块 (ccd399d)
- fix(ci): COL-250 flutter-build 复用旧宿主 exe——消费产物 sha256 进摘要 (39cbf73)
- fix(ci): COL-250 consumes 核对全（host/client/ffi 三件）+ 用例能抓漏 (8c04953)
- fix(ci): 门禁收尾——敏感词、schema_rev 上限与用例夹具复用 (3552fbd)
- fix(signaling): sweep 与 DetachPeer 走同一条连接清理路径（review #1） (d7b9bdb)
- fix(desktop): 后台重试与用户点按钮共用同一个在途守卫（review #2） (67e2305)
- fix(ci): COL-252 钉死 native-mingw 的 gcc + 失败现场进注释（含 LastTest.log） (cb82b58)
- fix(ci): COL-252 钉 GCC 整族（16.2.0-7）+ 装完自检家族一致性 (04df382)
- fix(ci): COL-252 pin 脚本先建 build/ci 再写工具链表（干净检出时目录不存在） (c76c4b0)
- fix(ci): COL-252 mingw.ctest 重试止血（until-pass:2）+ 重试必须可见 (7a2900b)
- fix(desktop): 首次成功连接不再丢会话摘要（PR #3 review #1，high） (3545d5f)
- fix(desktop): 重试周期进行中再点连接不再卡在「连接中」（PR #3 review #2） (f537d84)
- fix(signaling): refused 判定与提交顺序无关（PR #3 review #3） (1387cda)
- fix(android): 通道硬预算到点按「这条路没成」回落，不再把整次连接报废（COL-259） (ad5e751)
- fix(android): 会话通道超时给独立文案，非 pin 失败不再贴 pin 诊断（COL-259） (c9a137b)
- fix(android): 保活前台服务把「起没起来」写进日志，被拒时降级不崩（COL-259） (c280e6c)
- fix(android): 前台服务降级只接 SecurityException / IllegalStateException（detekt） (de68f84)
- fix(android): 交接超时的结构化信息活过改拨（COL-259，PR review 第 1 条） (0b922b1)
- fix(ci): COL-253 msvc.ctest 加 --repeat until-pass:2（沿用 COL-252 留痕四件套） (b3d4a61)
- fix(camera): COL-254 旧会话的迟到起流回调不得改新会话 lane（PR #5 review） (f89a9fc)
- fix(android): 只有连接类失败才被改写成「超时」——SRP/配对码失败不再被掩盖（PR #8 review） (f9151ba)
- fix(ci): COL-261 review 两条——传输中断改为重试，补 5 条必红用例；job 预算算式写进文档 (c025bcb)
- fix(session): COL-254 跨 await 的 lane 写入全部加会话代次护栏（PR #5 review） (9cc3b64)
- fix(ci): affected.json 补下载器/钉包脚本输入；verify.py 的 local_skip 探测改走 Git Bash (9eebd17)
- fix(ci): verify.py 车道执行与 local_skip 探测用同一份 shell 解析 (f7d63ef)
- fix(test): ForwardingHost 里两处换行转义（抽公共段时被 shell 吃掉） (3ff1c7e)
- fix(test): ForwardingHost 双向转发必须同时在跑（先 join 一个方向会把握手卡满超时） (b700e74)
- fix(ci): 缺 Git Bash 时明确跳过，不再吞 SystemExit 退回裸 bash (c2995c7)
- fix(ci): review 三条——干净 runner 上的断言、`./脚本` 丢路径、理由里的退格 (c4ef096)
- fix(ci): 断言里那个退格写成 chr(8)，源码不留控制字节 (a5c95e0)
- fix(android): 打洞那一条腿的超时不许盖住后来的明确拒绝（PR #5 review） (cf9ec34)
- fix(test): 跨链路竞速用例把计时钉在夹具上（ForwardingHost.acceptDelayMs），修 CI android-unit 红 (62188c1)
- fix(COL-255): review 5 条 —— 音频帧从自己那一路取、MF 引用只放自己的、静音初值与老被控端拒收、播放设备丢失上报 (bba72f0)
- fix(COL-255): 渲染环在超时那一拍查设备，WAIT_FAILED 不再被 nullptr 吞掉 (67344b9)
- fix(session): 对端说「我没有参考帧」时按需 IDR 闸门不再退避（COL-264 锁屏解锁后黑屏） (7dc1ba0)
- fix(desktop): 接管来的宿主也能看到日志——按 PID 追读磁盘上的 host-*.log（COL-272，0.5.14） (251dd01)
- fix(android): 控制页也能看摄像头——小窗不再只建在画面层（COL-273） (88d7fe3)
- fix(desktop): 窗口从最小化恢复后强制重绘（COL-275） (d226c43)
- fix(android): 删掉底栏清理留下的死参数与死函数（lint 红） (c55f869)
- fix(native): 「等对端首个字节」的窗口由打洞预算推出（COL-257） (e106aff)
- fix(signaling): 顶掉一条已经收尾的连接不再算 supersede（COL-263） (33bcd91)
- fix(COL-270): 分诊档位补 result.level 回退——实测本仓 SARIF 的 rules 表是空的 (da9c758)
- fix(COL-270): 规则改从 tool.extensions 读 + level 回退，分诊不再整齐地标「低」 (2d2bb60)
- fix(COL-270): 明细注解只在 sev>=9 发 error，并把真实分数写进 §11.4 样本 (87490ee)
- fix(android): 换 Surface 后的新解码器自己请求 CSD+IDR（COL-264） (7a980f8)
- fix(android): 参数集缓存跨线程可见 + 换会话清空（COL-264 自审） (d708ab3)
- fix(file-manager): 下载续传起点两边对齐 + 修掉 main.cpp 里被 shell 吞掉的 \n (d8c9cca)
- fix(android): 媒体发送成功不再被报成「尚未连接」 (d0a85c9)
- fix(android): 直连拆开拨号预算与握手读预算，超时类失败自动重试一次 (8f17976)
- fix(android): 直连的「身份类失败绝不重试」补上证书类这一类 (0589e4a)
- fix(files): 上传落点回到 target_dir，建目录失败保留成因（COL-98） (d35fbae)
- fix(session,signaling): 静默回收窗口由心跳推出 + 信令失败留痕（COL-242 第三轮） (455b7d5)

### 重构
- refactor: COL-255 抽出 Core Audio 共用件与 Dart 会话夹具，压回 dup 余量 (865e801)

### 文档
- docs(ci): 记录打洞的两道硬预算与判定口径；dup 基线/rules 锁按本轮实测重签（COL-243） (e3d49bb)
- docs: 协议版本声明跟上 schema_rev=28 与 60 条消息（PR #3 review #4） (6e6a4d4)
- docs(lan-direct): 两道硬预算到点是「这条路没成」+ 会话通道超时的说法与 FGS 证据（COL-259） (9c92134)
- docs(renders): COL-254 三态截图（按钮灰度/可点/空态卡） (b1deb52)
- docs(ci): rules.lock 的 dup_tokens 理由与实际记录对齐（只改文字，数字未动） (20f07a6)
- docs(test): COL-256 类注释里指的宿主用例改成真实存在的名字 (c483315)
- docs: 自审两条——cursor_fallback 的历史 schema_rev 写错、STATUS 生成器行日期没跟上 (2fa4703)

### 合并批次
- merge: COL-238 补 0.5.5 CHANGELOG 段与 tag (b8e5ee1)
- merge: COL-236 跨端语义一致性门禁（第 11 门，44 组配对） (508751b)
- merge: COL-235 文档维护与清理（docs_drift 0/34、删除 3 个零引用文档） (23487f5)
- merge: COL-241 摄像头小窗控件不再压画面（18%→0） (1a48f20)
- merge: COL-242 静默对端看门狗 + 配对码限流误报（服务端 reset + 错误码分类） (a97e55c)
- merge: COL-242 调试注入口移出平台目录（android 15106→14451） (2714658)
- merge: COL-239 远端 CI（steps.json 单一真源 + ci_local.sh + 8 job） (4d2642a)
- merge: COL-243 打洞判据收紧 + 首包地址取 punchedPeer + 中继重新取票 + 客户端 8s 预算 (5f5e89e)
- merge: COL-242 宿主退出取证 + 崩后保住授权（配对码不清空） (8c665dc)
- merge: COL-239 远端 CI 8/8 全绿（唯一门禁执行者） (839f31b)
- merge: COL-244 配对码改为两张卡片下直接录入（设置页入口删除） (17d1c3f)
- merge: COL-247 App 启动恢复竖屏（删除方向偏好落盘） (c4cd227)
- merge: COL-250 验证流水线去重（affected 档 + 摘要复用 + annotate 补齐） (b06b57b)
- merge: COL-250 返工（ruff 车道 + E501 + CI/本地一致性表） (abe6c31)
- merge: COL-250 review 返工（执行器/依赖/--only/并发/车道摘要 5 条） (b3a96c7)
- merge: f8569e0a (33799b0)
- merge: col-249-shell-trim (f866461)
- merge: COL-250 全部返工（不含 COL-248） (35e53f4)
- merge: feat/col-248-peer-state (323337e)
- merge: COL-250 夹具输入进摘要 + native-msvc 不进缓存 + verify_test 平台无关 (ed9aa20)
- merge: COL-250 flutter-build 消费产物进摘要（review low 项） (802d680)
- merge: COL-250 consumes 补 client exe + required/optional 语义 + 防漏用例 (b4eb49f)
- merge: COL-248 连接判定阶段 1（peer_state + 会话状态机 + 两轮 review 修复） (f488e3e)
- merge: COL-252 钉死 msys2 gcc 15.2.0 + 失败用例可读 (5ee2770)
- merge: COL-252 整族钉死 UCRT64 工具链 16.2.0-7 + binutils 2.47-5 (c1795fa)
- merge: COL-252 ctest 重试止血（重试必须留痕） (f18163a)
- merge: COL-248 第三轮 review 修复（4 条） (141d311)
- merge: COL-254 批次A 会话工具栏（lane 状态机 + 桌面开关 + 摄像头，冲突已解） (38884c5)
- merge: COL-253 msvc.ctest 重试止血（留痕复用） (8ae3835)
- merge: COL-253 超时预算 + 自检（job/ctest 容得下重试） (2fb495d)
- merge: COL-254 修 review medium（旧摄像头超时不得关新会话 lane）+ 会话代次守卫 (7dc8b87)
- merge: COL-259 交接超时不再报废整次连接 + 文案去 pin 误归因 + FGS 证据 (777aee3)
- merge(COL-261): lint jar 缓存与 INFRA 退出码；changelog 门禁 MSYS 路径修复 (4632fde)
- merge: next/0.5.12（COL-261 lint/缓存）合入 COL-259 第二轮 (bf2e03a)
- merge(COL-261): review 修复 —— 传输中断按基础设施重试；msvc 预算算式入文档 (b9f110d)
- merge(COL-254): 摄像头 lane 跨 await 写入补会话代次护栏（review medium） (58349e9)
- merge: next/0.5.12（COL-254 摄像头 lane）合入 COL-259 (e7b409e)
- merge(COL-259): 活性预算 + deadline 结构化事实 + 专用文案；SRP 失败不再被改写成超时 (cc02c79)
- merge(release): 0.5.12 版本号 + affected 输入补全 + rules.lock 理由 + verify 执行 shell 解析 (1c619f3)
- merge(COL-256): 二次连接回归用例（原生中继配对窗口 + Android 中继不提前开拨） (90c8771)
- merge(COL-256): 修正 SessionRelayWaitTest 注释里不存在的宿主测试文件引用 (a54b0fc)
- merge(verify): 缺 Git Bash 时车道以可照做的理由 SKIP，绝不退回 System32 WSL bash (a8ab0b7)
- merge: next/0.5.12（0.5.12 版本号批次）合入 COL-259 第四轮 —— 超时 vs 明确拒绝 (ee736d5)
- merge: next/0.5.12（COL-256 二次连接回归用例）合入 COL-259 第四轮 (a784ef5)
- merge: next/0.5.12（a8ab0b70，verify 车道 SKIP 口径 + COL-256 注释修正） (935dada)
- merge(COL-259): 打洞超时不再吞掉明确拒绝 (8104e54)
- merge(COL-255): 声音（Windows AAC-LC 播放）+ 静音（协议 29 首个协议变更） (f04990e)
- merge(COL-264): 锁屏解锁后黑屏 —— 对端明说没有参考帧时不再按帧数退避 (a5fcdb4)
- merge(COL-257): p2p_host_link 判据改为事件栅栏（不再要求两端同一调度窗口） (08613fb)
- merge(COL-267): 会话控制页 —— 远程桌面/声音/摄像头/静音/文件互传 五通道独立启停 (6ab08e8)
- merge(COL-265): 键盘面板 —— 本地草稿+发送键、8 列键位表、可拖并记住位置 (590951f)

### 发布
- chore(release): 版本 0.5.5 -> 0.5.6（versionCode 506） (cebd1ec)
- chore(release): 版本 0.5.6 -> 0.5.7（versionCode 507） (fcc2ecf)
- chore(release): 版本 0.5.7 -> 0.5.8（versionCode 508） (e96e2af)
- chore(release): 版本 0.5.8 -> 0.5.9（versionCode 509） (d904879)
- chore(release): 版本 0.5.9 -> 0.5.10（versionCode 510） (b5dd374)
- chore(release): 版本 0.5.10 -> 0.5.11（versionCode 511）+ 文档 schema_rev 28 同步 (d1d9ea6)
- chore(release): 版本 0.5.11 -> 0.5.12（versionCode 512） (74a07b8)
- chore(release): 版本 0.5.12 -> 0.5.13（versionCode 513）+ schema_rev 口径统一到 29 (66da41e)
- chore(release): 版本号 0.5.14 → 0.5.15（versionCode 515） (975fa6e)
- chore(release): 版本 0.5.15 -> 0.6.0（versionCode 600） (0e24af5)

### 其他
- ci(COL-239): 步骤清单 + 执行器 + 本地镜像入口 (45fab0c)
- ci(COL-239): 重写 ci.yml——8 个 required check，命令只来自 steps.json (7f8d76d)
- ci: 触发远端 CI（仓库已转 public，计费解除） (a5e62bb)
- ci: 修远端首跑的 5 个红 job，失败原因进 annotation (0dbd74d)
- ci: 钉 runner 镜像、按 major.minor 断言 python、ninja 前缀匹配、注解带 job.status (ca35a04)
- ci: flutter job 钉 windows-2022，并断言 runner 的 VS 大版本 = 17 (cdee7a4)
- ci: win_media 由 native-msvc 上传 artifact，flutter-build 只跑 Flutter (c492c37)
- ci: 重跑（native-mingw unlock_service_json 单点失败，本地 60/60 绿，疑为 runner 侧 flake） (43ed4d4)
- style(android): 清掉 detekt 三条存量（baseline 与 .editorconfig 豁免都没动） (5453b9c)
- ci(lint): push 到 main 也跑 lint，让漂移不再藏在「只在 PR 上跑」背后 (5c96952)
- ci(COL-253): 超时预算按步骤上限推出来（mingw 18→27、msvc 22→27）+ 两条 --verify-workflow 自检 (f0d7873)
- ci(COL-261): detekt/ktlint jar 走 actions/cache；下载失败与 lint 红分成两种失败 (d7c020d)
- ci: 重跑一次（native-mingw 的 p2p_host_link 抖动，与本次改动无关） (0d77121)
- ci(boundary): 按目录登记 apps/android/app/src/main 预算 16500（COL-265，Captain 裁决） (d979533)
- ci(COL-270): 接入 CodeQL 安全扫描 (2ee2b64)
- ci(COL-270): 删掉跑不动的 Kotlin CodeQL job，并写清 Kotlin 未被覆盖 (2c8a741)
- ci(COL-270): 告警进 check-run 注解（没有 security-events 读权限也能看见） (36c064f)
- chore(lint): SessionClient 多实现一个接口后，按新签名重记 detekt 基线 (e633fff)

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
