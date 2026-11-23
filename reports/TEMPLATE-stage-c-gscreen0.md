# 模板 · Stage C2 / G-Screen-0 黑屏与锁屏验证报告

> **使用方式**：复制为 `reports/stage-c-gscreen0-<host>-<日期>.md` 后逐格填写。
> 没有证据的行写 `BLOCKED` + 原因。本模板自身不含实测数据（当前：C2 未执行，见 `reports/stage-c-BLOCKED.md`）。

## 0. 一页结论

| 项 | 内容 |
|---|---|
| 机器 / 日期 / 执行人 | |
| 场景通过数 | `<n>/7` |
| 「阻止睡眠」证据 | `power_request_check.ps1` → ☐PASS ☐FAIL ☐BLOCKED_NEEDS_ADMIN |
| **G-Screen-0 结论** | ☐ 通过 ☐ 不通过 ☐ 数据不足 |
| 最严重问题 | |

## 1. 「会话期间阻止显示器/系统睡眠」（客观证据）

```powershell
# 管理员 PowerShell
powershell -ExecutionPolicy Bypass -File tools/hil/power_request_check.ps1 -ProcessName <进程名> -Json
```

| 项 | 值 |
|---|---|
| status | |
| display_holders | |
| system_holders | |
| reasons | |
| 原始 `powercfg /requests` | `<粘贴>` |

## 2. 七场景结果（明细判据见 `tests/hil/gscreen0/lock_matrix.md`）

| # | 场景 | 结果 | 画面 | 会话 | 标志位（peer_locked/peer_headless/capture_degraded） | 恢复方式 | 耗时 | 备注 |
|---|---|---|---|---|---|---|---|---|
| 1 | 显示器物理关闭 | | | | / / | | | |
| 2 | 息屏 | | | | / / | | | |
| 3 | 无显示器 + dummy plug | | | | / / | | | |
| 4 | 无显示器无 dummy | | | | / / | | | |
| 5 | 合盖（仅关屏 / 睡眠） | | | | / / | | | |
| 6 | Win+L 锁屏 | | | | / / | | | |
| 7 | RDP 会话 | | | | / / | | | |
| 8 | Session 0（拒绝启动） | | | | 不适用 | | | 退出码 `<..>` |

## 3. 锁屏是否误触发回退（对照 README §4.1 的已知缺口）

| 检查 | 期望 | 实测 | 判定 |
|---|---|---|---|
| 锁屏 30s 内 `ladder_switch` 次数 | 0 | | |
| 解锁后是否回到首选等级 | 是 | | |
| 若切换了，切换后是否影响画面 | 不应影响 | | |

## 4. 证据清单

- [ ] `power_request_check` 输出（JSON + 原始文本）
- [ ] 每场景远程侧截图（黑屏/提示/恢复后各一张）
- [ ] 每场景 NDJSON 日志（`flags` 事件时间戳）
- [ ] `query user` / `SESSIONNAME` / 进程 SessionId 截图

## 5. 未通过项与根因

| 场景 | 现象 | 根因 | 下一步（谁在什么时候修） |
|---|---|---|---|
| | | | |

## 6. 安全边界确认（远程解锁相关）

| 项 | 结论 | 签收人 |
|---|---|---|
| 是否允许向安全桌面注入输入（UIAccess/服务） | ☐允许 ☐不允许 ☐P0 后置 | 安全评审 |
| 锁屏期间是否允许保留会话（不主动断开） | ☐允许 ☐不允许 | 安全评审 |

## 7. 签收

| 角色 | 姓名 | 结论 | 日期 |
|---|---|---|---|
| 执行（工程师） | | | |
| 产品 PO | | G-Screen-0 ☐放行 ☐不放行 | |
| 安全评审 | | | |
