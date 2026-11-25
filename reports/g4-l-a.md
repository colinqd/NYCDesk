# G4-L↔A（Linux ↔ Android）方向验收

- 方向：Linux ↔ Android（两个跨平台方向合并记录：`l-a`、`a-l`）
- 结论：**DEFERRED**（不是 PASS；两端都没有可执行对端）

## 1. 一句话结论

Linux 与 Android 都停在「骨架/基础层」：Linux 无 peer 主程序与图形栈，Android 无捕获/解码且无设备，
因此这两个方向都无条件可跑，合并为一份报告并按 `DEFERRED` 记录。

## 2. 交付与任务书对照（W5.1）

| 方向 | 脚本行为 | 现状 |
|---|---|---|
| `l-a` | `run_matrix.ps1 -Direction l-a` → exit 3 | Linux 与 Android 两端均缺可执行产物 |
| `a-l` | `run_matrix.ps1 -Direction a-l` → exit 3 | 同上 |

| 任务要求 | 现状 |
|---|---|
| 五段 e2e | 未执行（无对端） |
| 零件 | Linux：基础层 675 LOC（socket/evdev/caps）；Android：Gradle 骨架 + `InputMapper` 单测 |

## 3. 验收原始输出

```
$ powershell -File tools/test/matrix/run_matrix.ps1 -Direction l-a
[DEFERRED] direction: Linux 与 Android 两端均缺可执行产物
RESULT: DEFERRED（不计 PASS）
# 退出码 3

$ powershell -File tools/test/matrix/run_matrix.ps1 -Direction a-l
[DEFERRED] direction: Linux 与 Android 两端均缺可执行产物
RESULT: DEFERRED（不计 PASS）
# 退出码 3
```

## 4. 未覆盖与阻塞

- **阻塞类型**：两端实现缺失 + Android 设备缺失 + D-052 未裁定。
- 解锁顺序建议：先做 Windows 与单端的跨平台方向（`w-l` / `w-a`），把 Linux↔Android 放到最后，
  避免在两个都不完整的端上互相验证、得到无法归因的失败。
- 解锁条件：Linux peer 可执行 + 图形会话；Android 控制/被控至少一端落地；至少 1 台真机。

## 5. 三条复现命令

```powershell
# 1) 两个方向都返回 DEFERRED(3)
powershell -NoProfile -ExecutionPolicy Bypass -File tools/test/matrix/run_matrix.ps1 -Direction l-a
powershell -NoProfile -ExecutionPolicy Bypass -File tools/test/matrix/run_matrix.ps1 -Direction a-l

# 2) 确认两端产物缺失
ls /mnt/d/MyProg/NYCDesk/build/linux_media/nycdesk_peer
adb devices

# 3) 各自现有可验证部分
cd native/linux_media && cmake --build build   # W3 基础层单测
cd apps/android && .\gradlew.bat test          # W4 JVM 单测
```
