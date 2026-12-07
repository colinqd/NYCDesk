# 三端图标的来源与生成管线

本目录（以及 `assets/tray/`、`windows/runner/resources/`、`apps/android*/…/res/mipmap-*`）
下的图标**不是手绘的**，全部由 `tools/icons/make_icons.py` 从一张源图生成。

## 出处与许可

- 源图：`github.com/colinqd/ycdesk` 的 `assets/icon.png`（192×192）。
- 仓库内副本：[`tools/icons/source/ycdesk-icon.png`](../../../tools/icons/source/ycdesk-icon.png)，
  sha256 `87cb2f2ffe992652bb4fa768c73719a37b5852ab17fbf8e170e888f7a42b0761`
  （与 ycdesk 仓库里那份逐字节相同）。
- 许可：MIT，Copyright (c) 2024 YCDesk。全文：

```
MIT License

Copyright (c) 2024 YCDesk

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## 为什么不直接用那张图

源图是**白色圆角底板 + 淡蓝（#5FBAFD）YC 字形**，底板本身就是背景，不是透明底上的白色字形。
原样搬过来的后果：

- Android 传统图标：白色底板放在浅色启动器主题里，轮廓与背景同色，只剩一团淡蓝笔画；
  在深色启动器里又变成一块突兀的白砖。
- Windows：浅色任务栏/资源管理器背景上同样没有轮廓。

所以这里只取**字形**，底板换成 `UiPalette.SINK`（#0D1117，与 Android 画面底色同一档），
字形换成 `UiPalette.ACCENT`（#58A6FF，与界面强调色同一档）——源图的 #5FB9FD 与本工程的
强调色（#58A6FF）本来就只差几个色阶。底板与字形的对比度因此和界面文字同一口径：7.5:1。

## 管线

```
tools/icons/source/ycdesk-icon.png (192²)
  │  字形蒙版：蓝减红（白底两通道相等 → 0；淡蓝字形约 158）
  │  切掉底板的淡蓝阴影（蓝减红 ≤12），得到 84×84 的 alpha 蒙版
  ├─→ 启动器 / exe：圆角底板(SINK, r=20%) + 字形(ACCENT, 56%~70%)
  ├─→ 圆形启动器：同上，底板裁成圆
  ├─→ adaptive 前景：只有字形，46% 居中（底板由 <background> 提供）
  ├─→ 托盘 idle：底板 SURFACE_SOLID + 字形 INK_MUTED
  ├─→ 托盘 controlled：底板 DANGER + 字形 #FFFFFF
  └─→ 三背景对照预览图 reports/assets/NYCD-173-icon-preview.png
```

颜色不写死在这份文档里，而是由脚本每次从
`apps/android/app/src/main/java/com/nycdesk/app/view/UiPalette.kt` 现读 `SINK` /
`SURFACE_SOLID` / `ACCENT` / `INK_MUTED` / `DANGER` 五个常量；常量改名或删掉，脚本直接报错退出。
唯一的例外是托盘「被控中」的字形用纯白：调色板里最亮的 `INK`(#E6EDF3) 压在 `DANGER`(#F85149)
上只有 2.8:1，白色是 3.4:1，而这个状态是最需要一眼看见的。

**托盘两态怎么区分**（`app_tray.dart` 只按状态切文件，不看文件名以外的任何东西）：

| | 底板 | 字形 | 与深色任务栏(#202020)的相对亮度 |
|---|---|---|---|
| `tray_idle.ico` | `SURFACE_SOLID` #161B22 | `INK_MUTED` #8B949E | 0.011 |
| `tray_controlled.ico` | `DANGER` #F85149 | #FFFFFF | 0.261 |

两态是**同一形状、不同底色**：相对亮度 0.011 vs 0.263（两者对比度 5.2:1），不是只靠红/灰的色相差 ——
红绿色觉异常的人看到的是「暗块 / 亮块」，仍然分得出。深色任务栏上 idle 的底板本来就看不见
（1.06:1），此时读的是灰字形（5.3:1）；浅色任务栏上读的是整块深底板（15.6:1）。

## 尺寸与安全区

- 启动器传统图标 48/72/96/144/192（mdpi…xxxhdpi），字形占画布 56%（≤72px 放大到 58~70%）。
  放大是刻意的：源图 56% 的比例在 16~32px 下笔画只剩 1.5px，缩下来就是一团糊。
- adaptive 前景 108/162/216/324/432，字形占 46%。不是 66%：字形四角就是 Y 的两个臂端，
  方框对角线是边长的 1.41 倍，66% 时对角线半径 50.4dp，圆形遮罩（半径 36dp）会把臂端削平；
  46% 时是 35.1dp，落在遮罩内（`make_icons.py` 的注释里有这段算式）。
- Windows exe 图标 16/24/32/48/64/128/256，每帧原生渲染，不是拿 256 缩一遍。
- 托盘 16/20/24/32/40/48，对应 100%~300% 的缩放比例。

## 重建

```bash
python tools/icons/make_icons.py          # 重建全部产物 + 预览图
python tools/icons/make_icons.py --check  # 校验磁盘产物是否与源图一致（比像素，不比字节）
```

需要 Pillow（本机 12.3.0）。`--check` 比的是解码后的像素：不同 Pillow 版本的 zlib 输出不同，
比字节会在别人机器上误报「不一致」，误报几次之后这条断言就没人信了。

## 还没有做的

`nycdesk_host.exe` / `nycdesk_client.exe` 仍是链接器默认图标：native 侧没有 `.rc`，
要加就得动 `native/host/CMakeLists.txt`（新增 `.rc` 源文件 + `if(WIN32)` 分支，
MinGW 与 MSVC 各验一遍）。那两处正被 NYCD-172 占着，本批不碰。生成器已经把 exe 用的
ICO 渲染路径备好（`app_icon` + `ico_bytes`），接的时候只需在 CMake 里列一个 `.rc`。
