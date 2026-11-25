# G4-L→W（Linux 主控 → Windows 被控）方向验收

- 方向：Linux 控制端 → Windows 被控端
- 结论：**DEFERRED**（不是 PASS；无 Linux 可执行控制端）

## 1. 一句话结论

Windows 被控端（`nycdesk_host.exe`）已就绪并有 W2/W5.1 证据，但 Linux 侧没有控制端二进制与图形栈，
该方向无法发起，标 `DEFERRED`。

## 2. 交付与任务书对照（W5.1）

| 任务要求 | 现状 |
|---|---|
| 方向驱动脚本 | 已交付，`-Direction l-w` 返回 exit 3 + 原因 |
| Windows 被控端 | 就绪：捕获/编码/TLS 路径见 `reports/g4-w-w.md` 与 W2 证据 |
| Linux 控制端 | 缺：无 peer 主程序、无解码/渲染（VA-API `DEFERRED`，见 `reports/evidence/w3/`） |
| 五段 e2e | 未执行 |

## 3. 验收原始输出

```
$ powershell -File tools/test/matrix/run_matrix.ps1 -Direction l-w
[DEFERRED] direction: 无 Linux 端可执行产物（W3 仅基础层，无 X11 捕获/注入/渲染）
RESULT: DEFERRED（不计 PASS）
# 退出码 3
```

## 4. 未覆盖与阻塞

- **阻塞类型**：平台实现缺失（W3.2–W3.5）。
- 额外风险：Linux 控制端需要解码 + 上屏（X11/GL），W3 目前连窗口层都没有，不能伪装成「只差打包」。
- 解锁条件：Linux 构建出 `nycdesk_peer` 且能在图形会话里解码上屏；随后把对端参数换成 Windows host 地址复跑。
- 依赖关系：本方向还依赖 Windows 被控端在局域网可达（A4 已证同网段可达，见 `reports/evidence/p1-lan-a4-cross/`）。

## 5. 三条复现命令

```powershell
# 1) 复现 DEFERRED（退出码 3）
powershell -NoProfile -ExecutionPolicy Bypass -File tools/test/matrix/run_matrix.ps1 -Direction l-w
echo $LASTEXITCODE

# 2) Windows 被控端本身可跑（反向验证零件可用）
build\win_media\nycdesk_host.exe --help

# 3) 确认 Linux 侧缺什么（当前以 DEFERRED/exit 3 说明）
bash packaging/linux/build-linux.sh
```
