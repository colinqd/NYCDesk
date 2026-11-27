# 从这里开始：GDI / DXGI 路径的远端光标烘焙（NYCD-49）

- 生成时间：2026-11-27 16:55（Asia/Shanghai）
- 对应缺陷：用户报的第 4 条「连上之后看不到鼠标光标 —— 能点击、能滚，但画面上没有指针」
- 一句话结论：协议与状态位早就通了；**用户那几次真机会话跑的是 GDI 路径**（脚本里 `--capture gdi` 强制），
  而 GDI 的 `BitBlt` 抓不到指针、`cursor_baked` 恒 false。现在 GDI（以及 DXGI）自己把系统光标合进帧。

## 三个产物（按重要性）

| 文件 | 是什么 | 怎么读 |
|---|---|---|
| `gdi-with-cursor-full.png` | GDI 路径抓的一整帧（1920×1080），指针在 (900,500) | 直接打开看箭头 |
| `gdi-cursor-crop-x4.png` / `gdi-no-cursor-crop-x4.png` | 同一区域 4 倍放大：带光标 / `--no-cursor` 对照 | 左边有箭头，右边只有网格 |
| `gdi-cursor-moved-crop-x4.png` | 把指针挪到 (1300,760) 后再抓 | 箭头跟着走，不是只画第一次的位置 |

`gdi-cursor-diff-x4.png` 是把「带光标帧」与「不带光标帧」逐像素相减后把差异涂红：
差异**只有 144 个像素，全部落在指针的 32×32 矩形内**（bbox 900,500–911,518，正是常用箭头的 12×19 脚印）。

`ascii-view.txt` 是同一批区域的 ASCII 渲染（本模型的图像路由看不了图，所以证据以像素统计 + ASCII 为准）。

## 这些图是怎么来的（可复现）

工具都在 `~/.capy/work/col49`（脚手架，**不入库**）：

1. `evidence_gdi.cpp`（链接产品库 `nycdesk_win_media.lib`）：同一进程里铺一块中性背景窗 → `SetCursorPos`
   → 用产品代码 `GdiCapture` + `ReadSystemCursor` + `CompositeCursor` 连抓 5 帧（`allow_cursor=1`），
   再抓 5 帧（`allow_cursor=0`）→ 逐像素比对 → 落 BMP。
   背景窗只是「桌面内容」（避免把用户桌面上的真实内容截进证据），指针仍然是产品代码画进去的。
2. 命令行与实测输出（全文见 `evidence-run.txt`）：

```
$ evidence_gdi.exe 900 500 1300 760
capture_diag backend=gdi stage=ready cursor_baked=1
capture_diag backend=gdi stage=ready cursor_baked=0
光标位置请求=(900,500) 实际=(900,500) ReadSystemCursor=1 形状=32x32 热点=(0,0)
Init(allow_cursor=1) ok level=gdi cursor_baked=1
Init(allow_cursor=0) ok level=gdi cursor_baked=0
抓帧瞬间的真实指针左上角=(900,500) 32x32
[位置1] 差异像素=144 bbox=(900,500)-(911,518)；其中落在指针矩形(900,500 32x32)内=144 bbox=(900,500)-(911,518)
[位置2] 差异像素=144 bbox=(1300,760)-(1311,778)；其中落在指针矩形(1300,760 32x32)内=144 bbox=(1300,760)-(1311,778)
```

3. 帧 → PNG 用 PIL 转（`frame_with_cursor.bmp` → `gdi-with-cursor-full.png`），4 倍放大用 `Image.NEAREST`。

## 为什么之前落到 GDI（诊断，不是猜）

三次真机运行的宿主日志里都是 `capture_level=gdi capture_degraded=0` 且**没有任何降级行**——
这与「WGC 失败后降级」矛盾（降级会打 `host: 捕获降级 ...` 且 `capture_degraded=1`）。
真正原因在启动脚本：

- `tools/test/e2e/android_control_e2e.ps1:143` → `"--capture", "gdi"`
- `tools/test/manual-session.ps1:228` → `"--capture", "gdi"`
- `tools/test/wsl-cross-signaling.ps1:106` → `"--capture", "gdi"`

`--capture` 是**强制**语义（`native/host/main.cpp:339` 置 `capture_forced`，`host_runner.cpp:224` 只试这一级），
所以阶梯从来没被走到，`capture_degraded=0` 也就自然成立。

实测这台机器上三条路径各自是什么状态（同样是产品代码，只是换 `--capture`）：

| 级别 | 结果 | 证据 |
|---|---|---|
| `wgc-display` | **可用**，`capture_diag backend=wgc_display stage=ready cursor_baked=1`，10 帧非黑 0.9884 | `level-wgc-display.log` |
| `dxgi` | 不可用：`stage=DuplicateOutput hr=0x887A0004`（DXGI_ERROR_UNSUPPORTED） | `level-dxgi.log` |
| `gdi` | 可用，现在 `cursor_baked=1` | `level-gdi.log` |

DXGI 为什么不可用：输出只枚举在**独显** `NVIDIA GeForce RTX 4050 Laptop GPU`（vendor 0x10DE / device 0x28E1）上，
而两块 AMD 适配器（vendor 0x1002，Ryzen 780M 核显）**一块输出都没有** ——
这正是 `capture_dxgi.cpp` 文件头写的 Optimus/APU+独显签名：桌面由哪块适配器合成与输出枚举在哪块不一致时，
在同一块适配器上 `DuplicateOutput` 只会返回 `DXGI_ERROR_UNSUPPORTED`。
独立小探针（不经过本项目代码）复现了同一个码，所以这不是我们的实现问题。
（**推断**部分：具体是 MUX 还是驱动行为，本机无法进一步分离；已把适配器名与 vendor/device 打进日志，换台机器可直接复核。）

## 宿主日志现在长什么样

`host-gdi.log`（`--capture gdi`，即用户当前真机口径）：

```
capture_diag backend=gdi stage=ready cursor_baked=1
host_state capture_level=gdi capture_degraded=0 encoder=mf_software
```

`host-ladder.log`（不给 `--capture`，走阶梯）：

```
capture_diag backend=wgc_display stage=ready cursor_baked=1
host_state capture_level=wgc capture_degraded=0 encoder=mf_software
```

失败时的形状（DXGI 那条，真机上就是这两行）：

```
capture_diag backend=dxgi stage=DuplicateOutput hr=0x887A0004
capture_diag backend=dxgi stage=DuplicateOutputAdapter adapter="NVIDIA GeForce RTX 4050 Laptop GPU" vendor=0x10DE device=0x28E1
```

## 还没做的（别把这份证据读大）

- 这是**被控端（Windows）侧**的帧证据：证明帧里真的画上了指针。手机端把这一帧显示出来这一步
  属于 Android 交互线程的文件范围，本线程没有在手机上验。
- 光标在「本屏之外」（多屏、用户把鼠标移到副屏）时帧里不会有指针，这是设计如此
  （`CompositeCursor` 返回 false），但上层目前拿不到「这一帧没有指针」这个信息 —— 见报告「遗留」。
