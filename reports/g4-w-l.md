# G4-W→L（Windows 主控 → Linux 被控）方向验收

- 方向：Windows 控制端 → Linux 被控端
- 结论：**DEFERRED**（不是 PASS；无 Linux 可执行被控端）

## 1. 一句话结论

Linux 侧只有 W3 的基础层（socket/evdev/caps），没有 `nycdesk_peer` 可执行文件，也没有 X11 捕获/注入，
因此该方向无法建链，按要求标 `DEFERRED` 并写明解锁条件。

## 2. 交付与任务书对照（W5.1）

| 任务要求 | 现状 |
|---|---|
| 方向驱动脚本 | 已交付 `tools/test/matrix/run_matrix.ps1 -Direction w-l`，直接返回 exit 3 + 原因 |
| 连接/画面/输入/重连/结束 | 全部**未执行**（缺被控端） |
| Windows 控制端零件 | 就绪（`nycdesk_client.exe`，W2 生态） |
| Linux 被控端零件 | 缺：`native/linux_media` 仅 675 LOC 基础层；无捕获/编码/渲染/peer 主程序 |

## 3. 验收原始输出

```
$ powershell -File tools/test/matrix/run_matrix.ps1 -Direction w-l
[DEFERRED] direction: 无 Linux 端可执行产物（W3 仅基础层，无 X11 捕获/注入/渲染）
RESULT: DEFERRED（不计 PASS）
# 退出码 3
```

## 4. 未覆盖与阻塞

- **阻塞类型**：平台实现缺失（W3.2–W3.5 未落地），不是环境偶发。
- 解锁条件：① Linux 上构建出 `build/linux_media/nycdesk_peer`；② 有 X11（或 Wayland）图形会话做捕获/注入；
  ③ 两端协议版本一致（`protocol_version=2`、`schema_rev=3`）。
- 解锁后动作：`run_matrix.ps1 -Direction w-l` 用例设计与 `w-w` 相同，仅把对端换成 Linux peer。

## 5. 三条复现命令

```powershell
# 1) 复现 DEFERRED（退出码 3）
powershell -NoProfile -ExecutionPolicy Bypass -File tools/test/matrix/run_matrix.ps1 -Direction w-l
echo $LASTEXITCODE

# 2) 确认 Linux 侧确实没有可执行产物
ls /mnt/d/MyProg/NYCDesk/build/linux_media/nycdesk_peer

# 3) 确认 Linux 侧缺什么（当前以 DEFERRED/exit 3 说明）
bash packaging/linux/build-linux.sh
```
