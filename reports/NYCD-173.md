# NYCD-173 把 ycdesk 的图标用到三端

分支 `feat/NYCD-173-brand-icon`（从 main `5092f7ef` 起）。本地提交，未 push、未开 PR。

## 结论

三端图标全部换成 ycdesk 的 YC 字形：Android 主控、Android 服务器、Windows 桌面 exe、托盘两态。
全部产物由一条命令从一张源图生成，颜色现读 `UiPalette.kt`，出处与 MIT 许可写在
`apps/desktop_ui/assets/icons/README.md`。

## 前提修正：源图不是「白字形 + 透明底」

任务书说源图主体是「近白色字形 + 透明背景」。实测不是：

```
$ python -c "…Counter(不透明像素)…"
assets/icon.png (192,192) opaque px: 22994 top colors:
  (253,253,253) 15493   ← 白**底板**
  (95,186,253)    ~500   ← 淡蓝**字形**（蓝减红 158）
底板 a>200 的 bbox=(20,20,171,171) 即 152×152，圆角 10px；字形 bbox 84×84 居中。
```

也就是说源图是**白色圆角底板 + 淡蓝 YC 字形**。这改变了修法：不是「给白字形加深色底板」，
而是**丢掉白底板、只取字形**，底板换成 `UiPalette.SINK` #0D1117、字形换成 `UiPalette.ACCENT`
#58A6FF（源图的 #5FBAFD 与本工程强调色本来就只差几个色阶）。

顺带一个反面证据：ycdesk 自己的 adaptive icon 底板是 `#FFFFFF`，白色字形压在白底上 ——
那张图标在浅色启动器主题里等于没有轮廓。不能照抄。

## 改动

| 文件 | 改动 |
|---|---|
| `apps/android/app/src/main/AndroidManifest.xml:32,34` | `android:icon` / `android:roundIcon`（之前两行都没有 → 系统默认机器人） |
| `apps/android_server/app/src/main/AndroidManifest.xml:28,30` | 同上（服务器 App 之前也没有图标） |
| `apps/android/{,../android_server}/app/src/main/res/mipmap-*/` | 5 密度 × {ic_launcher, ic_launcher_round, ic_launcher_foreground} |
| 同上 `res/mipmap-anydpi-v26/ic_launcher{,_round}.xml` | adaptive icon（底板色 + 前景） |
| 同上 `res/values/colors.xml` | `ic_launcher_background` = `#0D1117`（= UiPalette.SINK） |
| `apps/desktop_ui/windows/runner/resources/app_icon.ico` | 16/24/32/48/64/128/256，每帧原生渲染 |
| `apps/desktop_ui/assets/tray/tray_{idle,controlled}.ico` | 16/20/24/32/40/48 |
| `tools/icons/make_icons.py` | 生成器（`--check` 校验、`--preview` 出对照图） |
| `tools/icons/source/ycdesk-icon.png` | 源图副本（sha256 `87cb2f2f…b0761`） |
| `apps/desktop_ui/assets/icons/README.md` | 出处、MIT 全文、管线、两态区分方式 |
| `reports/assets/NYCD-173-icon-preview.png` | 三背景 × 各尺寸 1:1 对照图 |
| `reports/stage-b-metrics.md` | 门禁自己刷新的（tools 90→91 文件，只影响「含 Python 工具链」的诊断口径） |

没有动界面逻辑、没有动 `docs/ui-ia.md`、没有动 `native/`（NYCD-172 在改那边）。

## 设计取舍

**底板色**：#0D1117 = `UiPalette.SINK_ARGB`，与 Android 画面底色同一档。对比度 7.5:1。

**adaptive 前景占比 46%，不是 66%**：字形四角就是 Y 的两个臂端，方框对角线是边长的 1.41 倍。
66% 时对角线半径 0.66×108/2×1.41 = **50.4dp**，远超 66dp 安全区半径 33dp，圆形遮罩
（可见直径 72dp，半径 36dp）会把两个臂端削平。46% 时实测 35.36dp，落在 36dp 内 ——
`make_icons.py` 的注释里写了这段算式，`verify` 脚本量了实测值。

**传统 PNG（API < 26）带同一块深色底板**，不靠描边：描边在 48px 上要吃掉 1.5px 的笔画宽度，
而底板能顺带解决「白底白图」与「深色启动器里一块白砖」两个方向的问题。底板圆角 20%、内缩 2%，
在会被遮罩的启动器上和不遮罩的老启动器上都成立。

**小尺寸 optical sizing**：源图字形占 56%，16~32px 下笔画只剩 1.5px。生成器按尺寸放大到
58%（48~72px）/ 62%（32px）/ 66%（24px）/ 70%（≤20px）。这是图标行业的常规做法，
不是随手改比例。

**托盘两态怎么区分**（`app_tray.dart` 只按 phase 选常量，`setIcon(active ? controlled : idle)`，
不读文件内容、不比对旧图，换图不影响状态同步）：**同一形状、不同底色**。

| | 底板 | 字形 | 相对亮度 |
|---|---|---|---|
| idle | `SURFACE_SOLID` #161B22 | `INK_MUTED` #8B949E | 0.011 |
| controlled | `DANGER` #F85149 | #FFFFFF | 0.263 |

两态对比度 5.2:1，且亮度差 24 倍 —— 红绿色觉异常的人看到的是「暗块 / 亮块」，不只靠色相。
深色任务栏上 idle 的底板看不见（1.06:1），此时读灰字形（5.3:1）；浅色任务栏上读整块深底板（15.6:1）。
`docs/controlled-mode.md` 原文写的是「灰环 / 红点」，改成了「灰 / 红」——留着反向描述比没有描述更贵。

**唯一不在调色板里的颜色**：controlled 的字形用纯白。`INK`(#E6EDF3) 压在 `DANGER`(#F85149) 上
只有 2.8:1（不到 3:1 的图形门槛），白色 3.4:1。

## 验证

**生成器可复现**（一条命令重建 39 个产物 + 预览图）：

```
$ python tools/icons/make_icons.py
写入 39 个文件（源图 tools\icons\source\ycdesk-icon.png，字形蒙版 84×84）
预览图 …\reports\assets\NYCD-173-icon-preview.png 2752×2296
$ python tools/icons/make_icons.py --check
图标产物与源图一致：39 个文件          exit=0
```

`--check` 的反向验证（不能变红的断言不算断言）：把 `mipmap-mdpi/ic_launcher.png` 中心一个像素涂红 →

```
stale: apps\android\app\src\main\res\mipmap-mdpi\ic_launcher.png
图标产物与源图不一致：1/39 个文件（跑 python tools/icons/make_icons.py 重建）   exit=1
```

**这条断言第一版是假的**：原来用 `ImageChops.difference(a,b).getbbox()`，而 Pillow 10 起
`getbbox()` 默认只看 alpha 通道，两张不透明图的 alpha 差值恒为 0 —— 涂红一个像素照样返回「一致」。
现在按通道拆开逐个比（`_same_pixels`），负样本会变红。同一处 bug 也污染了 APK/exe 的逐像素比对，
已用同一方法重跑（见下）。

**Android**（两个 APK 都重新打包）：

```
$ ./gradlew :app:assembleDebug            → BUILD SUCCESSFUL（主控 45s / 服务器 59s）
$ aapt2 dump badging app-debug.apk
  application: label='NYCDesk' icon='res/mipmap-anydpi-v26/ic_launcher.xml'
  application-icon-{160,240,320,480,640} → res/mipmap-anydpi-v26/ic_launcher.xml
$ aapt2 dump resources app-debug.apk | grep -A6 mipmap/ic_launcher
  (mdpi) …(xxxhdpi) → res/mipmap-*-v4/ic_launcher.png  + (anydpi-v26) → xml
```

label 仍是 `NYCDesk`；服务器 APK 是 `NYCDesk 服务器`。APK 里抽出的
`mipmap-mdpi/xxxhdpi/xxhdpi-round/xxxhdpi-foreground` 四张 PNG 与源产物**逐通道相同**
（负样本涂红一格 → 不同）。

**桌面**：

```
$ flutter build windows --debug
  √ Built build\windows\x64\runner\Debug\nycdesk_desktop_ui.exe
$ [System.Drawing.Icon]::ExtractAssociatedIcon(exe)   → 32×32
$ PrivateExtractIcons(exe, 256)                       → 256×256、48×48
三张与生成器同尺寸帧逐通道相同（负样本涂红一格 → 不同）
```

注：首次 `flutter build windows` 失败在 POST_BUILD 找 `nycdesk_host.exe`，那是预存在的前置
（`windows/copy_runtime_deps.cmake` 要求先构建 native/win_media），与本次改动无关；
`bash tools/build/build_win_media.sh` 之后同一命令一次通过。

**测试与门禁**：

```
$ ./gradlew :app:testDebugUnitTest --rerun-tasks
  tests=1038 failures=0 errors=0 skipped=3   ← 与基线 1038/0/3 一致（解析 107 个 XML）
$ python tools/ci/runall.py
  PASS ×10   dup ratio=0.014684 files=945 tokens=20078/1367296 cap=20509 headroom=431
             input_digest=887316ebc172（余量 431 > 200，不黄）
$ python tools/ci/runall.py --selftest
  SELFTEST 44/44 DETECTED -> OK
$ flutter analyze → No issues found
$ python -m py_compile tools/icons/make_icons.py → OK
```

**对照图**：`reports/assets/NYCD-173-icon-preview.png`（2752×2296）。四组 × 三背景
（浅灰 #F0F0F0 / 纯白 / 深色 #202020），全部 1:1 像素：启动器 16~256、圆形 48~192、
托盘 idle 与 controlled 各 16~48。哪一档糊、哪一档在某个背景上看不清，直接可见。

## 没做的

**`nycdesk_host.exe` / `nycdesk_client.exe` 仍是链接器默认图标。** native 侧没有 `.rc`，要加就得改
`native/host/CMakeLists.txt`（新增 `.rc` 到 `add_executable` 的源列表 + `if(WIN32)` 守卫），
而那个文件正被 NYCD-172 占着（宿主持久身份），本批不碰。代价估：新增 `native/host/app.rc`
约 6 行（`IDI_APP_ICON ICON "…ico"`）+ CMake 3 行；要验 MinGW 与 MSVC 两套（`windres` 与
`rc.exe` 对 PNG 帧 ICO 的处理都要各跑一次），约 40 分钟含构建。生成器的 `app_icon`/`ico_bytes`
已经能出这两份 ICO，接的时候只需在 CMake 里列一个 `.rc`。

## 复现

```bash
python tools/icons/make_icons.py            # 重建全部图标 + 预览图
python tools/icons/make_icons.py --check    # 校验（比像素）
```

需要 Pillow（本机 12.3.0）。改了 `UiPalette.kt` 的五个常量之一，脚本下次运行就会跟着变色；
常量改名会直接报错退出，不会静默用旧色。

## 给用户的话

新 APK 装好后，图标出现在**启动器（桌面）里**，`NYCDesk` 那一项；深色底板 + 蓝色 YC，
浅色主题与深色主题下都能看见轮廓。Windows 端 `nycdesk_desktop_ui.exe` 换图标后**通常要重启
资源管理器或重新登录才刷新**（Explorer 缓存 exe 图标，不清缓存不会自己变）——我没有去清你的
图标缓存（`ie4uinit` 之类会打乱你桌面上的图标排布）。
