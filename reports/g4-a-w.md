# G4-A→W（Android 主控 → Windows 被控）方向验收

- 方向：Android 控制端 → Windows 被控端
- 结论：**DEFERRED**（不是 PASS；无 Android 控制端实现，且无 adb 设备）

## 1. 一句话结论

Windows 被控端已就绪，但 Android 控制端（解码上屏 + 输入采集）未落地（W4.1/W4.2 范围），
本环境也无设备可装，故该方向标 `DEFERRED`。

## 2. 交付与任务书对照（W5.1）

| 任务要求 | 现状 |
|---|---|
| 方向驱动脚本 | 已交付，`-Direction a-w` 返回 exit 3 + 原因 |
| Windows 被控端 | 就绪（同 `reports/g4-w-w.md` 的被控端） |
| Android 控制端 | 缺：无解码/渲染（`SurfaceView` + MediaCodec 未接）、无本地输入采集 |
| 真机 | 缺：`adb devices` 为空 |
| 五段 e2e | 未执行 |

## 3. 验收原始输出

```
$ powershell -File tools/test/matrix/run_matrix.ps1 -Direction a-w
[DEFERRED] direction: 无 Android 控制端（W4.2 未落地），且无 adb 设备
RESULT: DEFERRED（不计 PASS）
# 退出码 3
```

## 4. 未覆盖与阻塞

- **阻塞类型**：实现缺失（W4.2 控制端）+ 设备缺失（无 adb 真机）。
- 依赖：Android 控制端还需要 Windows 被控端在局域网可达；A4 已证同网段可达，但未在 Android 上验证。
- 解锁条件：W4.2 落地（MediaCodec 硬解 + 触摸/键映射接入会话）→ 真机安装 → 复跑本方向。

## 5. 三条复现命令

```powershell
# 1) 复现 DEFERRED（退出码 3）
powershell -NoProfile -ExecutionPolicy Bypass -File tools/test/matrix/run_matrix.ps1 -Direction a-w
echo $LASTEXITCODE

# 2) 确认无设备
adb devices

# 3) 现有 Android 侧可验证部分
cd apps/android; .\gradlew.bat test
```
