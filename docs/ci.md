# CI：唯一门禁执行者

本文件写「远端跑什么、本地怎么复现、失败怎么定位」。改 CI 只改三处：步骤清单
`tools/ci/steps.json`、workflow `.github/workflows/ci.yml`、本地入口 `tools/ci/ci_local.sh`。

## 1. 口径

- **合并前必须远端 CI（`.github/workflows/ci.yml`）全绿。** 分支保护里把下表 8 个 check 全部设为 required。
- `python tools/ci/runall.py`（12 道门禁 + `--selftest`）是 **local mirror of ci steps**：
  它是 `checks` job 里的两步，不是另一套放行依据。本机全绿不替代远端绿。
- 静态检查（detekt / ktlint / ruff）在 `.github/workflows/lint.yml`（COL-237），不在 ci.yml 重复。
  发布打包在 `release.yml`，同样不重复。
- 每道验证打一行 `GATE <名字>=PASS|FAIL|SKIP detail=…`，日志落在 `build/ci/logs/<step-id>.log`
  并作为 artifact 上传。失败时先看 GATE 行，再看同一 step 的日志尾部（执行器会直接打印最后 15 行）。

## 2. job 与 check 名

| check 名（GitHub UI 显示为 `CI / <名字>`） | runner | 步骤（steps.json id） | 超时 |
|---|---|---|---|
| `checks` | ubuntu-24.04 | workflow-sync、gen、runall、selftest、encoding、verify-selftest、changelog | 22 min |
| `go` | ubuntu-24.04 | go.vet、go.test（`-race -count=1`） | 12 min |
| `android-unit` | ubuntu-24.04 | android.prewarm（`prewarmRobolectricDeps`）、android.unit（`:app:testDebugUnitTest --rerun-tasks --no-daemon --offline`） | 25 min |
| `flutter-desktop` | windows-2022 | flutter.pub、analyze、test（`-j 1`） | 22 min |
| `flutter-build` | windows-2022 | 下载 artifact `win_media-msvc`（`needs: native-msvc`）、flutter.pub、build windows --debug | 20 min |
| `native-mingw` | windows-2025 | mingw.configure / build / ctest | 27 min |
| `native-msvc` | windows-2025 | msvc.build（`tools/build/build_win_media.sh`）、msvc.ctest | 27 min |
| `linux-media-transport` | ubuntu-24.04 | linux-media.transport（`native/linux_media/container/run-ci.sh`，CAPTURE=OFF） | 15 min |
| `linux-media-tls` | ubuntu-24.04 | linux-media.tls（`native/linux_media/container/run-tls-ci.sh`，只依赖 libssl-dev） | 15 min |
| `native-common-linux` | ubuntu-24.04 | linux-common.configure / build / ctest（`native` 的 `common-gcc-debug` 预设） | 27 min |

**`native-common-linux` 为什么单独一条**：`native/common` 里写的是**两端共用**的判据，但它的 POSIX
分支此前没有任何车道编译过 —— 两条 linux 车道都只建 `native/linux_media` 自己的用例，`nycdesk_tests`
从没在 Linux 上编过（NYCD-300 的 R-03 就是这样活到复查才被发现）。这条车道用仓库自带的
`common-gcc-debug`（Ninja + g++ + `NYCDESK_WERROR=ON`）配置、构建、跑 ctest；POSIX 分支里任何一个
编译错误或判据错误，从此都会在 PR 上直接红。是否把它加进分支保护的 required 列表由 Captain 在 ruleset
里决定（本 PR 不改仓库设置）。

**本机怎么复现（WSL）**：仓库在 WSL 里通常挂在 `/mnt/c`、`/mnt/d` 这类 DrvFs 上，而 DrvFs 不上报
POSIX 权限位 —— 预设 `common-gcc-debug` 把构建目录放在仓库内（`build/ci/common-gcc-debug`），于是
`tests/native/media_bmp_test.cpp` 的「不可读文件必须报 `AccessDenied`」造不出 `EACCES`，固定假红并
连带 `all_suites`（**本树实测 87/89**，人审 8 次同结果）。在 DrvFs 检出上复现这条车道要用
`common-gcc-debug-wsl` 预设（与 `common-gcc-debug` 只差 `binaryDir=/tmp/nycdesk-common-gcc-debug`，
权限位才真实；本树同一份代码 89/89）：

> 注意 `tests/native/pin_store_test.cpp` 的「替换期间读取不许变 `IoError`」是**压测竞态**：DrvFs 上偶发红
> （人审 8 次全绿，本线程一次撞红），不是固定假红，别据此判断挂载语义。

    cd native && cmake --preset common-gcc-debug-wsl \
      && cmake --build --preset common-gcc-debug-wsl \
      && ctest --preset common-gcc-debug-wsl --output-on-failure

远端 runner 的检出在本地盘上，不受这条影响；`bash tools/ci/ci_local.sh --wsl` 跑的是与 CI 逐字的命令
（`common-gcc-debug`），DrvFs 检出下同样会看到那 1 条固定红与 `all_suites` 的连带红——那是挂载语义，
不是回归。

**`linux-media-tls` 为什么单独一条**：`tls_openssl.cpp` 原来只挂在 capture 级（要 X11/libva/openh264），
而 capture 级不在任何车道里 —— 于是这个文件一行都没被 CI 编译过，NYCD-254 的「钉中间 CA 只比 SPKI
不验签发」因此活了很久。这条车道只装 `libssl-dev`，把 TLS 级真的编进来、真的跑用例，并用
`tools/ci/tls_cases.py` **逐条核对必需用例名**（含「自签叶子」「外来叶子」两条坏输入）：用例被摘掉
时 ctest 仍是 100% 通过、但核对器会红（反向护栏见 §2.2）。

job 之间并行，所以整条 workflow 的墙钟约等于最慢的 job（本机实测 `flutter-desktop` 约 10–12 分钟、
`android-unit` 约 4 分钟；拆出 `flutter-build` 是为了不让构建把测试 job 推过 25 分钟）。

### 2.1 job 超时怎么算（COL-253/261，2026-12-11）

**算式：`job 预算 ≥ Σ(该 job 每个步骤的 timeout_min) + 5`**，5 分钟是 checkout / 装工具链 / 上传产物的固定开销。
`ci_step.py --verify-workflow` 会把这条断言跑一遍，`ci.yml` 与 `steps.json` 两处的
`timeout-minutes` 还必须同值。两个算例（数字都来自实际 pin 的步骤上限）：

| job | 步骤上限 | Σ | +5 | job 预算 |
|---|---|---|---|---|
| `native-msvc` | msvc.build 12 + msvc.ctest 10 | 22 | 27 | **27** |
| `native-mingw` | mingw.configure 4 + mingw.build 10 + mingw.ctest 8 | 22 | 27 | **27** |
| `android-unit` | android.prewarm 2 + android.unit 18 | 20 | 25 | **25** |

为什么按步骤上限而不是按实测墙钟（本机 mingw 合计 228 s、msvc 239 s）：**上限才是某一步可能真的跑到的地方。**
步骤跑到自己的上限时，job 若先被 GitHub 掐掉，`GATE` 行、重试 `WARNING`、`SUMMARY` 一个都写不出来，
失败就退化成一个没有原因的「job timed out」——2026-12-11 之前 `native-msvc` 的 22 分钟**正好等于**
msvc.build 12 + msvc.ctest 10，就是这么一种「看着有余量、其实零余量」的状态。实测数字只用来判断
「离上限还有多远」，写在 `steps.json` 的 `measured` 里并注明出处。

### 2.2 `android-unit` 为什么先跑一步 `android.prewarm`（NYCD-252 B5，2026-12-13）

`android-unit` 曾在同一天里红绿红三次，每次的失败面都是十几条用例同时报
`IOException` / `FileNotFoundException`，位置在 Robolectric 的 `MavenArtifactFetcher`，
重跑就好——**那不是代码，也不是测试**：Robolectric 的 `android-all-instrumented`
产物**不在 Gradle 依赖图里**，它在测试运行期由自己的 fetcher 现下（150 MB，落到 `~/.m2`），
而 CI 的 `actions/cache` 只缓存 `~/.gradle`。于是每次运行都要重下一次：下载打嗝 = 一批用例假红。

现在的形状分三层，缺一层就会退回原样：

1. `apps/android/app/build.gradle.kts` 把这个 artifact 声明成一条**构建期**配置
   （`robolectricRuntimeDeps`，版本与 `@Config(sdk = [34])` 对应），由 `prewarmRobolectricDeps`
   拷成 Robolectric 的离线目录布局（`<artifactId>-<version>.jar`）——它因此进了 `~/.gradle` 缓存。
2. `android.prewarm` 步骤先跑那条拷任务：解析失败**在这一步红**，日志里有 artifact 坐标；
   反向护栏是改错那个版本号：`> Task :app:prewarmRobolectricDeps FAILED` +
   `> Could not find org.robolectric:android-all-instrumented:14-robolectric-99999999-i9.`（实测）。
3. 测试 JVM 只读那个离线目录（`robolectric.offline=true` + `robolectric.dependency.dir`），
   Gradle 侧再加 `--offline`：测试期联网因此不可能发生。护栏是把 `dependency.dir` 指向空目录——
   用例当场红在 `LocalDependencyResolver`（实测），不会再悄悄去下载。


**加步骤或抬步骤上限时**：先改 `steps.json` 的 `timeout_min`，再按算式抬 job 预算，两处一起改，
否则 `--verify-workflow` 报 `timeout_min=… 不够` 或 `两处不一致`。ctest 步骤还有一条更硬的约束：
上限必须容得下 `--repeat until-pass:N` 的最坏情况——`套件时长 + 最慢用例 ×(N−1) + 60 s`。

### 2.2 用例名逐条核对（`linux-media-tls` 的反向护栏，NYCD-254）

ctest 的 `100% tests passed` 只说明「跑了的那几条都过了」，它**不知道**应该跑几条。
用例被从源代码或 CMake 目标里摘掉时，数字变小、结论仍是全绿 —— 本仓库把这种状态叫「绿但没跑」，
NYCD-254 的 P0 就是它的极端形态（整个文件不在任何车道里被编译）。

所以 `linux-media-tls` 的最后一步是 `tools/ci/tls_cases.py`：它把「必须有」的用例名写成常量
（三条钉中间 CA 的身份判据，含「自签叶子」「外来叶子」两条坏输入；外加错 pin、缺链、握后票据三条），
跑一遍二进制并逐个确认名字以 `[       OK ] <name>` 出现。它自己先用 `--selftest` 证明会红
（缺一条 / 一条失败 / 退出码非 0 三种合成输入），再核对真的二进制。

反向护栏 2026-12-13 实测（三次变异，都是「摘掉」）：

| 变异 | 现象 | 车道 |
|---|---|---|
| 改掉一条必需用例的名字（= 从源码里摘掉它） | `缺少必需用例：tls_openssl_pinned_ca_rejects_self_signed_leaf`，`TLS-CASES 5/6 required cases present -> FAIL`，而 ctest 自身仍是 4/4 通过 | **红（exit 1）** |
| 把 TLS 级整个从 CMake 里摘掉 | `No tests were found!!!` + `TLS-CASES 0/6 … -> FAIL` | **红（exit 1）** |
| 只把 `tls_openssl.cpp` 从 `nycdesk_linux_tls` 的源列表里摘掉（其余不动） | 链接期 `undefined reference to nycdesk::transport::CreateTlsProvider` 等 | **红（exit 1）** |
| 还原后重跑 | `TLS-OBJECT <abs>/CMakeFiles/nycdesk_linux_tls.dir/tls_openssl.cpp.o`、`TLS-CASES 6/6 … -> PASS` | 绿（exit 0） |

成功路径的日志还必须**打印这个 TU 的绝对路径**（`TLS-OBJECT …/tls_openssl.cpp.o`）并用 `nm` 确认
对象里有 `CreateTlsProvider`（`TLS-SYMBOL create_tls_provider=1`）：文件被从目标里摘掉时构建/ctest
可能只是「少了一组」而仍然绿，路径与符号是这一级真的编了 TLS 代码的直接证据。

## 3. 本地镜像

```bash
bash tools/ci/ci_local.sh          # 本机平台的全部 job，逐步打 GATE 行
bash tools/ci/ci_local.sh --wsl    # 追加 Linux 专属步骤（经默认 WSL 发行版）
bash tools/ci/ci_local.sh --job go # 只跑一个 job
bash tools/ci/ci_local.sh --list   # 看清单
```

它跑的命令与 ci.yml 逐字相同：两处都只调 `tools/ci/ci_step.py`，命令只写在 `steps.json`。
`ci_local.sh` 先跑 `ci_step.py --verify-workflow .github/workflows/ci.yml`：yml 里多写一条命令、
漏掉一个 step、或重复执行，这里直接红。

本机缺的东西**显式 SKIP 并写原因**（例如没有 WSL 时 `linux-media-transport`、没有
git-cliff 2.14.2 时 `changelog`），不冒充通过；`SUMMARY` 行分别给出 pass / fail / skip。

## 4. 版本 pin

`steps.json` 的 `toolchains` 同时是「文档」和「断言」：

| 工具 | pin | 谁来装 |
|---|---|---|
| Python | 3.12（`match: prefix`，补丁号随镜像） | `actions/setup-python`，`python-version: "3.12"` |
| CMake | 4.3.1 | `pip install cmake==4.3.1`（PyPI 官方 wheel） |
| Ninja | 1.13.2（`match: prefix`，见 §4.3） | `pip install ninja==1.13.2` |
| Go | 1.26.3 | `actions/setup-go` |
| JDK | Microsoft Build of OpenJDK 17.0.12 | `actions/setup-java`（`distribution: microsoft`） |
| Flutter | 3.29.3（Dart 3.7.2） | 本文件里直接下载 stable zip（sha256 写死）+ `--check-versions` 断言 |
| Android SDK | `platforms;android-34`、`build-tools;34.0.0`、`platform-tools` | runner 镜像自带 `cmdline-tools` + 显式 `sdkmanager --install` |
| Gradle | wrapper 8.10.2（仓库内） | `./gradlew` |
| AGP / Kotlin | 8.7.3 / 1.9.22（仓库内） | Gradle |
| git-cliff | 2.14.2（sha256 见 `tools/ci/changelog_gate.sh`） | 脚本按平台下载；装不上显式 SKIP |

**JDK 发行版为什么是 `microsoft` 而不是 `temurin`（NYCD-397，2026-12-24）**：Eclipse Adoptium 安全事件导致
`api.adoptium.net` 返回 403「Adoptium API temporarily offline」（status.adoptium.net 标 Major Outage，无恢复 ETA），
`actions/setup-java` 的 `distribution: temurin` 在装 JDK 阶段就红，`android-unit` / `Android debug APK` 等 job
一条测试都没跑。改用 `distribution: microsoft`：版本清单在 `actions/setup-java` 仓库内（经 `api.github.com` 读取），
17.0.12 的下载地址 `https://aka.ms/download-jdk/microsoft-jdk-17.0.12-linux-x64.tar.gz` 实测 200（191,741,022 字节），
不经过 `api.adoptium.net`；`java -version` 仍报 `17.0.12`，`steps.json` 的 exact pin 不变。

`changelog` 门禁还有一个**仓库状态前置**：`changelog.sh` 按 `上一个 tag..本 tag` 切段，origin 上至少要
有两个 `v*` 版本 tag。CI 是干净检出，tag 没推上去时该步骤打
`GATE changelog=SKIP detail=skip reason=no-version-tags`（不报与代码无关的红）；补推后重跑：
`git push origin --tags`。

每个 job 在跑验证前先 `ci_step.py --check-versions …`，版本对不上直接红（不会带着错的工具链跑出
一版「看起来绿」的结果）。**runner 镜像本身也钉住**：`ubuntu-24.04` / `windows-2025`。2026-12-10 实测 `ubuntu-latest`
在两次运行之间从 24.04 跳到 26.04，`setup-python` 找不到 3.12.10，4 个 job 一起红（§4.3）。
钉住的代价是镜像退役时要手动升一次（GitHub 会提前公告），换来的是「本机验证过的镜像 = CI 跑的镜像」。

**不可 pin 的部分**：MSVC 与 Windows SDK 随镜像滚动；它们每次运行都把实际版本打进日志
（`build_win_media.sh` 打 MSVC/SDK 路径），升级镜像时按日志追溯。

**GCC 家族例外（COL-252，2026-12-11 已钉死）**：`native-mingw` 的编译器原来由 `msys2/setup-msys2`
从滚动仓库装，版本随 runner 变。2026-12-11 一天里四次红，读 CI job 日志找到真因：镜像的 UCRT64
家族已是 `16.2.0-7`，而早期脚本只换了 `gcc`、没换同族的 `libgcc` / `libstdc++` / `cc-libs`，
pacman 直接拒绝事务（`in conflict … breaks dependency`），job 在装工具链阶段就死了，
`mingw.configure/build/ctest` 一步都没跑。

现在 `tools/ci/pin_mingw_gcc.sh` 钉**整族同一个版本**（`16.2.0-7`，`binutils 2.47-5`）：
按带版本号的文件名从 `repo.msys2.org` 取六个包，逐包校验 **sha256 + 字节数**，一次
`pacman -U --overwrite '*'` 事务装完，装完再用 `pacman -Qi` 逐包打印并断言家族一致（不一致红在这一步，
带出版本表），结果写进 `build/ci/mingw-toolchain.txt`。

断言：`ci_step.py --check-versions python,mingw-gcc,mingw-libstdcxx` —— gcc 走 `gcc --version`，
libstdc++ 走 `tools/ci/mingw_toolchain_version.py` 读上面那份表。表不在（pin 步骤没跑/失败）输出
`MISSING`，同样是红，不会静默通过。升级流程写在脚本头部：改 `FAMILY` / `BINUTILS` 与六个哈希、
同步 `steps.json` 的两个 expect、跑一遍 mingw 车道再提交。
`toolchains.gcc`（无断言、只记录）留给 `linux-media` 那条路径继续打印版本。

**runner 的 Visual Studio 大版本也是不受控输入**，与 Python 补丁号、ninja 版本串同一类：我们**依赖**的其实
只有「主版本 = 17」这一条（`flutter_tools` 的 `visual_studio.dart` 把 17 映射成生成器
`Visual Studio 17 2022`，其它任何版本一律映射成 `Visual Studio 16 2019`）。2026-12-10 实测
`windows-2025` 上是 VS **18.12.12412.261**（VS 2026），`flutter build windows` 因此退回 2019 生成器、
报 `could not find any instance of Visual Studio`。所以两个 flutter job 钉 `windows-2022`，并在 job 里断言
`vswhere -latest -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationVersion`
的大版本必须是 17 —— 镜像再换时它第一时间红，而不是让 Flutter 去退一个不存在的生成器。
`native-msvc` / `native-mingw` 仍在 `windows-2025`：它们走 `-G Ninja` + `cl.exe`，不经过 VS 的 CMake 生成器。

缓存：`~/.gradle`（gradle caches/wrapper）、pub cache、Go 模块与构建缓存（setup-go）。
**项目的 `build/` 目录不缓存**：Ninja 按 mtime 判定，缓存还原后的对象必然被重编，而
Flutter 的 `windows/flutter/ephemeral` 里是绝对路径符号链接（CREW 2026-12-01 的 WinError 1920 事故），
还原缓存只会制造「本机绿、CI 红」或反过来。git-cliff 的下载落在 `build/ci/tools`。
**只缓存「下载来的工具」**（git-cliff、钉死的 mingw 包、两个 lint jar、Flutter SDK），
逐个列在 §10；这些目录里没有编译产物，还原它们是纯粹省流量。

## 4.1 远端首跑结果与修复（`bf0ce3d0` 那版 ci.yml）

第一次真跑（run `48467519382`，提交 `a5e62bb2`）8 个 job 里 3 绿 5 红。按 GitHub jobs API 的逐步结论：

| job | 红在哪一步 | 原因与修法 |
|---|---|---|
| `flutter-desktop` / `flutter-build` | `subosito/flutter-action@v2` 本身（exit 127） | Node 20→24 强制迁移后该 action 在 windows 上失败；改为脚本下载 stable zip（sha256 写死）+ 版本断言 |
| `android-unit` | `android-actions/setup-android@v3`（exit 1） | 同一类问题；改为用 runner 自带 `cmdline-tools` 显式 `sdkmanager --install`，`setup-java` 升 v5 |
| `native-msvc` / `linux-media-transport` | `ci_step.py --check-versions`（exit 1） | pip 装的 cmake/ninja 不在 PATH 最前，断言读到镜像自带版本；增加「把 sysconfig scripts 目录写进 GITHUB_PATH」步骤 |

同一轮把 `runs-on` 统一成 `ubuntu-latest` / `windows-latest`，**这个决定在第二次复跑被推翻**
（`ubuntu-latest` 从 24.04 跳到 26.04，4 个 job 一起红）：现在钉 `ubuntu-24.04` / `windows-2025`，见 §4 与 §4.3。
另外 `ci_step.py` 在失败时补打 `::error::GATE …=FAIL detail=…`：没有 job 日志权限时，annotation 里也能看到
是哪一门、什么明细。

## 4.2 失败原因进 annotation：不依赖 job 日志权限

公共仓库的 annotations 可以匿名读（`GET /repos/{owner}/{repo}/check-runs/{id}/annotations`），
job 日志要 admin 权限。所以每个 job 的最后一个步骤是：

```yaml
      - name: annotations（失败原因写进 annotation，公共仓库可匿名读）
        if: always()
        run: python tools/ci/ci_step.py --annotate <job-id>
```

`--annotate` 不碰网络，只读 `build/ci/logs/<step>.log` 里**最后一条** `GATE …` 行（`ci_step.py` 的
`_record_gate` 会把它写进日志，SKIP 也写），外加同一目录下 `probe.*.log`（job 里 shell 探针的产物，
失败时前 6 行发成 warning annotation——装工具链阶段的失败往往一条 GATE 都没有，探针是唯一信息源），然后：

- 有 `=FAIL`：打 `::error title=<job>::GATE <gate>=FAIL detail=<detail>`，紧跟**关键字段落**
  （在日志里按 `CMake Error` → `FAILURE:` → `What went wrong` → `fatal error` → `error C` → `error:`
  的顺序找第一个命中，从该行起最多 15 行，取前 6 行进 error），最后一条
  `::error title=<job>::LOG build/ci/logs/<step>.log`；其余尾部 8 行进 **warning** annotation。
  为什么拆成 error/warning 两档：GitHub 每步只保留 10 条 error + 10 条 warning，超出的静默丢弃——
  全打成 error 的话，最关键的 `LOG` 行会先被丢掉；
- 无论红绿都打 `::notice title=<job>::SUMMARY job=<job> pass=<n> fail=<n> skip=<n>`，
  这样「绿但少跑了门」在 run 页面上也能一眼看出来；job 红但**一条 GATE 都没有**时 SUMMARY 追加
  `no-gate-records`，同时打 `::error title=<job>::GATE ?=FAIL detail=job status=<status>，没有任何 step
  产生 GATE 记录（失败发生在装工具链/action 阶段）` 与 `NO-LOG 未跑到的 step：…`。这一支靠注解步骤上的
  `env: JOB_STATUS: ${{ job.status }}` 区分「红了」与「还没跑到」。

`annotations` 步骤带 `if: always()`，所以它自己写错 job id（`--annotate` 未知 job 退出 2）会把绿 job 变红。
为此 `--verify-workflow` 增加断言：每个 job 必须**恰好有一条** `--annotate <它自己的 id>`，且不得指向不存在的 job。
试红记录（2026-12-10，本机）：把 `native-msvc` 的注解写成 `--annotate gates` → `WORKFLOW-MISMATCH job native-msvc 的
--annotate 步骤应为恰好一条 …实际 ['gates']` rc=1；删掉 `flutter-build` 的整段注解步骤 → `… 实际 []` rc=1；
还原后 `workflow OK: 8 jobs, 21 steps` rc=0。

## 4.3 第二次复跑（`d0de1296`）：2 绿 6 红，全在镜像漂移与断言过严

绿：`flutter-desktop`（首轮红在旧 action 上，改自下 zip 后转绿）、`native-mingw`。
6 个红，三类原因，**没有一条是代码回归**（`checks` / `go` 首轮是绿的，这两轮之间只改了 CI 文件）：

| 现象 | 根因 | 修法 |
|---|---|---|
| `checks`、`go`、`android-unit`、`linux-media-transport` 红在 `setup-python`：`The version '3.12.10' with architecture 'x64' was not found for Ubuntu 26.04` | `ubuntu-latest` 已滚到 Ubuntu 26.04，setup-python 在那里没有 3.12.10 这个构建 | ① `runs-on` 钉回 `ubuntu-24.04`（本机验证过的镜像）② `python-version: "3.12"`，`steps.json` 里 Python `expect: "3.12"` + `match: prefix`（断言 major.minor，补丁号交给镜像） |
| `native-msvc`、`flutter-build` 红在 `--check-versions`：`TOOL ninja=1.13.2.git.kitware.jobserver-pipe-1 expected=1.13.2 MISMATCH` | PyPI 的 `ninja==1.13.2` wheel 自报带 kitware 后缀；PATH 前置其实已经生效 | `steps.json` 里 Ninja 加 `match: prefix`（按段号比对，`1.13.3` 仍判红）。**CMake 保持 exact 4.3.1**：它来自我们自己的 pip pin，放成前缀就等于允许镜像自带的 cmake 混进来 |
| 所有红 job 的 annotation 都是 `SUMMARY … pass=0 fail=0 skip=0` | 步骤根本没跑到时，`--annotate` 没有 GATE 行可读，只能打全零 | annotation 步骤带 `env: JOB_STATUS: ${{ job.status }}`；`--annotate` 在「job 红且零 GATE 记录」时改打 `::error title=<job>::GATE ?=FAIL detail=job status=failure，没有任何 step 产生 GATE 记录（失败发生在装工具链/action 阶段）` + `NO-LOG 未跑到的 step：…`，SUMMARY 追加 `no-gate-records` |

`match: prefix` 的比对按 `.` 切段，不做裸字符串前缀（`3.1` 不会匹配 `3.12`）。试红记录
（本机 `_version_matches` 直调）：

```
OK actual='3.12.10' expected='3.12' match=prefix -> True
OK actual='3.13.1' expected='3.12' match=prefix -> False
OK actual='3.1'    expected='3.12' match=prefix -> False
OK actual='1.13.2.git.kitware.jobserver-pipe-1' expected='1.13.2' match=prefix -> True
OK actual='1.13.3' expected='1.13.2' match=prefix -> False
OK actual='4.3.1'  expected='4.3.1' match=exact  -> True
OK actual='4.3.2'  expected='4.3.1' match=exact  -> False
```

## 4.4 第三次复跑（`0a7a13a9`）：5 绿 3 红，剩下的都是真问题

绿：`checks`、`go`、`linux-media-transport`、`flutter-desktop`、`native-mingw`。趋势 3 → 2 → 5 绿。
三条红：

| job | 现象 | 根因 | 处置 |
|---|---|---|---|
| `native-msvc` | `31 - d3d_scale Failed`（其余 32 项过） | 用例在拿不到 D3D11 设备时**已经**以 77 退出，但 `native/win_media/CMakeLists.txt` 没登记 `SKIP_RETURN_CODE`，ctest 把 77 当失败。CI 的 windows runner 没有显卡 | 登记 `set_tests_properties(d3d_scale PROPERTIES SKIP_RETURN_CODE 77)`，并把跳过原因写成固定词 `SKIP reason=no-d3d11-adapter`。判定仍只用 `D3D11CreateDevice` 的真实返回值（硬件 + WARP 都失败才跳过），没有环境变量开关 |
| `flutter-build` | `Unable to generate build files`（配置阶段，2.3 s） | Flutter 用的是 **Visual Studio 自带的 cmake**（`visual_studio.dart` 的 `cmakePath`），不是 PATH 里的 pip cmake；它的报错只有一句，真正的 CMake 错误在更前面 | annotation 改为按关键字截取（`CMake Error` 等），把配置错误原文放进 annotation |
| `android-unit` | `BUILD FAILED in 4m`，23 个 task 执行 | 原因在 Gradle 的 `What went wrong:` 段里，而原来只打日志尾 8 行 | 同一处改动：`FAILURE:` / `What went wrong` 优先，取 6 行进 error |

同时 `msvc.ctest` 的 GATE 明细加了 `skipped=` 计数（`skip_regex: "\(Skipped\)"`）：
带跳过时行是 `100% passed failed=0/33 skipped=1`，不写的话「跳了几条」在 GATE 行上看不见。

skip 机制的试红（本机，临时 CMake 工程，两个都以 77 退出的用例）：

```
# 登记了 SKIP_RETURN_CODE 77 的那个
The following tests did not run:
	  1 - registered (Skipped)
The following tests FAILED:
	  2 - unregistered (Failed)
```

**Flutter 的 windows 构建不用 PATH 上的 cmake** 这一条值得记住：我们 pin 的 CMake 4.3.1 只影响
`build_win_media.sh`（`-G Ninja`），`flutter build windows` 走 VS 内的 cmake + `Visual Studio 17 2022`
生成器（`visual_studio.dart` 的 `cmakeGenerator` 把主版本 17 映射成这个名字，其它版本一律映射成 2019）。

## 4.5 第四次复跑（`93a230b8`）：6 绿 2 红

绿：`checks`、`go`、`linux-media-transport`、`flutter-desktop`、`android-unit`、`native-mingw`。剩两条：

| job | 现象 | 根因 | 处置 |
|---|---|---|---|
| `native-msvc` | `31 - d3d_scale Failed`，这次是 `scale frame=2 NotSupported` / `FAIL: 第一次 Scale 必须交出输出纹理` | runner 上**只有 WARP 软件适配器**：`D3D11CreateDevice` 成功（所以上一版只判设备是否建成是不够的），但 WARP 没有 VideoProcessor，缩放快路必然 `NotSupported` | 用例改成**按硬件适配器判**：枚举 `IDXGIFactory1::EnumAdapters1`，跳过 `DXGI_ADAPTER_FLAG_SOFTWARE` 与 `VendorId == 0x1414`（WARP / Basic Render Driver）；没有硬件适配器 → `SKIP reason=no-hardware-gpu adapter=…`。第一帧就 `NotSupported`（硬件在但驱动不给 VideoProcessor）→ `SKIP reason=no-video-processor`；**之后的帧再报 NotSupported 照常判红**，那是回归 |
| `flutter-build` | `CMake Error … Generator: Could not find any instance of Visual Studio` / 生成器退回 `Visual Studio 16 2019` | Flutter 的 VS 探测（vswhere + workload/组件要求）在这台 runner 上选中的安装主版本不是 17，生成器就退成 2019；镜像实际装的是 VS 2022 17.14 | 加探针步骤：把 `vswhere` 的全部安装（路径 + 版本）、按 `VC.Tools.x86.x64` / `VC.CMake.Project` 过滤后的安装、以及 `flutter doctor -v` 的 Visual Studio 段写进 `build/ci/logs/probe.flutter-vs.log`；`--annotate` 失败时把这些行发成 warning annotation。按结论再修（缺 workload / 换镜像 / 让 flutter 在 pwsh 下跑） |

同轮的两处基础设施改动：

- `msvc.ctest` 加 `-V`：ctest 默认只转发**失败**用例的输出，跳过用例自己打的 `SKIP reason=…` 会被丢掉。
  实测 33 条套件全量 `-V` 是 1647 行 / 128 KB，可以接受。
- `steps.json` 的 `detail.reason_regex`：把日志里的 `SKIP reason=(?P<reason>…)` 搬进 GATE 行。
  现在跳过时的 GATE 行是
  `GATE msvc-ctest=PASS detail=100% passed failed=0/33 skipped=1 reason=no-hardware-gpu adapter=… vendor=0x1414 software=1`
  —— 「跳过了」和「因为这台机器没有 X 而跳过」在页面上不再长得一样。

**适配器选择放在 `tests/support/d3d11_device.hpp`**，没有留在 `native/win_media/tests/`：win_media 是平台层
（`rules.toml` 的 `[boundary].platform_loc_budget` 给 `native/win_media` 单独登记预算，未登记的目录仍用
`platform_max_loc = 15100` —— 2026-12-11 之前它是全局一个数，当时 `win_media` 已贴着 15099/15100），而这段是夹具不是产品逻辑，与同目录的
`check.hpp` 同一定位。挪完之后 `win_media` 是 **15099** 行，比改动前还少一行，**阈值与断言一条没动**。

本机实测（有 NVIDIA 4050 + AMD 780M + WARP 三块「适配器」的机器）：

```
adapter index=0 vendor=0x10de software=0 name=NVIDIA GeForce RTX 4050 Laptop GPU
adapter index=1 vendor=0x1002 software=0 name=AMD Radeon(TM) 780M
adapter index=2 vendor=0x1414 software=1 name=Microsoft Basic Render Driver
adapter NVIDIA GeForce RTX 4050 Laptop GPU vendor=0x10de software=0
scale frame=2 Ok out=1080x1072 refcount=2
```

**跳过分支本机跑不出来**（这台机器有硬件 GPU）：`no-hardware-gpu` / `no-video-processor` 两条只在
runner 上才会走到，本轮只保证「枚举 + 选硬件 + 正常路径」在本机实测通过，跳过分支等第五轮日志确认。
`SKIP_RETURN_CODE` 的登记机制已用临时 CMake 工程试红过（§4.4）。

## 4.6 第五轮（`6aad9166`）：7 绿 1 红，剩下的是 Flutter 与 VS 2026 的生成器映射

绿：`checks`、`go`、`linux-media-transport`、`flutter-desktop`、`android-unit`、`native-mingw`、`native-msvc`
（`d3d_scale` 的适配器判据生效）。只剩 `flutter-build`，探针给出了定论：

```
installs（含 VC.Tools.x86.x64）: 18.12.12412.261
Flutter: could not find any instance of Visual Studio. Generator: Visual Studio 16 2019
```

runner 上是 VS 2026（18.x），而 Flutter 3.29.3 的 `cmakeGenerator` 只把主版本 17 映射成
`Visual Studio 17 2022`、其它一律映射成 `Visual Studio 16 2019` —— 那台机器上没有 2019，配置必然失败。
**这不是我们代码的问题，也不改 Flutter 的映射**：两个 flutter job 改钉 `windows-2022`（镜像里是 VS 2022 17.14），
并加一条断言把「我们真正依赖的东西」钉住：`vswhere -latest -requires VC.Tools.x86.x64 -property
installationVersion` 的大版本必须是 17，否则 `::error::runner 的 VS 大版本是 …` 直接红。

为什么钉镜像而不是升级 Flutter：升级 Flutter 会动 Dart 版本（当前 pin 3.29.3 / Dart 3.7.2），
而本机唯一的 Flutter 也是 3.29.3，换了之后「本机能验的 = CI 跑的」这条就断了。等需要升 Dart 时再一起升。

## 4.7 第六轮（`cdee7a45`）：7 绿 1 红，两个镜像约束打架

VS 断言生效（`vswhere` 在 windows-2022 上读到 17.14.37906.3），`flutter-build` 的红点因此往前移到
`msvc.build`：

```
ERROR: Windows SDK wdf 缺少 winrt/ 头目录（WGC 的 ABI 头就在这里）   # exit=1, 0.4s
```

同一个 `msvc.build` 在 `windows-2025`（`native-msvc` job）上是绿的。于是两个约束撞在一起：

| 约束 | 原因 |
|---|---|
| `flutter build windows` 只能在 **windows-2022** | Flutter 3.29.3 的生成器映射只认 VS 17，windows-2025 已是 VS 18 |
| `build_win_media.sh` 只能在 **windows-2025** | windows-2022 镜像的 Windows SDK 没有 WGC 需要的 `wdf/winrt` 头 |

解法是**拆开，不将就**：

- `native-msvc`（windows-2025）构建后把运行时依赖 `build/win_media/{nycdesk_host.exe, nycdesk_client.exe,
  nycdesk_ffi.dll}` 上传成 artifact `win_media-msvc`（`if-no-files-found: error`）；
- `flutter-build`（windows-2022）加 `needs: native-msvc`，第一步 `download-artifact` 落到
  `build/win_media`，**自己不再跑 `msvc.build`**；pip 的 cmake/ninja 与该 job 里「让 pip 先于镜像」
  的两步一并删掉（它们本来就只为 `build_win_media.sh` 存在），工具链断言改成 `python,flutter`；
- `steps.json` 里 `flutter-build` 的步骤变成 `flutter.pub` + `flutter.build`；
- `--verify-workflow` 新增断言：**`msvc.build` 只允许出现在 `native-msvc`**。试红：把它加回
  `flutter-build` → `WORKFLOW-MISMATCH msvc.build 只允许出现在 native-msvc（现在：['flutter-build', 'native-msvc']）` rc=1。

`copy_runtime_deps.cmake` 只认这三个文件（宿主 exe 是必需的，缺了直接 `FATAL_ERROR`；client 与 ffi dll
是可选拷贝），所以 artifact 就是这三个。本机按「只有这三个文件的 `build/win_media`」重跑
`flutter.pub` + `flutter.build` 验证过这条交接契约。

## 4.8 第七轮（`efd0f3e3`）：6 绿 2 红，两条都是代码级真问题

| job | 现象 | 根因 | 处置 |
|---|---|---|---|
| `flutter-build` | `ime_bridge.cpp(82,38): warning C4566 … (1252)` → `error C2220` | 源文件是 **UTF-8 带 BOM**，MSVC 因此按 UTF-8 解码源码；但窄字面量按**执行字符集**（= 系统 ANSI 代码页）编码。本机 CP936 能表示中文所以无告警，en-US 的 runner 是 CP1252 → 无法表示 → C4566，配 `/WX` 直接 C2220 | `apps/desktop_ui/windows/CMakeLists.txt` 的 `APPLY_STANDARD_SETTINGS` 加 `/utf-8`（= 源码与执行字符集都用 UTF-8），与 `native/win_media/CMakeLists.txt:59-61` 同一套口径 |
| `android-unit` | `HostSessionTest > 采集端报错会结束会话但保持监听…` 在 `closeReason.contains("屏幕录制被系统撤销")` 失败 | 采集端报错时先记 `sessionFailure` 再关 socket，而读循环看到的是 `EOFException` 还是 `SocketException` 取决于时序：走 `EOFException` 分支时会把 `sessionFailure` **覆盖**成"对端关闭了会话通道"。2 核的 runner 上走到了这条分支，28 核的本机走不到 | 新增 `noteSessionFailure()`：**只记第一条原因**（起因赢过后果），读循环的 EOF 分支与发送线程的失败分支都改用它 |

两处的验证方式不同，如实记录：

- `/utf-8`：本机无法复现 C4566（系统 CP936），且本机 MSVC 拒绝 `/execution-charset:1252`（`error C3435: 不支持字符集 1252`），
  所以**证据是两头**：CI 的红（C4566 → C2220）+ 改完后生成的 `apps/desktop_ui/build/windows/x64/runner/nycdesk_desktop_ui.vcxproj`
  里 `/utf-8` 确实出现在各配置的 `AdditionalOptions` 上 + 本机 `flutter.build` 全绿。
- `HostSession` 的竞态：本机改前 3/3 绿、改后 3/3 绿——**本机复现不出来**，所以不能声称「试红过」。
  依据是分支穷举：读循环只有 EOF 与异常两条出口，修复后两条都以 `sessionFailure`（采集端那一句）为准，
  真正的仲裁是 CI 那台 2 核机器。

## 5. 历史上「必然跑不起来」的步骤与处置

| 旧 job | 结论 | 证据 / 处置 |
|---|---|---|
| `native-linux`（gcc/clang） | **不能删的命令本来就跑不了**：顶层 `native/` 工程是 MinGW 口径，`native/CMakeLists.txt:260` 无条件编 `win_media/socket_win.cpp`（需要 `winsock2.h`），Linux 上直接 fatal error | WSL 22.04 实测：`socket_win.cpp:17:10: fatal error: winsock2.h`。已从 ci.yml 移除；Linux 覆盖由 `linux-media-transport` 承担 |
| `native-linux-media-capture`（Docker + Xvfb） | 需要 Docker 镜像、X11/libva 头与虚拟屏；本机无 Docker，无法保证「CI 红 = 本地红」 | 移出 ci.yml；入口仍是 `bash native/linux_media/container/run-ci.sh`（`NYCDESK_LINUX_CAPTURE=ON`），本地有 Docker 时手工跑 |
| Windows runner 上的 `local_input` | 旧注释说靠 SKIP_RETURN_CODE 77 跳过；实际 2026-11-30 起用例只走假后端，**正常 Passed** | 无需 SKIP；run 在 `msvc-ctest` 里 |
| Android 单测 | 旧命令没有 `--rerun-tasks`，缓存命中会「构建成功但一条用例没跑」 | 已加 `--rerun-tasks`（CREW 2026-11-30 实测） |
| Go | 旧命令没有 `-race` | 已改为 `go test ./... -race -count=1` |
| Flutter | 旧命令默认并行，负载高时会假红 | 已改为 `flutter test -j 1`（CREW 2026-12-01） |
| `runall.py` | 每个门禁被跑了两遍（`489136fa` 的编辑把循环复制了一份），CI 时间翻倍 | 已删除重复循环，`--gate-lines` 只多一行输出，不改判据 |

`tools/ci/docs_drift.py`（文档漂移，当前 0 drift）是**第 12 道门禁**（NYCD-382 接入）：它只读、无第三方依赖，
检查文档里的相对路径（含图片链接）、`schema_rev`、当前版本/versionCode、`file:line`、配对常量与未解决冲突标记。
接口与其余门禁对齐：`--root`、`--json`（带 `status: pass|fail`）、`--selftest --json`（9 条夹具，含图片链接必红输入与
干净/归档两条反向检查），由 `runall.py` 的 `GATES` 统一调度；文档改坏时与代码门禁一样会红。

## 6. 远端启用前置（历史 `BLOCKED-EXTERNAL`）

Actions 在本仓库从没真正跑过。若推送后 Actions 页显示 `Actions are disabled` 或没有触发记录，
按顺序检查（只有仓库管理员/账户所有人能做）：

1. 仓库 **Settings → Actions → General → Actions permissions**：选
   “Allow all actions and reusable workflows”（或至少 “Allow enterprise/owner/select actions” 且包含本文件用到的 action），Save。
2. 账户 **Settings → Billing and plans → Plans and usage**：私有仓库的 Actions 按分钟计费；
   免费额度用完或未绑支付方式时，workflow 会**静默不执行**（不报错，只在 Billing 里看得到）。
3. 仓库 **Settings → Actions → General → Workflow permissions**：选 “Read repository contents and packages permissions”
   （本 workflow 只声明 `contents: read`），并确认 fork PR 的策略允许运行。

启用后推送任意分支即触发（`on: push` 不限分支），不需要先开 PR。

## 7. 远端首次真跑时看什么

- 每个 job 的第一段日志应出现 `TOOL … expected=… OK`；出现 `MISMATCH` 说明镜像或 action 漂移。
- `checks` job 里 `runall` 的 GATE 行应为 `12/12 gates PASS`，`selftest` 为 `82/82 detected OK`。
- `native-msvc` 的 `msvc-build` 明细应为 `warnings=0 (/W4 /WX)`；`msvc-ctest` 的 `failed=0/38`
  （`session_control_win` / `d3d_scale` 按环境可能记 Skipped，总数可能略少）。
- `android-unit` 明细应为 `tests=… failed=0 skipped=3`；`flutter-test` 的日志 summary 应为 `1164 tests passed, 4 skipped`。
- 任一 `FAIL`：先看该 job 的 **annotation**（§4.2，`::error title=<job>::GATE …` + 关键字段落 +
  `LOG` 路径），需要全文时用 artifact `logs-<job>`；命令可在本机用 `bash tools/ci/ci_local.sh --job <job>` 复现。

## 8. 本机不可验证的清单

- Actions 服务本身：调度、计费/权限、runner 镜像差异（见 §6）。
- `windows-2025` / `windows-2022` 上的 MSVC/Windows SDK 具体版本；`msys2` UCRT64 包版本。
- `windows-2022` 上的 VS 大版本：靠 job 里的 vswhere 断言钉住（必须是 17），不是靠文档。
- JDK 17.0.12（Microsoft Build of OpenJDK）的下载与 Gradle 在该 JDK 上的行为（本机是 JBR 21；jvmTarget 都是 17）。
- Ubuntu 24.04 的 gcc/CMake（本机 Linux 步骤走 WSL 22.04：gcc 11.4、cmake 3.22）。
- git-cliff 的下载（本机到 github.com 不通 → 本机显式 SKIP；CI 侧需要看首次运行日志）。
- Windows 本机跑 `go.test` 时，`TestServerBindsAlternatePort` 会随机撞上 Windows 的 UDP 排除端口段
  （`netsh interface ipv4 show excludedportrange protocol=udp`），报
  `bind: An attempt was made to access a socket in a way forbidden by its access permissions`。
  2026-12-10 实测：首次 `127.0.0.1:49669` 红，同一包的 `go test ./internal/stun -race` 重跑即绿。
  这是本机 OS 端口策略，不是代码回归；远端 ubuntu 没有这个排除段。

## 9. 定向验证（`verify.py`）：为什么、什么时候用哪一档

`ci_local.sh` 与远端 CI 都是**全量**：19 个步骤，本机实测 987 秒。它的价值在于「CI 红必须能在本机
用同一条命令复现」，不在于「每次改一行都跑一遍全部」。改一个 Dart 文件也会连带跑 Android 1406 例、
MinGW 88 例、Go race、101 秒的门禁编码矩阵——这些与那一行代码无关。

`tools/ci/verify.py` 用**内容**决定跑不跑，而不是靠人记清单：

```bash
python tools/ci/verify.py --affected main      # 迭代期：只跑改动涉及的车道/步骤，允许复用
python tools/ci/verify.py --full               # 收尾 / 交给 Captain 合并前：全部车道全部步骤，不复用
python tools/ci/verify.py --affected main --explain   # 每条车道为何入选、摘要、缺失产物
python tools/ci/verify.py --only flutter       # 单条车道（定向红/绿，同样是局部结果）
python tools/ci/verify.py --status             # 共享缓存里有什么
```

- **车道** = `steps.json` 的 job（`gates`/`go`/`android`/`flutter`/`flutter-build`/`native-mingw`/
  `native-msvc`/`linux-media`），**命令仍只写在 `steps.json`**：`verify.py` 通过
  `ci_step.py --step <id>` 执行，不复制一份命令行。
- **输入集合**写在 `tools/ci/affected.json`：车道级 `inputs` 决定车道要不要跑，步骤级 `inputs`
  决定车道里哪些步骤要跑（改一个 Dart 文件时 `gates` 只跑 `runall`，不跑 101 秒的 `encoding`——
  后者的输入是门禁脚本自己）。`gates` 的输入是整棵树：dup/metrics/boundary/contract 本来就是
  全树函数，任何改动都可能改它们的数，它是每轮必跑的兜底网。
- **摘要** = 输入下每个文件的 sha256 + 步骤命令 + `verify.py`/`affected.json`/`steps.json` 自身
  的 sha256 + 工具链版本（`go version`、`flutter --version`、`cmake --version`）。摘要相同、上次
  PASS、产物还在 → `LANE <车道>=REUSED`，不重跑。`--full` 不复用：收尾那一轮要的就是
  「这些命令现在真的跑过一遍」这个事实。
- **失败不进缓存**：红的结论永远重跑，免得一次 flake 被当成「这台机器上就是红的」。
- **受影响输入必须覆盖步骤真正读到的全部文件**，包括它调用的脚本与下载器：命令写在 `steps.json`、
  输入写在 `affected.json`，两处分开就一定会漏（2026-12-11 review 实测：`lint-kotlin` 从
  `tools/ci/fetch_pinned.sh` 下载 jar，输入却只列了 `apps/android/`、`tools/lint/`、`.editorconfig`，
  于是改了下载器后本地 `verify.py` 复用陈旧的 lint 结果、报假绿；`native-mingw` 漏 `pin_mingw_gcc.sh`
  是同一类，历史遗留）。**新增下载器或被步骤调用的脚本时，同一个提交里改 `affected.json`。**
- 共享缓存目录默认 `D:/CapyData/cache/nycdesk-verify`（`NYCDESK_VERIFY_CACHE` 覆盖）。同一台机器
  上第二条线程只要工作树内容一致就直接命中——这是「跨线程重复跑」的解药。
- **口径**：`--affected` / `--only` 的绿**不构成全绿证据**（末行固定声明，与 `runall.py --only`
  的 `PARTIAL:` 同一条约定）。交给 Captain 合并前跑 `--full`；远端 CI 仍是唯一放行依据。
- 跑完全量时 `verify.py` 会按 `affected.json` 的 `needs` 排序：`flutter-build` 排在 `native-msvc`
  之后。`ci_local.sh` 按 `steps.json` 的 job 顺序跑，干净树里 `flutter.build` 会因
  `copy_runtime_deps.cmake` 找不到宿主 exe 而 FAIL——那是本地缺 `needs: native-msvc` 这层
  artifact 传递，不是构建坏了。

**已知未消掉的重复（2026-12-10 实测）**：`native/CMakeLists.txt:407` 的
`all_suites` 把 88 个用例在同一次 ctest 里再跑一遍（MinGW ctest 156.6 秒里 51.5 秒是这一遍）。
它守的是「有用例没登记进 `NYCDESK_TEST_SUITES`」——换成 `nycdesk_tests --list` 的前缀覆盖断言即可
在不跑第二遍的前提下守住同一件事，尚未实施。

### 9.1 lint 车道：本地必须看得见 CI 的 lint 红（2026-12-10 PR #1）

`.github/workflows/lint.yml` 的两个 job（`lint-python` = ruff 0.17.6、`lint-kotlin` = detekt + ktlint）
不是 `ci.yml` 的 job，所以 `steps.json` 里没有它们；结果就是「本地 7/8 车道 + 12/12 门全绿 → 推上去
ruff 红」对本地完全不可见（PR colinqd/NYCDesk#1 的实际经历）。

现在 `affected.json` 里它们各是一条**带 argv 的车道**（CI 与本地同一条命令，口径由 `ruff.toml` 锁定）：

- `tools/ci/**`、`tools/test/**`、`tools/lint/**`、`ruff.toml` 变动 → `lint-python` 一定跑（0.1 秒）。
- `apps/android/**`、`tools/lint/**`、`.editorconfig` 变动 → `lint-kotlin`。本机没有 detekt/ktlint jar
  （脚本按 sha256 从 maven 下载）时**显式 SKIP** 并写明原因；远端 `lint-kotlin` job 照跑。
  下载报 `curl: (23)` 不是磁盘问题：本仓库的开发 shell 设了 `MSYS_NO_PATHCONV=1` 与
  `MSYS2_ARG_CONV_EXCL=*`，脚本 `curl -o "$jar"` 拿到的是 `/c/Users/...`，原生 curl 会写到
  `C:/c/Users/...` 而失败。用原生路径即可绕过（2026-12-11 实测）：
  `NYCDESK_LINT_CACHE="C:/Users/<name>/.cache/nycdesk-lint" bash tools/lint/run_kotlin_lint.sh`。
  根治是在脚本那行 `-o` 上加一层 `native_path_w`（脚本归 COL-237，本轮未改 pin）。
- `verify.py --status` 末尾有一张 **CI-JOB 覆盖表**：每个远端 job 对应哪条本地车道，没有车道的会写
  「无本地车道 —— 这类红本地看不见」。当前 10/10（`ci.yml` 8 + `lint.yml` 2）。
- `verify.py --plan` 只打印会跑哪些车道/步骤，不执行。

**上面那条 `curl: (23)` 已在 COL-261 根治**：下载统一走 `tools/ci/fetch_pinned.sh`，
输出路径进 curl 前一律过 `cygpath -w`，本机与 CI 同一条命令即可。

### 9.2 detekt 基线棘轮：只许下降，不许发胖（2026-12-18，复审 R-19）

`apps/android/detekt-baseline.xml` 冻结的是历史告警（当时 283 条）。原来的门禁只有一个常量
`BASELINE_MAX=283`：它能挡住「加一条」，但挡不住「283 永远停在这里」—— 删掉一条之后，
下一个人可以原样再加回来，而门禁看不见，因为它只比较总数与上限。

现在条数记在 `tools/lint/detekt-baseline-ratchet.txt`（最后一行就是数），`run_kotlin_lint.sh`
按三条判定：

| 当前条数 vs 棘轮 | 结果 | 谁要做什么 |
|---|---|---|
| 相等 | 绿 | — |
| 更大 | 红（exit 1） | 把新告警修掉；确需豁免要评审裁决并同时上调棘轮文件 |
| 更小 | 红（exit 1） | 同一批里把棘轮文件改成新数字（下降必须落地，否则下一个人能加回来） |

棘轮文件或 baseline 本身缺失、棘轮里读不出数字 → `::error::LINT-INFRA`、exit 2：这是配置故障，
不是代码问题（与 §10 的三档退出码同一口径）。基线缺失必须单独判：`grep -c` 对不存在的文件返回 0，
不先判存在就会被读成「比棘轮少 → 请把棘轮下调」，把「文件没了」诊断成「该改数字」。

**自测**：`bash tools/lint/run_kotlin_lint.sh --selftest` 不下载 jar、不扫代码，用临时夹具跑 6 个用例：
持平 → 0；基线加一条 → 1；基线少一条但棘轮未下调 → 1；棘轮文件坏 → 2；棘轮文件缺失 → 2；
baseline 本身缺失 → 2。
CI 里它是 detekt 之前的独立一步 —— **先证明「坏输入会红」，再看真门禁的绿**。
本批只装棘轮，条数仍是 283；按复审 R-19 的节奏，之后每批顺手删 10 条
（先删 `MainActivity` 里搬函数就会消失的 `LongMethod` / `ComplexCondition`），棘轮值随之下调。

## 10. 外部依赖 ↔ 缓存策略（COL-261，2026-12-11）

起因：`lint-kotlin` 在 job 149716070167 红在 `curl: (22) … 429` —— Maven Central 限流，
四个 `--retry` 重试全部打在同一秒的限流窗口里。**工具拿不到被当成代码红**，这是这一类故障的共性：
日志第一屏只有 `curl` 的字样，读的人会先去怀疑被检对象。

两条规矩：

1. **取不到 ≠ 不合格。** 所有下载都走 `tools/ci/fetch_pinned.sh`（退避 2s/8s/30s、429/5xx 才重试、
   404 立刻停、sha256 必校验），它用**退出码 3** 表示基础设施故障。调用方据此打
   `::error::LINT-INFRA …` / `::error::TOOLCHAIN-INFRA …` 并以退出码 2 结束；
   检出问题仍然是退出码 1。三档退出码写进各自脚本头部。
2. **能缓存就不该每次下。** key 由**脚本按 pin 的 sha256 / 版本算**（`--print-cache-key`），
   yml 里不重复写版本号 —— 两处各写一份迟早不一致，而不一致的缓存会命中错的工具。

| 依赖 | 谁取 | pin 方式 | 缓存 | 429/5xx 会怎样 |
|---|---|---|---|---|
| detekt 1.23.8 / ktlint 1.4.1 jar | `tools/lint/run_kotlin_lint.sh` | 版本 + sha256 写死在脚本里 | `actions/cache` → `~/.cache/nycdesk-lint`，key = `kotlin-lint-detekt-<sha>-ktlint-<sha>` | 退避重试 4 次；仍失败 → `::error::LINT-INFRA`，exit 2 |
| git-cliff 2.14.2 | `tools/ci/changelog_gate.sh` | 版本 + 平台各自的 sha256 | `actions/cache` → `build/ci/tools`，key = `ci-tools-git-cliff-2.14.2-<os>` | 退避重试后仍是 `GATE changelog=SKIP reason=no-git-cliff`（保持既不假绿也不假红的原设计） |
| MSYS2 GCC 家族 6 包 | `tools/ci/pin_mingw_gcc.sh` | 整族 16.2.0-7 / binutils 2.47-5，逐包 sha256 + 字节数 | `actions/cache` → `build/ci/mingw-cache`，key = `mingw-gcc-16.2.0-7-binutils-2.47-5-<os>` | 退避重试；仍失败 → `::error::TOOLCHAIN-INFRA`，exit 2（装不齐就不装，不做半个事务） |
| Flutter 3.29.3 SDK（两个 job） | `ci.yml` 里直接用 `fetch_pinned.sh` | 版本 + sha256 写死 | `actions/cache` → `build/ci/tools/flutter`，key = `flutter-3.29.3-<os>` | 退避重试；仍失败 → `::error::TOOLCHAIN-INFRA`，exit 2 |
| cmake 4.3.1 / ninja 1.13.2 wheel | `python -m pip install`（msvc / linux-media） | 版本号写在命令行 | `actions/cache` → `~/.cache/pip`、`~/AppData/Local/pip/Cache`，key 含两个版本 | pip 自身报错即红（PyPI 限流极少见）；命中缓存后不联网 |
| ruff 0.17.6 wheel | `lint.yml` 的 `lint-python` | 版本号 | 同上，key = `pip-ruff-0.17.6-<os>` | 同上 |
| Go 1.26.3 + 模块 | `actions/setup-go` | `go-version` + `go.sum` | 内建（`cache: true`） | setup-go 自己重试 |
| JDK Microsoft 17 | `actions/setup-java`（`distribution: microsoft`） | `java-version` | 内建 toolchain 缓存 | setup-java 自身报错即红 |
| Android SDK 组件 | `sdkmanager --install`（pin 版本） | 包名 + 修订号 | Gradle caches 已缓存；SDK 本身靠镜像 | 红在装 SDK 那一步（镜像问题） |
| Ubuntu 包（`build-essential`） | `apt-get install` | 镜像自带版本 | 不缓存（镜像已含） | 红在 apt 那一步 |

**为什么缓存 key 不写 `restore-keys`**：部分命中会还原出「版本不对的 jar/包」，脚本虽然会按 sha256
把它丢掉重下，但那一次运行的意图就是「命中即可用」；与其半命中再重下，不如干脆不命中。
`gradle` / `pub` / `go` 那几个缓存保留 `restore-keys`，因为它们的内容是内容寻址的依赖包，半命中仍然正确。

**仍然没有缓存的两类**：`build/` 的编译产物（Ninja mtime 与 ephemeral 符号链接，见 §4）、
`apt-get`（镜像已含，自己缓存不划算）。

排查入口：任何 `*-INFRA` 注解 → 重跑 job（不是改代码）；连续 INFRA → 看这一节对应的那一行，
把那一步的日志整段贴出来，再决定是换镜像地址还是改 pin。

## 11. CodeQL 安全扫描（COL-270，2026-12-12）

### 11.1 为什么加，以及它不参与合并判据

Capy 自动评审因组织额度不可用之后，安全类缺陷没有别的自动信号；仓库是 public，
**CodeQL / Code scanning 对公共仓库免费**，于是补一类扫描。

**它不参与合并判据。** 合并仍只认 `ci.yml` 的 8 个 required check（§2 的表，branch protection 里那份清单不变）。
CodeQL 是独立 workflow `.github/workflows/codeql.yml`：红了不拦合并，**绿了也不等于安全** ——
它只覆盖三种语言（下面那张表），而且 build-mode 决定了它的视野有缺口。
把它当「待办清单」读，不要当「合格证」读。

它单开一个 workflow 而不是塞进 `ci.yml`，有两个具体原因：
① 合并判据不动；② 它需要 `security-events: write`，而 `ci.yml` 只需要 `contents: read` ——
权限按 job 给，不把写安全事件的权限带进编译/测试那些 job。

### 11.2 语言、build-mode 与覆盖缺口

| 语言 | 覆盖范围（文件数是 2026-12-12 `git ls-files` 的数） | build-mode | 为什么是这个 mode |
|---|---|---|---|
| `c-cpp` | `native/`，564 个 `.c/.h/.cpp/.hpp`（约 99k 行） | `none` | C/C++ 的 `none` 是 public preview，靠源文件后缀推断编译单元。本仓有 `native/CMakePresets.json` 与 Windows/Linux 两套后端，autobuild 在根目录找不到它认得的构建入口；manual 则要把 win_media 的 MSVC 工具链搬进 job，15 分钟装不下 |
| `go` | `server/signaling`，142 个 `.go` | `autobuild` | `none` **不支持 Go**（codeql-action README：`none` is not yet supported by Swift, Go, or Kotlin）。Go 的 autobuild 就是 `go build ./...`，先 `actions/setup-go@v5` 钉成与 `ci.yml` 同一个 1.26.3 |
| `python` | `tools/ci`、`protocol/codegen`，59 个 `.py` | `none` | 解释型语言只支持 `none` |
| `java-kotlin` | **未覆盖**（388 个 `.kt`） | — | 见下 |
| `dart` | **未覆盖**（171 个 `.dart`） | — | CodeQL 不支持 Dart，没有「build-mode 选对就能扫」这回事 |

**Kotlin 没有被 CodeQL 覆盖**（这是如实口径，不是待办清单里漏掉的一行）。两条路都试过：

- `java-kotlin` + `build-mode: none`：`none` 对 Kotlin **不做分析**
  （`none` is not yet supported by Swift, Go, or Kotlin；build-options 文档：`Kotlin analysis requires a build`）。
  全仓 `.java` 只有 2 个（`tools/hil/android_probe` 的探针脚手架），所以这条路只会产出一个
  「扫了 0 个 `.kt` 却显示成功」的 check —— **假验收比没有验收更糟**，不做。
- `java-kotlin` + `autobuild`：2026-12-12 用 `workflow_dispatch` 实跑，
  `codeql database trace-command … autobuild.sh` 直接 configuration error（Exit status 1）：
  本仓是 Flutter + Android Gradle 复合工程，根目录没有 CodeQL 认得的构建入口。
  改 manual 要把 Android SDK、Gradle cache 与 `assembleDebug` 全搬进 job，那不是「≤15 分钟」而是 30 分钟以上。

所以 Android 侧的安全信号目前只有 `lint.yml` 的 detekt/ktlint 与人工评审。
**谁要补 Kotlin，先解决「15 分钟以内真的编译一次 Android 工程」，别用 `none` 凑一条绿。**

### 11.3 时长预算：PR 上 ≤15 分钟

`analyze` job 的 `timeout-minutes: 15` **就是**预算上限：宁可被掐断成「超预算」这种明确信号，
也不许它悄悄跑到 GitHub 的 6 小时默认值。超了砍语言（先 `python`、再 `c-cpp` 收窄路径），**不降频率** ——
安全信号的价值在「每次 PR 都看」，不在「偶尔看一次」。

实测（2026-12-11 PR #21，run 48742718139，首次运行，含工具链冷启动）：

| job | 墙钟 |
|---|---|
| `analyze (python)` | 48 s |
| `analyze (go)` | 79 s |
| `analyze (c-cpp)` | 334 s |
| **整条 workflow** | **6 分 35 秒**（08:12:07 → 08:18:42 UTC） |

第二次起更快（2026-12-12 run 48936135626：python 45 s、go 69 s、c-cpp 70 s），
所以余量在 8 分钟以上。**改语言集或加查询集之后要重新测**，别拿这张表当永久结论。

`pull_request` 只对 `main`，`paths-ignore` 掉 `**/*.md`、`docs/**`、`DOC/**`：
纯文档改动跑一遍是白烧 runner 分钟，CodeQL 也扫不出 markdown 里的问题。

### 11.4 告警怎么读（没有 `security-events` 读权限也能读）

正常读法是仓库 Security → Code scanning alerts。**但那个页面要 `security-events: read` 权限**，
而本项目实际可用的凭据只有 Actions: Read + Checks: Read。2026-12-12 实测，四条路全部堵死：

| 通路 | 结果 |
|---|---|
| `api.github.com/repos/colinqd/NYCDesk/code-scanning/alerts` | **401** |
| `…/code-scanning/analyses` | **401** |
| artifact 下载（SARIF 在 `codeql-sarif-<lang>` 里，保留 14 天） | **401**（下载要 Actions 读凭据） |
| job 日志 | 要 admin |

所以在 `analyze` 之后接了一步 **`tools/ci/codeql_annotate.py`**：把 SARIF 转成 **check-run 注解**
（公共仓库匿名可读，与 `ci_step.py --annotate` 是同一条思路）。它**不是门禁**，永远 exit 0，
不改任何 CI 结论 —— 它的存在只是为了「让没有权限的人也能看见发现了什么」。

注解按读法分四类，打开 job 的 Annotations 就是：

| 注解 | 回答什么 |
|---|---|
| `CodeQL 扫描面（…）` | **分析了几个文件、几条告警、命中几条规则**。这是「0 告警」能不能当结论的前提 |
| `CodeQL 规则分布（…）` | 每条规则几条 + 分诊档位 `高=n 中=n 低=n`。**档位是分诊提示，不是判定**（高 = `security-severity ≥ 7.0` 或规则标 `error`） |
| `CodeQL 抓取诊断 N 条` | 有它说明数据库可能不完整，**这一轮的「0 告警」不作数**，先修抓取再看结论 |
| `file:line` 明细 | 最高优先的几条具体位置；全量在 job summary 的表里 |

明细注解的级别在 `security-severity ≥ 9.0` 时发 `error`，7~9 发 `warning`；缺 `security-severity` 时若结果自带
`level=error` 也发 `error`（否则高优先级结果会被降成 warning）。`file=` 属性与 `title=` 一样做属性转义（逗号/冒号/%/换行）。
本仓首跑 7 条**全是误报**，若按「高」就发 error，PR 上会挂一片红注解，反而训练人「注解都是假的」。这条 workflow 不进合并判据，
红注解只该用来把人拉到真正的一条两上。

补这一步时踩到的两个坑（写在这里免得下一个人再踩）：

1. `analyze` 的 `output:` 落地的是**目录**（`results-go.sarif/` 里面才是真 SARIF），按文件读会
   `[Errno 21] Is a directory`；脚本两种形态都接受。
2. 本仓的 SARIF 里 `tool.driver.rules` 是**空的**：规则按查询包分组放在 `tool.extensions[].rules`。
   只读 driver 会丢掉全部 severity 元数据，注解就会把每一条都标成「低」（`go/zipslip` 也一样），
   整齐地骗人。所以分诊要三级回退：`security-severity` → `problem.severity` → **结果 level**。
   自测里 `extensions 里的规则` 与 `level 回退 高` 两条就是盯它的 —— 拆掉任一读取，`--selftest`
   立刻掉 4 条（负对照跑过；当前自测 19/19）。

**首个样本（2026-12-12，run `48936135626`，即本机制上线前用同一脚本手跑的那一轮）：**
`c-cpp` 1164 文件 / **0 条**，`go` 1175 文件 / **6 条**，`python` 1168 文件 / **1 条** ——
**7 条全是误报，真漏洞 0、历史存量 0**：

- `go/allocation-size-overflow`（sev 8.1）×5：`server/signaling/internal/upgrademanifest/manifest.go:473`、
  `server/signaling/internal/pinmanifest/manifest.go:89`、
  `server/signaling/internal/secure/devcert/devcert.go:93`（×2）、
  `server/signaling/cmd/protocol-interop/main.go:168`
- `go/zipslip`（sev 7.5）×1：`server/signaling/internal/upgradeapply/apply.go:543`
- `py/clear-text-logging-sensitive-data`（sev 7.5）×1：`tools/ci/runall.py:375`

逐条依据在 §11.5。这 7 条同时是「注解长什么样、拿到之后怎么判」的第一个例子：
**先看扫描面（有没有真的扫到），再看抓取诊断（数据库全不全），最后才看规则条目。**

### 11.5 首跑告警分类（2026-12-12，run 48936135626）

扫描面：`c-cpp` 1164 个文件 / **0 条**；`go` 1175 个文件 / **6 条**；`python` 1168 个文件 / **1 条**。
**真漏洞 0 条，误报 7 条，历史存量 0 条。**

| 位置 | 规则 | 判定 | 依据 |
|---|---|---|---|
| `server/signaling/internal/upgradeapply/apply.go:543` | `go/zipslip` | 误报 | 归档字节在上游已被签名清单锁定（`server/signaling/internal/upgradeapply/apply.go:225` 先比 size 再比 sha256），解包内 `server/signaling/internal/upgradeapply/apply.go:550` 已 `path.Clean` 并拒绝 `..`/绝对路径，落盘用的是 `clean` 而不是 `header.Name` |
| `server/signaling/internal/upgrademanifest/manifest.go:473` | `go/allocation-size-overflow` | 误报 | 容量是两个 `len()` 之和，与输入同阶，64 位下没有溢出路径；没有攻击者可控的乘数 |
| `server/signaling/internal/pinmanifest/manifest.go:89` | 同上 | 误报 | 同一条模式：签名范围的 canonical JSON 长度 |
| `server/signaling/internal/secure/devcert/devcert.go:93`（×2） | 同上 | 误报 | 两个 PEM 是本进程刚生成的（`newLeaf` / `encodeECKey`），长度不受对端控制 |
| `server/signaling/cmd/protocol-interop/main.go:168` | 同上 | 误报 | 互操作 CLI 工具，body 来自本仓 fixture，不属交付路径 |
| `tools/ci/runall.py:375` | `py/clear-text-logging-sensitive-data` | 误报 | `secret_payload` 只含 `files` / `leaks` 计数（见 `tools/ci/secret_leak_check.py:371`），不含任何密钥内容 |

> 2026-12-25（NYCD-413，批次 2 整合）：上表两条误报（`go/zipslip` 与 `py/clear-text-logging-sensitive-data`）已从代码上消除 —— `apply.go` 改用 `filepath.IsLocal` 判定条目路径，`runall.py` 不再用敏感名变量/字面量键读取 secret 门禁载荷。起因：整合 PR 改动文件 >300 时 CodeQL 取不到 diff，回退全量分析会把存量告警当成新告警，CodeQL check 因此变红。

**为什么没写 `query-filter`**：这 7 条都只在 `warning` 级，且逐条理由已经落在上表。
按规则整条过滤（例如把 `go/allocation-size-overflow` 一律关掉）会把**将来同规则的真问题一起吞掉** ——
那正是「用豁免换安静」的坏习惯。如果某条规则开始满地漂，处置顺序是：
① 先看是不是新代码引入的；② 确实是存量噪声再写 `query-filter`，并在
`.github/codeql/codeql-config.yml` 里写清「哪条规则、为什么、什么日期、谁判的」：

```yaml
query-filters:
  - exclude:
      id: go/allocation-size-overflow
      # 2026-12-12：7 条全是本地/已认证长度，attach 理由见 docs/ci.md §11.5。写这一条的前提是
      # 这条规则在**新代码**上不再命中；否则就是在给未来的真问题开后门。
```

**抓取诊断要一起看**（这是「0 告警」能不能当结论的前提）：

- `go`：7 条 extraction 错误全在 `tests/fixtures/violations/`（故意写坏的夹具，包名不一致）。
  `.github/codeql/codeql-config.yml` 的 `paths-ignore` 已把这些文件从**结果**里排掉，
  但抓取阶段仍会 trace 它们，所以诊断会一直响 —— 别把它当成产品代码的缺陷。
- `c-cpp`：`native/win_media/encoder_mf.cpp` 的提取被中止（Linux runner 上没有 Media Foundation 头）。
  564 个文件里 1 个受影响，Windows 侧的这部分视野是缺的；要补只能上 `windows-2022` 的第二个 job，
  那会把 PR 墙钟推到 15 分钟边上，暂不做。

### 11.6 改它之前先看这几条

- **不要**把它加进 branch protection 的 required check；也**不要**在 PR 描述里把「CodeQL 红」写成「CI 红」。
- **不要**加 `java-kotlin` + `build-mode: none`（§11.2：扫 0 个 `.kt` 却显示成功）。
- `python tools/ci/ci_step.py --verify-workflow` **只管 `ci.yml`**，改 `codeql.yml` 不会触发任何本地一致性检查 ——
  改完自己跑一遍 `workflow_dispatch`（或推一个探测分支）看真实结果，别靠读 YAML。
- SARIF 同时作为 artifact 保留 14 天：`codeql-sarif-<language>`。这是给「有 Actions 读权限但没有
  security-events 读权限」的人留的取证入口，不是给合并判据用的。
- **本地能验的两条**：`python tools/ci/codeql_annotate.py --selftest`（19/19，坏输入对照：转义、
  档位回退、目录形态、坏 JSON、缺文件、「0 告警」与「0 文件被扫」可区分）与
  `python tools/ci/codeql_annotate.py results-go.sarif`（手上有 SARIF 时直接看注解长什么样）。
  改这个脚本先跑前一条；**注解格式是给人读的契约**，改坏了没人会发现，因为它是 exit 0 的。
