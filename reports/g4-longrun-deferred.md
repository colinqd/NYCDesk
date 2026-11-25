# G4 长稳：其余方向（DEFERRED）

- 范围：`w-l`、`l-w`、`w-a`、`a-w`、`l-a`、`a-l`
- 结论：**DEFERRED**（不是 PASS；缺可执行对端）

## 1. 一句话结论

长稳脚本已支持全部方向，但除 `w-w` 外都没有可执行对端（Linux 无 peer、Android 无捕获/解码与真机），
因此这 6 个方向一律返回 `DEFERRED`(3)，不产出假的长稳数据。

## 2. 交付与任务书对照（W5.2）

| 方向 | 脚本行为 | 现状 |
|---|---|---|
| w-l / l-w | `longrun_matrix.ps1 -Direction <dir>` → exit 3 | 缺 Linux peer（W3 仅基础层） |
| w-a / a-w | 同上 | 缺 Android 端实现 + 无 adb 设备（W4.3 阻塞 D-052） |
| l-a / a-l | 同上 | 两端均缺 |

## 3. 验收原始输出

```
$ powershell -File tools/test/longrun_matrix.ps1 -Direction w-a
[DEFERRED] direction: 无 Android 被控端（W4.3 阻塞 D-052）且无 adb 设备
RESULT: DEFERRED（不计 PASS）
# 退出码 3；摘要 reports/evidence/w5-2/20261125/w-a-summary.json
```

## 4. 未覆盖与阻塞

- 阻塞与解锁条件见各方向的 e2e 报告（`reports/g4-w-l.md`、`g4-l-w.md`、`g4-w-a.md`、`g4-a-w.md`、`g4-l-a.md`）。
- 长稳额外要求：目标端必须能连续 30 分钟稳定收帧（不受锁屏/休眠/焦点影响），真机需先关闭省电与自动锁屏。
- 阈值与本卡一致，不因平台不同而放宽。

## 5. 三条复现命令

```powershell
# 1) 任选一个不可执行方向，确认返回 DEFERRED(3)
powershell -NoProfile -ExecutionPolicy Bypass -File tools/test/longrun_matrix.ps1 -Direction w-a

# 2) 看 DEFERRED 摘要
Get-Content reports\evidence\w5-2\20261125\w-a-summary.json

# 3) 解锁后在目标平台用同一脚本复跑
powershell -File tools/test/longrun_matrix.ps1 -Direction w-l -Minutes 30
```
