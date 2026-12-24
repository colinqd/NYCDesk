# Windows 安装：登录自启与"被控端常驻"

## 装的时候会发生什么（用户必须被告知的一句话）

安装包默认按「**启用远程解锁服务 + 被控端入口**」的样子安装，因此**装机时需要一次管理员授权**
（把 `NYCDeskInput` 远程解锁服务登记进 SCM，并给安装者本人账户授服务控制权限）。
这一次授权换的是**以后不再弹 UAC**：设置页里开关服务、开关自启都是普通权限操作。

> **自启与安装都不等于授权。**
> 每次进程启动都停在「未被控」，必须有本机用户亲手点一次「允许被控」，
> 否则本机不监听端口、不接受任何远程输入。授权也不落盘：重启 App 即回到未被控。

## 两个脚本

| 脚本 | 作用 | 是否需要管理员 | 幂等 |
|---|---|---|---|
| `install-autostart.ps1` | 注册计划任务 `NYCDesk`：登录时启动 + 崩溃后自动重启（最多 3 次） | 通常不需要；提示拒绝访问时用一次管理员 | 是（`/F` 覆盖同一定义） |
| `uninstall-autostart.ps1` | 删除计划任务 `NYCDesk` 与 App 自己写的 HKCU Run 键 | 通常不需要 | 是（都清一遍，不存在也算成功） |
| `install-wer-dumps.ps1` | 配置 WER LocalDumps：`nycdesk_desktop_ui.exe` / `nycdesk_host.exe` 崩溃时写 minidump 到 `C:\ProgramData\NYCDesk\dumps` | 需要（写 HKLM） | 是（同一组值覆盖写回） |

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File install-autostart.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File install-autostart.ps1 -Exe "C:\Program Files\NYCDesk\nycdesk_desktop_ui.exe"
powershell -NoProfile -ExecutionPolicy Bypass -File uninstall-autostart.ps1
```

两个脚本都支持 `-WhatIf`：只打印将要做的事情，不落任何改动。

崩溃转储（可选，管理员）：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File install-wer-dumps.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File install-wer-dumps.ps1 -WhatIf
```

`DumpType=1` 是 mini dump（默认），`-DumpType 2` 是完整内存转储；转储目录默认
`C:\ProgramData\NYCDesk\dumps`。壳没有自己的崩溃处理器，这一项是它唯一的崩溃落盘路径。
注意该目录是共享目录，`BUILTIN\Users` 有修改权限（WER 以崩溃进程用户身份写盘并轮转），
转储可能含配对码/TLS 会话材料等敏感数据；多用户机器应收紧 ACL 或改用每用户目录（见 `docs/release.md`）。

## 为什么是计划任务 + 托盘，而不是 Windows 服务

被控端要做的是**捕获用户会话的桌面 + 向用户会话注入键鼠**。Windows 服务跑在 Session 0，
既抓不到用户桌面，注入也落不到用户的会话里——把它做成服务只会得到一个"装好了但控制不了"的东西。
所以常驻的形态是：**用户会话里的 GUI 进程 + 托盘常驻 + 登录自启 + 崩溃自动重启**。
真正的"服务"只有远程解锁那一块（`NYCDeskInput`），它做的是锁屏界面上的输入，与桌面捕获是两件事。

## 三种"离开"的区别（用户最常问的）

| 动作 | 发生什么 |
|---|---|
| 关闭窗口 | 最小化到托盘。**仍在等待/被控**（托盘图标变红点），远端不受影响 |
| 托盘菜单「退出 NYCDesk（停止被控）」 | 先断开（杀宿主进程），再退出 GUI |
| 页面上的「断开被控」 | 只结束这一次授权，GUI 继续运行、停在托盘 |

## 验证口径（本仓库的规矩：没跑过就写 DEFERRED）

- 计划的**注册/删除**可以在本机真跑（`install-autostart.ps1` → `schtasks /Query /TN NYCDesk`）。
- **登录触发本身**需要注销/重启之后才能观察，构建机上不做（会让共享机器掉线）；
  报告里如实写 DEFERRED，并给出用户侧 30 秒就能做的验证步骤：
  注销 → 重新登录 → 托盘出现灰环图标（未被控）。
- 崩溃自愈同理：`taskkill /F /IM nycdesk_desktop_ui.exe` 之后 1 分钟内应自动回来
  （计划任务的 `RestartOnFailure`），托盘图标为灰环。
