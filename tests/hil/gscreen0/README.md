> **BLOCKED：本目录是 G-Screen-0（P0 生死门）的黑屏/锁屏验证方案，本机不可执行。**
> 阻塞原因：需要「物理工作站 + 可切断的显示器/dummy plug + 真实 Win+L 交互会话 + 可切换的 RDP/Session 0 环境」；
> `native/win_media` 的捕获/注入已实现（WGC/DXGI/GDI + SendInput，P1-8 已取证），但锁屏态观察仍需上述物理条件。
> 本目录脚本**永不进入 CI**；本机只能执行 `tools/hil/power_request_check.ps1 -SelfTest`（解析逻辑自测）。

# G-Screen-0 黑屏 / 无头 / 锁屏验证（C2）

对应 checklist：`DOC/v3-cad-ai/checklist.md` **B2. G-Screen-0 黑屏/锁屏（P0 生死门）** 全部 5 条。
对应任务书：`DOC/plan/P0-implementation-tasks.md` §3 C2。

**验收目标（一句话）**：证明「看不到画面」的每一种成因（显示器关了 / 息屏 / 没有显示器 / 合盖 / 锁屏 / RDP /
Session 0）都被**正确识别**，并且要么自动恢复、要么给出明确提示——**绝不出现「黑着但什么都不说」**。

---

## 1. 七个场景与 SessionFlags 语义（无悬空场景）

`SessionFlags` 来自 `native/common/include/nycdesk/common/session_state.hpp`（B4 冻结语义）：

| 标志 | 语义 | 置位时机 |
|---|---|---|
| `peer_locked` | 对端**锁屏**（安全桌面），画面不可读但机器活着 | 检测到 Win+L / 锁屏事件 |
| `peer_headless` | 对端**没有可用显示输出**（拔线、无 dummy plug、纯无头） | 检测到 0 个活动显示器 |
| `capture_degraded` | 能抓，但**抓到的内容不可信**（全黑/局部黑/已降级到低优先级路径） | 黑帧判定 + 回退阶梯触发 |

七个场景与标志的对应关系（每个场景都必须至少映射到一个标志或一条启动期拒绝规则）：

| # | 场景 | `peer_locked` | `peer_headless` | `capture_degraded` | 其它处理 |
|---|---|---|---|---|---|
| 1 | 显示器物理关闭（按电源键/拔电源） | 否 | 否 | **是**（画面通常全黑） | 会话保持；远程唤醒后自动恢复 |
| 2 | 息屏（电源计划超时关显示器） | 否 | 否 | **是** | 被控端应**阻止**息屏（见 §3） |
| 3 | 无显示器 + dummy plug | 否 | 否（假负载让系统认为有屏） | 否 | 正常捕获；分辨率由 EDID 决定 |
| 4 | 无显示器且无 dummy plug | 否 | **是** | 否（不尝试抓） | 明确提示「对端无显示输出」 |
| 5 | 笔记本合盖 | 否 | **视策略**（仅关屏=否；睡眠=会话断开） | **是**（仅关屏时） | 阻止睡眠（§3）；睡眠则按断线处理 |
| 6 | Win+L 锁屏 | **是** | 否 | **是**（安全桌面不可捕获） | 远程显示「已锁屏」；解锁后恢复完整桌面 |
| 7 | RDP 会话 / Session 0 | 否 | 否 | **是** + 拒绝/提示 | 启动期检测并**拒绝在 Session 0 运行**；RDP 明确提示 |
| — | 会话期间阻止显示器/系统睡眠 | — | — | — | `power_request_check.ps1` 提供客观证据（§3） |

> 第 7 行是**两条不同的规则**：Session 0 属于「环境不合格，必须拒绝启动」；RDP 属于「能跑但画面不可信，
> 必须提示」。它们共享 `capture_degraded`，但处理方式不同——这一点在 `lock_matrix.md` 里分开写。

## 2. 执行顺序（每个场景独立一轮，不许合并）

```
每个场景：
  第 1 步  基线      正常桌面下抓一帧（ref），确认非黑比 > 0.6、SSIM 自比 = 1
  第 2 步  制造场景  断显示器 / 等息屏 / 合盖 / Win+L / 建 RDP / 起服务会话
  第 3 步  观察 30s   记录：画面是否变黑、会话是否断、SessionFlags 何时置位、ladder 是否切换
  第 4 步  抓帧      shot（若还能抓），跑 ssim_compare.py 得非黑比/SSIM
  第 5 步  恢复      恢复显示器 / 唤醒 / 解锁 / 断 RDP，记录恢复耗时与是否需要本地按键
  第 6 步  填表      lock_matrix.md 对应行
  第 7 步  证据归档  日志（NDJSON，字段见 tests/hil/longrun/log_schema.md）+ 截图 + 时间线
```

## 3. 「会话期间阻止显示器/系统睡眠」（客观证据）

这条 checklist 需要一个**可复核**的证据，不能只写「我记得加了」：

```powershell
# 管理员 PowerShell，被控端运行中：
powershell -ExecutionPolicy Bypass -File tools/hil/power_request_check.ps1 -ProcessName <被控端进程名>
```

- PASS = `powercfg /requests` 的 **DISPLAY 段与 SYSTEM 段都出现被控端进程**；
- FAIL = 任一段没有它（脚本会打印当前真正的持有者，便于定位是谁在阻止/没阻止）；
- 无法判定 = 非管理员（脚本退出码 3 并输出 `BLOCKED_NEEDS_ADMIN`，**不会**假装 PASS）。

> 为什么用 `powercfg /requests` 而不是自己写 P/Invoke：Windows 把
> `SetThreadExecutionState(ES_DISPLAY_REQUIRED|ES_SYSTEM_REQUIRED)` 与
> `PowerCreateRequest/PowerSetRequest` 都汇总到这里，它是系统唯一可核对的统一来源；
> 自己实现检测反而会漏掉另一条路径。

## 4. 已知设计缺口（必须带进报告，不能当成「已解决」）

1. **`capture_ladder` 与 `peer_locked` 尚未联动**：锁屏时画面是「合法全黑」，但回退阶梯只看到黑帧，
   会在 8 帧后开始换级，1.5s 后继续换，最后 `GiveUp`。解锁后虽然能靠 `Content` 恢复，但回落过程会
   触发不必要的切换与关键帧请求。
   **建议（P1 实现时）**：`SessionFlags::peer_locked == true` 期间暂停黑帧计数（`capture_ladder` 增加一个
   `SetBlackSuppressed(bool)` 或把 flags 注入 `Report()`），并在解锁后清空 streak。
   当前 Stage B 代码**没有**这个联动（`capture_ladder.cpp` 不认识 flags），属已知缺口。
2. **`peer_headless` 的判定阈值未定**：是「0 个活动显示器」还是「所有显示器都处于 DPMS off」？
   Windows 上这两者从 API 上不容易区分（`GetSystemMetrics(SM_CMONITORS)` 与 DWM 状态不一致），
   需要真机确认后再写死判据。
3. **远程解锁（锁屏后恢复控制）** 需要往安全桌面注入输入（UIAccess 签名进程或服务+SendInput），
   属于安全敏感能力，P0 后置；C2 只验证「能识别锁屏并提示」，**不验证远程解锁**。

## 5. 本目录文件与解锁条件

| 文件 | 作用 | 本机可执行？ |
|---|---|---|
| `README.md` | 本文件：场景定义 / 与 SessionFlags 的映射 / 执行顺序 / 已知缺口 | 文档 |
| `lock_matrix.md` | 7 场景 × 期望行为 × 判定方法 × 证据 的勾选表 | 文档（人工填） |
| `../power_request_check.ps1`（`tools/hil/`） | 「阻止睡眠」的客观证据 | ✅ `-SelfTest` 6/6；真实检查需管理员 |

| 阻塞项 | 解锁条件 | 责任人 |
|---|---|---|
| 真机执行 | 物理工作站 + 可物理断电的显示器 + dummy plug + 可 Win+L 的交互会话 | 人类 PO |
| 覆盖「采集后端行为」 | `native/win_media` 捕获实现（P1） | 工程师（P1） |
| 安全边界确认（远程解锁、安全桌面注入） | 安全评审给出允许范围 | 安全评审（人类） |
| 结论签收（G-Screen-0 是否通过） | 上表 7 场景全部有证据 | 人类 PO |
