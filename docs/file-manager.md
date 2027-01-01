# 文件管理窗口（桌面独立窗口 + Android 全屏页）

> 用户需求（2026-12-14 原话）：「点击文件后会打开单独的文件管理窗口，能够进行并且便于进行本体和远端的
> 文件操作，包括单个、批量文件、目录复制、删除、移动功能。能够区分目录和文件，能够按要求排序。」

本文只讲**界面口径**。消息、字段、错误码与语义的唯一说明是能力层契约
`handoffs/file-manager-contract.md`（rev 31）。能力层已在主干（schema_rev=38，
FFI `nycdesk_file_*` + `NYCDESK_EVENT_FILE_OP`），界面依赖那份契约，但不复制它。

## 1. 入口与承载

| 端 | 入口 | 承载 |
|---|---|---|
| 桌面 | 会话画面底部中央常驻工具条的「文件」按钮 | 独立窗口（可拖动、可缩放、带标题栏）。关闭即销毁这一份状态 |
| Android | 控制页「文件」面板里的「文件管理…」 | 全屏页（盖住页面区），返回键先关它 |

桌面为什么不用 OS 级多窗口：`window_manager` 0.5.2 只管理当前那一扇窗口，不提供多窗口；
另开一个 Flutter 引擎（`desktop_multi_window` 一类方案）会把 FFI 会话与事件流拆成两个引擎，
跨机复制还得再加一层窗口间 IPC —— 在能力层刚定稿的这一版，这笔复杂度买不到任何能力。
`FileManagerWindow` 与 `FileManagerController` 都不依赖承载方式：换成 OS 级窗口时只改
`showFileManagerWindow` 这一层（`apps/desktop_ui/lib/src/file_manager/file_manager_window.dart`）。

## 2. 布局

* 桌面：左「本机」、右「被控端」，各自独立的路径栏、面包屑、刷新、上一级。
* Android：顶部「本机 / 被控端」分段，一次显示一侧；两侧的路径、排序、选区各自独立。
  手机竖屏放不下两栏，但**语义相同**（同一条排序规则、同一套多选与动作）。

列固定为 名称 / 大小 / 修改时间 / 类型；点表头排序（同一列切升降、换一列从升序开始）。
`file_list` 的 `FileEntry` 没有修改时间字段，被控端那一列显示 `—`；能读到时间的本机侧照实显示。

## 3. 目录与文件

* 目录恒排在文件前面，**升降序不影响**这一条（资源管理器口径：点「大小 ▼」是想看最大的文件，
  不是想把目录沉到列表底部）。
* 目录的大小显示 `—`（目录没有「大小」这个事实）；类型显示「文件夹」。
* 双击（桌面）/ 单击（手机）目录进入下一级；文件行只做选择。

## 4. 选择

单选、Ctrl 切换、Shift 连选（按**屏幕顺序**取区间，锚点不在当前页时退回单选）、表头全选；
工具栏显示「已选 N 项」。刷新后选区里已经不在当前目录的名字会被剔除 ——
否则按「删除」会删到一条用户看不见的条目。

## 5. 动作、进度与取消

动作：复制到对侧、移动到对侧、删除、新建文件夹、重命名。移动 = 复制成功后再删源：
复制失败时源必须留着（单测钉住这条顺序）。

批量动作的进度带「N/M 完成 + 当前文件名」，并且有取消按钮；取消在**每一项与每个数据块之间**
检查，不是等整批跑完。结束给汇总：「完成 117/120 · 跳过 2 · 失败 1」，失败可展开看每一条的原因。

失败按条计，不中止整批：一条无权限、被占用、磁盘满，其余继续跑完并如实回报
（契约 §2.6 的 `partial` 语义）。

## 6. 同名冲突

三个选项在**同一个对话框**里：跳过 / 覆盖 / 重命名（自动加序号），并可勾「对本次全部应用」。
默认是**跳过**：覆盖是不可逆的，不该是回车就中的默认值。冲突判定在动手之前问目标侧
（`file_stat` 的 `exists`），不拿列表页里的旧值猜。

## 7. 删除是「永久删除」

契约里 `file_delete.permanent` 恒为 `true`：直接删、不进回收站。界面必须如实说
「永久删除（不进回收站，无法还原）」，并说清其中有几个目录会连内容一起删掉。
界面**不许**把它改写成「移到回收站」—— 那会让人以为删错了还能还原。

## 8. 权限拒绝与失败文案

错误码一律翻成下一步动作，不把 `file_denied` 这样的码直接摆给用户
（`describeRemoteFileError` / `fmDescribeRemoteError`）：

| 码 | 界面文案（要点） |
|---|---|
| `FILE_DENIED` | 被控端没有开启文件通道：去被控端确认「允许文件传输」是开的 |
| `FILE_ACCESS_DENIED` | 被控端没有权限访问这个位置（系统拒绝、路径不存在或不在允许范围）：换一个目录，或检查被控端权限 |
| `FILE_EXISTS` | 目标已有同名项目：换名字 / 选覆盖 / 先删目标 |
| `FILE_RECURSIVE_REQUIRED` | 目录操作要确认「含子项」 |
| `FILE_DISK_FULL` | 被控端磁盘空间不足 |
| `FILE_IO_ERROR` | 介质或跨卷删源失败，看原文 |

本机侧的失败同理：Windows 错误码 5 / 32 / 112 / 206 分别给「没有权限 / 正被使用 / 磁盘空间不足 /
路径太长」，其余保留原文 + 系统错误号。

## 9. 能力层依赖、接线与「哪一半还没通路」

界面只依赖两个接口（`RemoteFilesBinding`：`FileSource` + `FileSideOps`），不直接见协议。

### 9.1 桌面：已接上能力层

`PairingPage` 从网关取 `fileManagerChannel`（DLL 里有 `nycdesk_file_*` 才有），构造
`FfiRemoteFiles` 并作为 `remoteFiles` 传给 `SessionShellPage`。
`lib/src/file_manager/remote_files_ffi.dart` 负责三件界面不该操心的事：请求/应答关联
（先登记匹配器再入队，避免应答比登记快时丢事件）、分级超时（列表 5s、动作 30s）、
协议码翻成下一步动作。

**实测（真宿主 + 真 DLL + 真磁盘）**：列目录、新建文件夹、重命名、`file_stat` 判存在、删除
五件事都在被控端那台机器的文件系统上真的发生了。

### 9.2 跨机复制/移动（NYCD-416 已接通）

`FileSideOps` 把两件事分开：`available`（这一侧能不能做远端命名空间操作）与
`transferAvailable`（**跨机收发**通不通）。v1.28 起 FFI 补上了两条导出，跨机复制
在文件管理器里真的能走：

* **本机 → 被控端**：`nycdesk_transfer_send_to(path, target_dir, name, out_id)` 发
  `file_offer`，`target_dir` 是当前远端目录（相对被控端允许的根，`.` = 根），`name`
  是落盘名（冲突策略选「重命名」时由界面给出新名字）。被控端用与 `file_list` 相同的
  根校验，越界回 `file_reject`。
* **被控端 → 本机**：`nycdesk_file_get(path, offset)` 发 `session.file_get`；被控端回
  `file_offer`（`NYCDESK_EVENT_FILE_INCOMING`，id 与请求同一个），适配层按 id 认领后
  `nycdesk_transfer_accept(id, 本机当前目录)` 落盘。控制面板的「接收文件」弹窗会跳过
  这条已被文件管理器认领的 offer（`IncomingOfferClaimer`）。
* **目录**：协议没有目录传输消息，适配层按「建目录 + 逐文件」递归（远端 `file_mkdir
  parents=true` / 本机 `Directory.create`）；失败或取消时删掉本次已建的根目录。
* **覆盖**：接收端遇到同名只会自动加序号、不会覆盖，所以 `overwrite` 由适配层先删
  目标再传；`rename` 由 controller 先算出唯一名字，上传走 `name`、下载在落盘后改名。
* **队列与取消**：文件管理器发起的传输通过 `TransferQueueAware` 挂进会话页那条
  `FileTransferController`（控制面板能看到同一条进度与结局）；取消由适配层轮询
  `cancelled` 并调 `nycdesk_transfer_cancel`，抛 `FileOpCancelled`。
* **窗口代理**：文件管理是第二个 Flutter 引擎，传输经 `file_proxy.dart` 的
  `transfer` / `transferCancel` / `transferProgress` 三条方法过桥（主窗口执行、进度
  推回子窗口），子窗口不持有 DLL 实例。

老 DLL 缺 v1.28 导出时 `transferAvailable` 为 false，界面把「复制到对侧 / 移动到对侧」
保持灰并给出缺 `file_get` / `transfer_send_to` 的原因。

同一版里被控端内部的 `file_copy_start` 仍有缺：宿主把文件复制出来了，但主控端收不到
`file_copy_done`（`PeerSession` 的 CopyDone 分支没把结束事件交上来）。所以适配层**不提供**
远端内复制，界面也不接它；等能力层修好再加，免得用户点了等 30 分钟超时。

### 9.3 Android

`RemoteFileBrowser` 能列远端目录（`file_list`）；远端写操作走 `net/FmRemoteOperations.kt`
（`FileOpsMsg` 请求构造 → 应答按请求顺序回填）。

**远端根（2027-01-02，NYCD-512）**：宿主缺省 `--browse-root` 为空 = 整机 —— Windows 上
`file_list` 的 `.` 返回全部逻辑盘符（`C:` / `D:` …），进入盘符后路径是 `C:/Users/…`；
盘根与显式目录根一样受保护（不能删/改名/移动/复制盘根本身），其余写操作与传输在 OS
权限范围内可达任意盘符与目录。POSIX 上整机根就是 `/`。桌面壳不再把 `--browse-root` 写死成
用户主目录（`controlled_host.dart` 只传接收目录）。显式 `--browse-root <dir>` 仍把范围限制到
该目录（隔离测试/受限部署），旧客户端照常工作（schema_rev 不变，只改语义）。

本机侧的根不是某个目录，而是一张**位置表**（`files/LocalRoots.kt`，2026-12-18；NYCD-512
扩到可移动存储卷与 SAF 授权目录）：整机存储 / 可移动存储卷（SD 卡，`StorageManager` 或
`getExternalFilesDirs` 倒推）/ 下载 / 文档 / 图片 / 相机 / 电影 / 本应用目录 /
「授权目录」（`ACTION_OPEN_DOCUMENT_TREE` 持久化的 SAF tree，走 `files/FmSafStore.kt` 的
`DocumentsContract` 浏览/新建/改名/删除）。能列与否**现场探测**（`fmCanList`），读不到的
那几条当场写「要「所有文件访问」授权」并给提示；目录列不出来（权限/已删除/系统限制）
在列表区显示原因，不再静默当成空目录。`MANAGE_EXTERNAL_STORAGE` 仍覆盖内部存储与共享
目录的路径操作；SAF tree 授权给的是 `content://` 命名空间，单独走 document 树。

为什么要这一页（2026-12-16 现场）：旧版拿应用专属目录 `Android/data/<包名>/files` 当根，
那一层只有本应用写的东西，从它「上一级」会走进 Android 11+ 不允许列举的 `Android/data` ——
用户看到的就是「只能显示目录」+「到根目录后没有目录显示」。「上一级」在根上回位置表
（`fmUpWithin` 绝不越界），顶栏多一个「位置」按钮随时回到这张表。

## 10. 状态在哪里

`FileManagerController`（`apps/desktop_ui/lib/src/file_manager/file_manager_controller.dart`）是唯一状态：
两栏路径、条目、排序、选区、批量任务、冲突决策。它只依赖 `FileSource` / `FileSideOps` /
`ConflictResolver` 三个接口，因此 widget 测试能完整驱动「120 项进度」「第 2 项挂住时取消」
「冲突三选一」这些场景，而不需要起会话或加载 DLL。

## 11. 测试

桌面（`flutter test -j 1`）：

* `file_manager_model_test.dart`：目录在前 / 排序切升降 / 目录大小 `—` / Ctrl、Shift、全选 / 面包屑；
* `file_manager_controller_test.dart`：120 项进度文案、取消、冲突四态与「全部应用」、失败汇总、
  移动先复制后删源、删除汇总、未接入时的文案；
* `file_manager_local_ops_test.dart`：真实临时目录上的建/改名/删/存在性；
* `file_manager_remote_ffi_test.dart`：假通道上的请求/应答关联、超时、协议错误文案、`file_stat` 判存在、
  「跨机复制明确不可用」，以及跨机复制双向（`target_dir` 上传 / `file_get` 下载 / 目录递归 /
  覆盖 / 取消 / 失败清理 / 认领 offer / 挂控制面板队列）；
* `file_manager_proxy_test.dart`：跨引擎代理（可用性 / 进度回传 / 取消）；
* `file_manager_window_test.dart`：目录优先与 `—`、表头排序、多选计数、冲突对话框三选一、
  进度与取消、未接入时按钮灰、双击进目录，以及会话工具栏「文件」打开独立窗口 / 关窗回会话页 /
  未连接时按钮灰（入口用例与窗口用例同一个 harness，合在一份文件里跑）。

原生（MSVC ctest）：`tests/native/ffi_cross_copy_test.cpp` —— 真 host + 真 DLL + 真磁盘，
本机 → 被控端指定目录（1 KB 改名 + 10 MB 根目录）与被控端 → 本机（1 KB + 10 MB）四段，
判据是两边文件 SHA-256 相等。

Android（`:app:testDebugUnitTest`）：`FileManagerModelTest`（排序/多选/冲突/进度/路径/错误文案）、
`LocalFileStoreTest`（真实临时目录：建/删/改名、复制进度单调、取消不留半截、目录整棵复制）、
`files/LocalRootsTest`（位置表：真实目录现场探测、同一路径去重、上一级不越界、未授权提示文案）。

## 12. 三问

* **必须吗**：是。用户明确要求「点文件打开单独的文件管理窗口」，而现状只能在一次会话里收发单个文件。
* **客户需要吗**：是。原话要求本体与远端的单个/批量复制、删除、移动、排序与目录/文件区分。
* **缺了达不到要求吗**：是。当前只能浏览（`file_list`）与单文件收发（`file_offer`/`file_get`），
  没有批量与目录操作，也没有独立的操作面。
