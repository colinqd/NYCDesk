# tools/diag：窗口「有没有内容」的取证三件套（NYCD-262）

判据是**窗口像素**，不是「进程在」。症状是「窗口在、标题栏在、内容全白/全黑」，而同一屏上
Chrome / 记事本正常 —— 这种时候进程、引擎、日志都可能是"正常"的，只有像素能分开它们。

三份脚本共用 `win32interop.ps1`（Win32 枚举 / 抓屏 / 像素统计 / 显示拓扑），因为**判据只有一份**：
实验台说「空白」、产品说「有内容」这类分歧只会在现场暴露，代价最高。

| 脚本 | 干什么 |
| --- | --- |
| `display_topology.ps1` | 记录当前显示拓扑与会话类型（活动路径、`outputTechnology`、`indirect_only`、SessionId、是否 RDP、dwm 是否在跑）。切换拓扑前后各跑一次。 |
| `window_pixel_probe.ps1` | 按窗口像素判一个窗口有没有内容：屏幕腿（`CopyFromScreen`，判据）+ 可选 `PrintWindow(PW_RENDERFULLCONTENT)` 腿（归因），输出 JSON + PNG。 |
| `flutter_blank_bench.ps1` | 可重复实验台：给定 exe + 环境变量，起进程 → 等窗口 → 临时置顶 → 判像素 → 记窗口树/GPU/日志 → 收工，再记一次拓扑。 |

## 判据（与 `native/common/include/nycdesk/common/render_fallback.hpp` 同口径）

窗口首帧专用的 `JudgeWindowFrame`：

- `stddev < 1.5` → **Blank**（整块没有纹理；真实界面哪怕大面积留白，文字/边框/圆角也会把
  stddev 顶到 1.5 以上）
- `non_black <= 0.2%`（luma ≤ 16 算黑）→ **Blank**
- 其余 → **Content**；抓不到帧 → **NoData**（不是「黑」）

**为什么不沿用 `window_region_verdict.hpp` 的 250 亮度门槛**：那个门槛是给**视频帧**留 YUV
往返余量的。窗口像素是 DIB 原样取的，浅色主题的空白窗常落在 `#FAFAFA` / `#FEF7FF`
（luma 249~252）；2026-12-14 实测一块纯色空白窗因此被判成「有内容」，整条降级阶梯一次都没
触发。窗口级证据比视频帧干净，所以判据收紧到「有纹理才算内容」。

luma 权重与 `native/common/src/media/luma.hpp` 一致（`(77R + 150G + 29B) >> 8`），
`tests/native/render_fallback_test.cpp` 有一条用例把两份实现逐值对齐。

## 为什么必须临时置顶

屏幕腿读的是「用户眼睛看到的那层」。被别的窗口挡住时，`CopyFromScreen` 读到的是**别人的
像素** —— 实测把用户正在用的 IDE 窗口当成了我们的白窗（当时结论是反的）。所以
`flutter_blank_bench.ps1` 先 `SetWindowPos(HWND_TOPMOST)` 再抓，抓完立刻还原；
`SetForegroundWindow` 不行：后台进程调不动前台，它会安静地失败。

## 复现一次实验（三种拓扑）

```powershell
# 0) 当前拓扑（切换前必须记）
./display_topology.ps1 -OutFile C:/tmp/topology-before.json

# a) 对照：有直连输出（内屏/外接屏）—— 应当 verdict=Content
./flutter_blank_bench.ps1 -Exe <app.exe> -Label a-direct -SettleSeconds 4 -PrintWindow

# b) 只有虚拟显示器：DisplaySwitch.exe /external（或只留 usbmmidd），切完再记拓扑
./display_topology.ps1 -OutFile C:/tmp/topology-virtual-only.json
./flutter_blank_bench.ps1 -Exe <app.exe> -Label b-virtual -SettleSeconds 4 -PrintWindow

# c) RDP 会话：本机不方便制造（会踢掉控制台会话），只能在真实现场跑
./flutter_blank_bench.ps1 -Exe <app.exe> -Label c-rdp -SettleSeconds 4 -PrintWindow

# 收工：切回原拓扑，再记一次
./display_topology.ps1 -OutFile C:/tmp/topology-after.json
```

`DisplaySwitch.exe` 只切"用哪块屏"，**不改分辨率以外的任何设置**；切回用 `/clone`（两块屏
同画面时）或 `/extend`。每条命令的输出（含 `before/after` 拓扑）都要留档 —— 报告里的
「切了什么、怎么切回」就是这两份快照。

## 引擎日志在哪

Windows 嵌入层的 `FML_LOG` 走 **stderr**（不是 stdout）。带 `FLUTTER_ENGINE_SWITCHES` 起的
debug 构建能拿到 `[INFO:flutter/...]` 行；release 构建里这个环境变量读取被
`#ifndef FLUTTER_RELEASE` 编译掉了（`shell/platform/common/engine_switches.cc`），所以正式包
只能看产品自己打的 `render_health` / `renderer_fallback` 行。
