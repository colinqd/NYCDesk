# Windows 解锁服务升级通道（`NYCDeskUpgrade`）

`C:\ProgramData\NYCDesk\upgrade\` 是 `NYCDeskInput` 解锁服务的暂存目录：计划任务
`NYCDeskUpgrade` 每分钟以 SYSTEM 运行目录里的 `apply.ps1`，发现
`nycdesk_unlock_service.exe` 就停服务、执行 `install`、复制 ctl、再启动服务。

## 为什么收紧（NYCD-357 发现，NYCD-363 修复）

旧 ACL 从父目录继承了 `BUILTIN\Users:(I)(CI)(WD,AD,WEA,WA)` 和 `CREATOR OWNER`，
同机任何普通用户都能在目录里新建 `nycdesk_unlock_service.exe`（自己拥有完全控制），
而 SYSTEM 任务会执行它 → 本地提权面。

现在的 ACL 是受保护 DACL（不继承父目录）：

```
NT AUTHORITY\SYSTEM:(OI)(CI)(F)
BUILTIN\Administrators:(OI)(CI)(F)
BUILTIN\Users:(OI)(CI)(RX)
```

即只有 SYSTEM / Administrators 能写，普通用户只读+执行；没有 `CREATOR OWNER`。
`apply.ps1` 另外做纵深防御：目录/日志属主必须是 SYSTEM/Administrators 且不是重解析点
（不满足直接退出，不往不可信目录写日志）；暂存文件必须是普通文件（拒绝重解析点）且属主是
SYSTEM/Administrators，不满足就记 `rejected ...` 并退出。

## 取舍：为什么部署改成需要管理员（UAC）

收紧后普通用户线程不能再直接往目录里拷 exe。我们选择**明确要求管理员（UAC）**，
而不是保留一个普通用户可写的 inbox 让 `apply.ps1` 校验属主/签名/哈希：

- **没有 Authenticode 代码签名证书**：仓库只签 TLS/升级清单，Windows 二进制没有 Authenticode
  签名，`Get-AuthenticodeSignature` 校验没有信任根可用。
- **哈希白名单需要另一份受保护清单**：清单本身必须放在只有管理员能写的位置，更新清单仍然要
  管理员；把清单放同一目录等于让攻击者一起替换。
- **只校验属主、保留 BU 写仍然留下太多面**：目录可写意味着可以放 `nycdesk_unlock_ctl.exe`
  （会被 `install` 一起复制进 `Program Files`）、可以占位/伪造 `apply.log`、可以制造
  DoS；`apply.ps1` 若还在同一目录，攻击者能改它（除非再搬到 `Program Files`）。
  表面收窄但边界复杂，不如直接去掉写权限。
- **代价**：部署需要用户在场点一次 UAC。`stage-upgrade.ps1` 在非管理员 shell 里会自动
  `Start-Process -Verb RunAs` 重新拉起自己，操作仍然是一条命令。

如果以后有了 Authenticode 签名证书，可以再考虑「普通用户可写 inbox + 验签」；当前不引入
没有信任根的假校验。

## 文件

| 文件 | 作用 | 权限 |
|---|---|---|
| `apply.ps1` | SYSTEM 侧应用器；安装脚本会复制到 `C:\ProgramData\NYCDesk\upgrade\apply.ps1` | 由 SYSTEM 任务运行 |
| `install-upgrade-channel.ps1` | 建目录、设 ACL、复制 `apply.ps1`、注册 `NYCDeskUpgrade` 任务；支持 `-WhatIf` / `-Verify` | 管理员 |
| `stage-upgrade.ps1` | 把新的 service/ctl 暂存到升级目录，触发任务并等待 `apply.log`；非管理员自动弹 UAC；支持 `-WhatIf` / `-NoWait` | 管理员（UAC） |
| `README.md` | 本文档 | — |

## 安装 / 修复通道（管理员）

```powershell
# 在仓库根目录；需要管理员（会改 ProgramData ACL 并注册 SYSTEM 任务）
powershell -NoProfile -ExecutionPolicy Bypass -File packaging\windows\upgrade\install-upgrade-channel.ps1

# 只看计划，不改任何东西（普通用户也能跑）
powershell -NoProfile -ExecutionPolicy Bypass -File packaging\windows\upgrade\install-upgrade-channel.ps1 -WhatIf

# 校验当前状态（管理员）
powershell -NoProfile -ExecutionPolicy Bypass -File packaging\windows\upgrade\install-upgrade-channel.ps1 -Verify
```

脚本是幂等的：重复跑只会把目录 ACL、`apply.ps1` 和任务覆盖成同一份定义。它还会：
- 拒绝升级目录或既有条目里的重解析点/意外子目录；
- 删除收紧前留下的、属主不是 SYSTEM/Administrators 的暂存 exe；
- 把目录属主校正为 `BUILTIN\Administrators`（如果原本不是 SY/BA）；
- 对既有子项执行 `icacls /reset`，让它们继承新的受保护 DACL。

## 部署新版本（管理员 / UAC）

```powershell
# 在普通 shell 里运行即可；脚本会弹 UAC，用户点「是」后以管理员继续
powershell -NoProfile -ExecutionPolicy Bypass -File packaging\windows\upgrade\stage-upgrade.ps1 `
    -ServiceExe build\win_media\unlock_service\nycdesk_unlock_service.exe `
    -CtlExe build\win_media\unlock_service\nycdesk_unlock_ctl.exe
```

脚本会：
1. 校验两个源文件存在、不是重解析点，算 SHA-256；
2. 确认升级目录存在、属主是 SY/BA、没有非 SY/BA 写规则（否则要求先跑安装脚本）；
3. 先 ctl 后 service 原子替换（service 是触发文件，最后落位）；
4. `schtasks /Run /TN NYCDeskUpgrade` 立即触发（失败也会等每分钟自动触发）；
5. 等待 `apply.log` 出现本次 `staged_sha=...`、`match=True`、`=== upgrade done`，并核对
   `C:\Program Files\NYCDesk\unlock\` 两个 exe 的 SHA-256。

手动步骤（不用脚本时）：

```powershell
# 1) 以管理员打开 PowerShell（UAC 点「是」）
Start-Process powershell -Verb RunAs

# 2) 在管理员窗口里复制两个 exe（先 ctl 后 service）
Copy-Item <path>\nycdesk_unlock_ctl.exe     C:\ProgramData\NYCDesk\upgrade\ -Force
Copy-Item <path>\nycdesk_unlock_service.exe C:\ProgramData\NYCDesk\upgrade\ -Force

# 3) 立即触发（或等 ≤60 秒）
schtasks /Run /TN NYCDeskUpgrade

# 4) 看日志
Get-Content C:\ProgramData\NYCDesk\upgrade\apply.log -Tail 30
```

注意：
- 两个 exe 都要放：`install` 会从暂存目录复制 `nycdesk_unlock_ctl.exe`，缺了会安装失败。
- 不要直接改 `C:\Program Files\NYCDesk\unlock\`：服务运行中文件被占用，而且升级通道负责
  停服务/安装/启动的顺序。
- 升级期间 `NYCDeskInput` 会短暂停止（约 10 秒），远程解锁暂时不可用。

## 验证

```powershell
# 1) ACL：应只有 SY/BA 完全控制 + BU 只读执行，没有 BU 写、没有 CREATOR OWNER
icacls C:\ProgramData\NYCDesk\upgrade

# 2) 普通用户写被拒（负对照）；写 D:\tmp 成功（正对照）
Set-Content C:\ProgramData\NYCDesk\upgrade\probe.txt x   # 应 Access Denied
Set-Content D:\tmp\probe.txt x                          # 应成功

# 3) 任务（管理员）：SYSTEM，每分钟，动作指向 apply.ps1
Get-ScheduledTask -TaskName NYCDeskUpgrade | Format-List TaskName,State
(Get-ScheduledTask -TaskName NYCDeskUpgrade).Actions
(Get-ScheduledTask -TaskName NYCDeskUpgrade).Triggers

# 4) 应用日志：本次 staged_sha / install_exit=0 / match=True / === upgrade done
Get-Content C:\ProgramData\NYCDesk\upgrade\apply.log -Tail 30
```

`apply.ps1` 的拒绝路径（纵深防御）可以这样验：在普通用户可写的临时目录放一个属主是自己的
`nycdesk_unlock_service.exe`，用 `apply.ps1 -Dir <临时目录> -TargetDir <临时目录>` 跑一次，
应看到 `rejected staged=... owner=S-1-5-21-...` 且不执行该文件。

## 安全边界与已知限制

- 只收紧了 `C:\ProgramData\NYCDesk\upgrade`。父目录 `C:\ProgramData\NYCDesk` 仍对
  `BUILTIN\Users` 可写（`NYCDeskInput` 需要普通用户写会话密钥，`dumps` 需要 WER 写转储），
  不要因为本目录收紧就认为整个 `ProgramData\NYCDesk` 都只有管理员能写。
- `apply.ps1` 不校验 Authenticode 签名（没有代码签名证书）。信任根是「目录只有 SY/BA 能写」
  + 属主/重解析点检查；如果 ACL 被误改回宽松，属主检查仍会拒绝普通用户的文件，但目录本身
  应该尽快用安装脚本修复。
- `apply.log` 对 `BUILTIN\Users` 可读（只含哈希、服务状态、安装输出，不含口令/密钥）。
  如果连读也不想给，可以把 ACL 里的 BU 规则去掉；当前保留读是为了让普通用户能看升级状态。
- 计划任务以 SYSTEM 运行；任务定义本身由管理员注册。普通用户不能修改任务；如果任务 ACL
  被放宽，普通用户最多能提前触发一次 `apply.ps1`，而 `apply.ps1` 只处理管理员放进去的暂存包。

## 相关

- 发现记录：NYCD-357 报告（Captain drive）。
- 修复报告：NYCD-363 报告（Captain drive）。
- 解锁服务安装/卸载：`native/unlock_service/README.md`。
