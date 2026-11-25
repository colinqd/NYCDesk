# G4-W→A（Windows 主控 → Android 被控）方向验收

- 方向：Windows 控制端 → Android 被控端
- 结论：**DEFERRED**（不是 PASS；无 Android 被控端实现，且无 adb 设备）

## 1. 一句话结论

Android 侧只有工程骨架 + 输入映射单测（W4），W4.3 的注入方式仍阻塞于决策 D-052，且本环境
`adb devices` 无设备；该方向无法建链，标 `DEFERRED`。

## 2. 交付与任务书对照（W5.1）

| 任务要求 | 现状 |
|---|---|
| 方向驱动脚本 | 已交付，`-Direction w-a` 返回 exit 3 + 原因 |
| Windows 控制端 | 就绪 |
| Android 被控端 | 缺：无媒体捕获/编码、无会话客户端接线；`InputMapper` 仅纯逻辑单测 |
| 真机 | 缺：`adb devices` 为空 |
| 五段 e2e | 未执行 |

## 3. 验收原始输出

```
$ powershell -File tools/test/matrix/run_matrix.ps1 -Direction w-a
[DEFERRED] direction: 无 Android 被控端（W4.3 阻塞于 D-052），且无 adb 设备
RESULT: DEFERRED（不计 PASS）
# 退出码 3
```

## 4. 未覆盖与阻塞

- **阻塞类型 1**：实现缺失 —— Android 捕获/编码/会话客户端未落地。
- **阻塞类型 2**：决策缺失 —— D-052（注入方式：Accessibility vs MediaProjection/Instrumentation）未裁定，
  直接决定 W4.3 的接口形状。
- **阻塞类型 3**：设备缺失 —— 无 adb 设备，真机 HIL 无法执行（W4.4 同因 `DEFERRED`）。
- 解锁条件：D-052 裁定 → W4.2/W4.3 落地 → 接入真机（`adb devices` 至少 1 台）→ 复跑本方向。

## 5. 三条复现命令

```powershell
# 1) 复现 DEFERRED（退出码 3）
powershell -NoProfile -ExecutionPolicy Bypass -File tools/test/matrix/run_matrix.ps1 -Direction w-a
echo $LASTEXITCODE

# 2) 确认无设备
adb devices

# 3) Android 现有可验证的部分（JVM 单测）
cd apps/android; .\gradlew.bat test
```
