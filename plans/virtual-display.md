---
status: proposed
as_of: 2026-12-13
owner: windows
scope: NYCDesk 虚拟显示器（IddCx 间接显示驱动）的选型、签名与安装路径、宿主接线、回退与验收判据
---

# NYCDesk 虚拟显示器（阶段 A：设计与可行性，NYCD-255）

用户原话（2026-12-13）：

> 「现在不在笔记本旁边。使用其他方案解决。我需要能够在合上笔记本盖子的情况下正常操作远程桌面。
> 哪怕你自己写一个虚拟显示屏。」

本文件回答四件事：**为什么是 IddCx**、**最小可用实现长什么样**、**怎么签名与安装（谁提权、按什么顺序）**、
**失败怎么回退**，最后给出可判定的验收判据。阶段 C（真驱动）不在本轮交付范围内，
但本文件的每一节都按「实现时要能用」的标准写，不写愿景。

> 红线（本文件自己给自己定的）：阶段 A/B 期间**不动本机显示配置**、**不做任何 UAC 提权尝试**。
> 下面凡是需要管理员或需要改显示配置的步骤，都属于阶段 C 之后的动作，且必须由用户在场或明确授权。

## 决策记录（Captain 2026-12-14）

三条拍板，写在这里是因为它们约束后面所有阶段的做法：

1. **设备节点由新服务管，不塞进 `nycdesk_unlock_service`**（§3.2 已按此改）。
   新服务只做三件事：建/启设备节点、报告状态、宿主请求时停用；**不提供任何通用命令执行**——
   一旦开了这个口，任何能写服务参数的人都等于拿到 SYSTEM。
2. **EV 证书采购已交用户决定**。在用户点头之前，阶段 C **不做任何依赖证书的动作**，
   也**不许用 test-signing 碰这台机器**（重启即锁死：无显示、无自动登录）。
3. **阶段 C1 的可重启 Windows 虚拟机**目前没有，记为阻塞项；C1 之前先把 C0
   （驱动源码 + 构建脚本 + INF 骨架 + 本机能做的编译/结构校验）做干净。

另：本机 driver store 里那套 WHCP 签名的第三方 IddCx 驱动（`orayidddriver.inf` / `oem54.inf`，
向日葵的）**不许动**——借它的签名去建节点违反用户口径。它只作为「0 输出的直接原因」的证据存在。

## 0. 现状（本机 2026-12-13 实测，已归档进 NYCD-255 报告）

- `QueryDisplayConfig` 四种 flag（`QDC_ALL_PATHS` / `DATABASE_CURRENT` / `ONLY_ACTIVE` /
  `VIRTUAL_MODE_AWARE`）全部返回 0 条路径；`SetDisplayConfig` 的 INTERNAL/EXTEND/CLONE/EXTERNAL
  全返回 87（`ERROR_INVALID_PARAMETER`）。
- 会话挂在 `WinDisc 1920×1080`（Windows 在无显示器时给的空头），整屏采样 `avg_luma=0`；
  WGC `CreateForMonitor` 返回 `0x80070057`、DXGI `EnumOutputs` 返回 `0x887A0002`，GDI 兜底只有黑。
- 物理内屏 `IVO0621` 在 PnP 是 `Unknown`；`WmiMonitorID` 枚举不到已连显示器。
- **driver store 里已经装着一套 Microsoft attestation 签名过的间接显示驱动**：
  `pnputil /enum-drivers` → `orayidddriver.inf`（Published Name `oem54.inf`，Provider
  `Shanghai Best Oray Information Technology Co., Ltd.`，Class `Display`，Signer
  `Microsoft Windows Hardware Compatibility Publisher`，Attributes `Universal / Attested`）。
  它的 INF 声明 `Root\OrayIddDriver`、`UmdfExtensions=IddCx0102`、上肢过滤器 `IndirectKmd`。
- **但它的设备节点不存在**（`Get-PnpDevice -Class Display` 只有两块 GPU，没有 `ROOT\*` 设备），
  只留下一个 Status=`Unknown` 的 `Generic Monitor (VDisplay00)` 幽灵监视器。
  这就是「0 输出」的直接原因：驱动包装着，设备没起来。
- 本机 Windows 11 26300；`C:\Program Files (x86)\Windows Kits\10\Include\10.0.26100.0\` 只有
  SDK（`um/ucrt/shared/winrt/cppwinrt`），**没有 WDK，也没有 `iddcx.h`**；
  VS 2022 BuildTools 在（`VC\Auxiliary\Build\vcvars64.bat`）。
- `Confirm-SecureBootUEFI` 与 `bcdedit /enum` 都需要管理员，**Secure Boot 与 test-signing 现状查不到**
  （不是「关闭」也不是「开启」，是未验证）。

两条从现状里直接读出来的结论：

1. **间接显示驱动在这台机器上是能工作的**（那套 ToDesk 的 IDD 曾经就是唯一活动输出，
   NYCD-243 的现场 `VDisplay00=indirect-wired(16)` 就是它）。方案不存在「这类驱动在本机装不上」
   的先验风险。
2. **缺的不是驱动，是设备节点。** 阶段 C 的产物本质上就是「一个我们自己的、带签名的 INF + 一个
   能被 SYSTEM 拉起设备的机制」，而不是「发明一种新的显示通路」。

## 1. 选型：为什么是 IddCx

四条候选，按「能不能只靠签名软件解决」排列：

| 方案 | 能不能做到 | 为什么不做 |
|---|---|---|
| **IddCx 间接显示驱动（UMDF）** | 能，唯一的一条 | ——（下面详述） |
| 虚拟 GPU / WDDM 显示 miniport | 能，但要**内核态**驱动 | 内核态意味着蓝屏面：我们的 bug 会变成用户的蓝屏，而且 WDDM miniport 的签名门槛更高（WHQL 强制）。为了「多一块屏」把整机稳定性押进去不划算 |
| 假 HDMI / EDID 欺骗器 | 物理器件 | 用户不在机器旁，还要合盖使用；插硬件不解决问题 |
| 改注册表 / `DisplaySwitch` / `SetDisplayConfig` 硬编一个配置 | 不能 | 没有输出时这些 API 全部返回 87（本机实测）；它们改的是**已有输出**的排布，造不出输出 |
| 复用别人的虚拟显示器（ToDesk/Parsec/IddSampleDriver） | 短期能 | 见 §7「阶段 0」：别人的驱动什么时候 arrive monitor、行为怎么变、许可怎么算都不由我们定；出问题我们连日志都拿不到 |

IddCx 的三个决定性优势：

1. **纯用户态**。微软文档写明 IDD 是 UMDF 驱动，"runs in Session 0 without any components
   running in the user session, so any driver instability doesn't affect the stability of the
   system as a whole"（[Indirect Display Driver Model Overview](https://learn.microsoft.com/en-us/windows-hardware/drivers/display/indirect-display-driver-model-overview)）。
   驱动崩了是 `WUDFHost.exe` 崩，不是本机蓝屏——对我们这种「远端唯一通道」的产品，这是硬门槛。
2. **它造出来的是系统眼里的一块真屏**。有了它，`QueryDisplayConfig` 有路径、`EnumOutputs` 有输出、
   WGC `CreateForMonitor` 成功，我们**已有的采集链路一行不用改**（`native/win_media/media_engine.cpp`
   的捕获阶梯第一档就恢复可用）。我们不需要读它的交换链，也不需要它替我们编码。
3. **签名路径存在且已被本机验证**。attestation 签名（见 §3）不需要 WHQL、不需要重启、
   不需要关 Secure Boot，而本机 driver store 里那套 ToDesk 驱动就是这条路发的。

## 2. 最小可用实现

### 2.1 骨架与调用序

一个 UMDF 2.15 驱动工程（`native/win_display/idd/`，与 `native/win_media` 平级，独立 CMake 工程，
用 WDK 的 `WdfUmdfDriver` 模板；**不进** `native/common`，也不进 `win_media` 的源清单）：

1. `DriverEntry` → `WdfDriverCreate`（`EvtDriverDeviceAdd` = `NycdDeviceAdd`）。
2. `NycdDeviceAdd`：
   - `WdfDeviceInitSetPnpPowerEventCallbacks`（**`EvtDeviceD0Entry` 是唯一可靠的初始化时机**）；
   - `WdfDeviceInitSetPowerPolicyEventCallbacks`；
   - `IddCxDeviceInitConfig(deviceInit, &config)`，`config` 里挂
     `EvtIddCxParseMonitorDescription`；
   - `WdfDeviceCreate` → 建队列 → 在 `EvtDeviceD0Entry` 里
     `IddCxAdapterInitAsync(&IDARG_IN_ADAPTER_INIT{...}, &outArgs)`。
3. `EvtIddCxAdapterInitFinished`：拿到 `IDDCX_ADAPTER` 后
   用一块**内置 EDID blob**（§2.2）`IddCxMonitorCreate` → `IddCxMonitorArrive`。
4. `EvtIddCxMonitorAssignSwapchain`：起一个交换链处理线程，循环
   `IddCxSwapChainReleaseAndAcquireBuffer` 取帧后**直接释放**（`IddCxSwapChainFinishedProcessingFrame`）。
   我们的画面走 WGC 从桌面抓，不经过这条链；这条线程的作用是让系统不必等我们消费。
   收到 `IDARG_OUT_RELEASEANDACQUIREBUFFER` 的 `MetaData.PresentDisplaySystem` 等字段时忽略即可。
5. `EvtIddCxMonitorUnassignSwapchain`：停线程、`IddCxMonitorDepart`、`IddCxAdapterStop`（D0Exit 里做）。

**关键取舍**：`EvtIddCxAdapterCommitModes` 只接受 EDID 里声明的模式，不做动态增删
（运行时改模式要 `IddCxMonitorUpdateModes2`，那是阶段 D 的「分辨率可配」）。
`IddCxMonitorSetupHardwareCursor` **不实现**：由系统把光标合成进桌面表面，我们的采集侧本来就有
`cursor_baked` 这条兜底（`capture->cursor_baked()`）。

### 2.2 目标模式与可配置性

- 默认 **1920×1080@60**（本机当前会话就是 1920×1080，`WinDisc` 也是这个尺寸；换成别的分辨率
  会让已有的整链测试夹具失效）。
- EDID 用 128 字节基础块 + 一个 128 字节 CEA 扩展，含 1080p60 与 1080p30/720p60 作为兜底模式，
  manufacture/product code 用我们自己的值（**不要**抄 ToDesk 的，PnpLockDown 下会撞）。
- 「可配」的实现放在阶段 D：驱动从设备参数键（`HKLM\SYSTEM\CurrentControlSet\Enum\ROOT\NYCDeskVDisplay\<n>\Device Parameters`）
  读一个模式表；改完要 `pnputil /restart-device`，属于管理员动作，由安装器/服务代做。
  这一版**不接受运行时配置**——配置面每多一个旋钮，就多一条「用户在远端把自己搞黑」的路。

### 2.3 INF 形状（照抄本机那份已验证的包的结构，不抄字节）

本机 `oem54.inf` 给了最贴合本机环境的模板（Display 类 + UMDF + IddCx）：

```ini
[Version]
Class = Display
ClassGUID = {4D36E968-E325-11CE-BFC1-08002BE10318}
CatalogFile = NYCDeskVDisplay.cat
PnpLockDown = 1

[Manufacturer]
%ManufacturerName% = Standard, NTamd64.10.0...22000

[Standard.NTamd64.10.0...22000]
%DeviceName% = NYCDeskVDisplay_Install, Root\NYCDeskVDisplay

[NYCDeskVDisplay_Install.NT.hw]
Include = WUDFRD.inf
Needs   = WUDFRD.NT.HW
AddReg  = NYCDeskVDisplay_HardwareSettings

[NYCDeskVDisplay_HardwareSettings]
HKR,, "UpperFilters", %REG_MULTI_SZ%, "IndirectKmd"
HKR, "WUDF", "DeviceGroupId", %REG_SZ%, "NYCDeskVDisplayGroup"

[NYCDeskVDisplay_Install.NT.Wdf]
UmdfService         = NYCDeskVDisplay, NYCDeskVDisplay_Service
UmdfServiceOrder    = NYCDeskVDisplay
UmdfLibraryVersion  = 2.15.0
UmdfExtensions      = IddCx0102
```

三点必须写在 INF 里、且**都有理由**：

- `DeviceGroupId` 独立取一个字符串：IDD 建议独占 UMDF 宿主进程，不与别的 UMDF 驱动共池，
  否则我们的崩溃会带别人、别人的崩溃会带我们。
- `UmdfExtensions = IddCx0102`（IddCx 1.2）：Windows 10 RS3（17134）起可用，
  Windows 11 26300 向下兼容；本机那份能工作的驱动也停在 1.2。要 HDR 才上 1.10，
  而 HDR 与「无头远控」无关。
- `UpperFilters = IndirectKmd`：这是微软提供的间接显示内核侧胶水，**不需要我们写内核代码**。

## 3. 签名与安装

### 3.1 两条签名路径，选 attestation

| | attestation（推荐） | test-signing |
|---|---|---|
| 需要什么 | EV 代码签名证书 + Partner Center 账号（组织验证） | 自签证书 + `bcdedit /set testsigning on` |
| 是否需要重启 | 否 | **是** |
| 是否需要动固件 | 否 | 多半要关 Secure Boot（固件设置） |
| 我们能不能做 | 能（买证书 + 提交） | **不能**：本机无显示、无自动登录，重启即锁死；Secure Boot 现状连查都要管理员（§0） |
| 用户会不会看到警告 | 不会 | 每台机器都要开 test-signing，且桌面右下角常驻水印 |
| 成本 | 证书年费（数千元级）+ 每次提交的审核时间 | 0 元，但产品不能这么发 |

**结论：走 attestation。** 具体流程：

1. 用 WDK 构建出 `NYCDeskVDisplay.sys` + `.inf` + `.cat`（`Inf2Cat`），
   **先自签在虚拟机里跑通**（阶段 C1，见 §8），不要在用户机上迭代。
2. EV 证书对 `.cab` 签名 → 上传 Partner Center → attestation 签名（返回微软签过的 `.sys`+`.cat`）。
   这一步**不需要 WHQL 测试**，也不需要 HLK 跑套件。
3. 签名产物入库（不进 git：`packaging/windows/display/`，与现有 `packaging/windows/` 同族），
   安装器校验 `.cat` 的签名者是我们（这条与 `trustpin` 门禁同族：不装来历不明的 inf）。

**签名过期怎么办**：attestation 产物的签名由微软的时间戳兜底，已发出的驱动不会因为我们的证书
到期而失效；但**新版本**必须用有效期内的 EV 证书重新提交，所以证书续费要写进发布流程
（与 `docs/release.md` 的版本发布同批检查）。风险与回退见 §5。

### 3.2 安装：一次 UAC 装完服务与驱动

现有链路已经有一次提权：桌面壳设置页的「安装/重新授权」用
`Start-Process -Verb RunAs` 跑一次 `install-service.cmd`
（`apps/desktop_ui/lib/src/settings/unlock_service_control.dart:339`、`_elevationScript` 在 `:382`；
脚本本体 `native/unlock_service/scripts/install-service.cmd:17` 转调 `nycdesk_unlock_service.exe install`，
安装计划在 `native/unlock_service/src/install_win.cpp`，目录 DACL 收窄到
SYSTEM/Administrators 可写、其他用户只读执行 —— 同样的纪律必须套用到驱动安装目录）。

阶段 C 的改动是**在同一个提权脚本里多做三步**，而不是再加一次 UAC：

```bat
rem install-service.cmd 追加（同一个管理员上下文里执行）
pnputil /add-driver "%~dp0..\display\NYCDeskVDisplay.inf" /install
"%EXE%" install                     rem 现有：登记解锁服务 + 收窄 DACL
"%~dp0..\nycdesk_display_service.exe" install
```

- `pnputil /add-driver ... /install`：把驱动包放进 driver store 并尝试装到匹配的硬件 ID。
  `Root\NYCDeskVDisplay` 这种根枚举设备，`/install` 不一定立刻建节点，所以下一步交给服务。
- `nycdesk_display_service.exe install`：登记一个 **SYSTEM** 服务（与解锁服务同族、不同二进制）。
  它只做一件事：按需 `SetupAPI` 建/起/删设备节点。**不碰显示配置**（`SetDisplayConfig` 一行都不写）。

为什么是**新服务**而不是把能力塞进 `nycdesk_unlock_service`：那个服务跑在 Winlogon 安全桌面旁边，
是安全敏感面；给它加 PnP 设备创建/删除能力，等于给「能写这个服务文件的人」多开一条 SYSTEM 面。
两个服务、各自最小权限，比一个万能的更容易审。**Captain 2026-12-14 拍板按此做**，
并加了约束：新服务只做「建/启设备节点、报告状态、宿主请求时停用」三件事，
**不提供通用命令执行**（否则任何能写服务参数的人都拿到 SYSTEM）。

卸载/回退也必须一次提权解决，并且**不依赖画面**：

```bat
rem uninstall-display.cmd（随安装器落盘，且被写进设置页的错误提示里）
rem 宿主要先停：驱动删掉之后它就抓不到画面了（见 §5 风险 #2）
"%EXE%" 没有停宿主的动词，这一步由安装器自己 Stop-Process（按 §5 的顺序）
pnputil /delete-driver NYCDeskVDisplay.inf /uninstall /force
sc stop NYCDeskVDisplayService & sc delete NYCDeskVDisplayService
```

## 4. 宿主侧怎么用它

现在的行为是「测出来 `active=0` 就如实报」（`native/host/main.cpp:411`）。阶段 C 把它改成
「测出来 `no_outputs` 就**先尝试让虚拟显示器起来**，再重新测量，然后按结果选择采集后端」：

```
ProbeDisplayTopology()
  state == kOk            -> 直接进采集阶梯（现状）
  state == kIndirectOnly  -> 直接进采集阶梯（有输出就能抓；Flutter 面板空白是另一件事）
  state == kNoOutputs     -> DisplayControl.Ensure()（经 SYSTEM 服务建/起设备节点，超时 5s）
                             -> 重新 ProbeDisplayTopology()
                                state != kNoOutputs -> 继续启动，日志记 virtual_display=ready
                                state == kNoOutputs -> 日志记 virtual_display=failed code=<...>
                                                      并在 host_display 行里带 virtual=0
```

三条纪律：

1. **只在 `no_outputs` 时才碰设备。** `ok` / `indirect_only` 的机器上不建节点、不 arrive 监视器 ——
   否则我们就是在用户的机器上凭空多插一块屏，窗口会跳到那块屏上。
2. **失败不影响可注入性。** 输入路径（`SendInput` / 扫描码注入）与显示无关，虚拟显示器失败时
   宿主必须照常接受会话，只是画面全黑。日志要给出**一步可操作**的话：
   `virtual_display=failed code=ERROR_SERVICE_NOT_INSTALLED hint=重跑安装器（设置→远程解锁→重新安装）`。
3. **自证要能区分「别人的虚拟屏」与「我们的虚拟屏」**：`host_display` 行加一个键
   `virtual=1|0`，判据是活动输出里是否有 target 的 friendly name 等于
   `NYCDeskVDisplay`（`ProbeDisplayTopology()` 已经在收集 friendly name，见
   `native/common/include/nycdesk/platform/display_topology_win.hpp:58`）。
   于是成功形态是 `state=indirect_only ... virtual=1`（为什么不是 `ok` 见
   `docs/display-topology.md`「装上间接显示驱动之后」一节）。

## 5. 风险与回退（逐条）

| # | 风险 | 真实后果 | 回退 |
|---|---|---|---|
| 1 | 驱动崩溃 / 死循环 | UMDF 在 `WUDFHost` 里，**不蓝屏**；表现是设备进 Error 43、那块屏消失 | `pnputil /delete-driver ... /uninstall /force` 后重启；节点都没起时无需处理 |
| 2 | 装完之后**没有输出→彻底失联** | 最坏情况：单通道远程、装完屏没起来、人也不在机器旁 | 前提条件（硬性）：① 装之前必须有**不依赖显示**的通道（SSH，本轮取证就是走 SSH）；② 安装器落盘 `uninstall-display.cmd`，并在提权脚本里先写一个「回退标记」文件，服务启动时若发现上次装完没自证成功就**自动删驱动**；③ 本机首先在虚拟机验证 |
| 3 | 与 ToDesk/Parsec/其他 IDD 共存 | 多出几块屏，窗口跳走；两个 IDD 抢同一组设备参数键 | 我们的 `DeviceGroupId`/模式表全部独立命名；`no_outputs` 之外不建节点；设置页留一个「停用虚拟显示器」开关（这是唯一一个必须给用户的开关） |
| 4 | 睡眠/合盖恢复后监视器不重新 arrive | 用户合盖唤醒后远端黑屏，而我们报 `virtual=ready`（谎报） | 驱动在 `EvtDeviceD0Entry` 重建 adapter/monitor；宿主在每次会话建立前重新 `ProbeDisplayTopology()` 复测，把结果写进会话首帧日志；验收含「睡眠恢复一次」 |
| 5 | 签名过期/证书轮换 | 新版本装不上（已有版本不受影响） | 证书续费进发布检查表；安装器对 `.cat` 验签失败时给出「安装包过期，请更新客户端」，不静默降级成 test-signing |
| 6 | Windows 版本差异（24H2 起对 IDD 的 D3D 要求、Universal 驱动要求） | 某些版本装不上或起来不 arrive | 只声明 IddCx 1.2 + Universal INF（本机那份已验证的包就是这个组合）；在 26100 与 26300 上各验一次；不支持的系统如实报 `virtual_display=unsupported` |
| 7 | 性能：多一层合成 | 采集延迟上升、CPU 上升 | IDD 的交换链线程只做 acquire/release，不做拷贝；验收里带一次 60fps/1080p 的 CPU 占用记录（与现在 `WinDisc` 全黑时的基线比） |
| 8 | 我们把别人的显示配置改了 | 远端画面布局错乱、甚至失联 | 驱动与服务**都不调 `SetDisplayConfig`**；用它是有意的「阶段 D 之后再谈」，需要用户明确授权 |

## 6. 验收判据（阶段 C 完成时必须逐条给证据）

1. **合盖、无物理显示器**：宿主日志 `host_display state=indirect_only active=1 indirect=1 direct=0 virtual=1 outputs=NYCDeskVDisplay=indirect-wired(16)`。
   —— 注意 `virtual=1` 而不是 `ok`：有输出、输出是间接的，这正是成功的形态。
2. **客户端能收到真实画面**：远端 `avg_luma` 明显大于 0（现在恒为 0），且
   `tests/hil` 的 `window_region_compare` 判 `all-content`；截图里看得见 Chrome/记事本的窗口内容。
3. **断网重连一次**：断开后重连，`virtual=1` 仍在，首帧到达；日志里没有驱动重装/重启记录。
4. **睡眠恢复一次**：唤醒后重新 `ProbeDisplayTopology()` 仍为 `indirect_only`、`virtual=1`，
   首帧到达（这条专抓风险 #4）。
5. **失败路径**：故意停掉服务/删掉驱动包，宿主必须打
   `virtual_display=failed code=... hint=...`，且**仍能接受会话**（能注入、画面全黑），
   不崩溃、不静默重试。
6. **不越界**：`ok` 的机器（用一台接了 HDMI 的机器验）装上我们整套东西后，
   活动输出数不变、`virtual=0`、没有多出一块屏。

> 上面每一条都要能在**两段独立进程**里复现（宿主 + 客户端），不接受进程内自证。
> 睡眠/合盖两项必须用户在机器旁（或明确授权我在合盖状态下动键盘/盖子开关）；这一步不做假验收。

## 7. 阶段 0：现在就能让这台机器有画面的最短路径（不是产品方案）

本机 driver store 里已经有一套 attestation 签名的 IDD（`oem54.inf`，ToDesk 的）。
只要它的设备节点起来，输出就回来了——**但这不构成产品方案**：

- 它是别人的驱动，什么时候 arrive monitor、改不改模式、会不会被 ToDesk 客户端接管，都由对方决定；
- 许可上我们不能把它打进安装包；
- 我们连它的日志都拿不到（它的 INF 没有给我们留任何观测点）。

**那条路我们不走**（Captain 2026-12-14：不许借第三方驱动的签名去建节点）。所以最短路径只剩两条，
且都需要用户/管理员在**场外**配合：

1. **用户自己装一次带虚拟屏的远控（ToDesk 或同类），把屏恢复**——立刻解除失联，
   代价是依赖第三方，且这是**用户自己的动作**，不是我们去动别人的驱动节点；
2. **我们按 §3 走完 attestation，装自己的驱动**——正解，但要几天 + 一张 EV 证书。

阶段 A 的结论就是：这两条之间没有第三条更快的路。**如果用户只要求「现在能远控」，
先做第 1 条；如果要求「NYCDesk 自己能解决」，只能做第 2 条。**

## 8. 阶段划分与前提

| 阶段 | 内容 | 前提/成本 | 预估 |
|---|---|---|---|
| C0 | 驱动源码 + 构建脚本 + INF 骨架 + 本机能做的结构校验 | 无（不装 WDK、不碰本机驱动）；**「编译校验」这一半做不了**：本机没有 `iddcx.h`，装 WDK 要管理员，所以 C0 的产物只能结构自审，不能声称「编过」 | 半天 |
| C1 | 首次真编译 + 装进虚拟机 + 交换链线程跑通 | **阻塞**：需要一台可重启的 Windows 虚拟机（本机不能重启）；装 WDK 也要管理员 | 2–3 天 |
| C2 | EV 证书 → Partner Center attestation 签名 | **用户决策**：证书采购 + 组织验证（数千元/年、数天） | 用户决定 |
| C3 | `nycdesk_display_service` + 安装器扩展 + 宿主 `virtual=` 自证 + 设置页开关 | 需要 Captain 对「新服务」这条架构决定拍板（§3.2） | 2 天 |
| C4 | 本机安装 + §6 六条验收 | 用户在场点一次 UAC；SSH 通道在旁边；**签名必须已下来（C2）** | 1 天 |

阶段 B（已交付，见 PR）只做「遇到无输出时的行为」：三态自证 + 分文案 + 单测 + 文档，
一行内核代码都不写。它不解决「没有画面」，但让「没有画面」这件事从**猜**变成**可读的事实**——
后面任何一条路（阶段 0 的第 1 条或阶段 C）都从这一行日志开始判断。
