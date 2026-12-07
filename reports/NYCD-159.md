# NYCD-159 手机当服务器：信令 / 中继 / 入口的 Android APK

分支 `feat/NYCD-159-android-server`（从 `ddfbf50a` 起），**未 push、未开 PR**（按任务书）。
本文每条结论都附命令或输出；做不到的写「未验证 + 原因」。

交付的 APK（用户自己装）：

```
D:\CapyData\build\nycd159\apk\nycdesk-server-nycd159-api21-dualabi-keepalive-debug.apk
size     17,894,382 字节
sha256   5b8f118e2f2f2d96…（前 16 位 5b8f118e2f2f2d96）
包名     com.nycdesk.server     versionName 0.3.0-nycd159-keepalive
minSdk   21（Android 5.0）      targetSdk 35
ABI      arm64-v8a + armeabi-v7a（两套都打进 APK）
```

## 0. 一句话结论

新增一个**独立的 Android 工程** `apps/android_server`（与主控端 `apps/android` 平级、另装一个
App）：点一次「启动」，在前台服务里把**与生产完全一样的四个 Go 进程**起齐 ——
`muxd`(8443) → `signaling`(9443) / `relay`(9444)，外加 STUN 3478（alternate 3479）——
并把**客户端要钉的 CA 指纹**、本机地址、日志尾巴 200 行摆在界面上。

服务端代码**一行没改**（`git diff --stat server/` 为空；证书用仓库既有的 `cmd/devcert`），
只做了交叉编译与包装。74 条 Kotlin 单测全绿；十道门禁 10/10（dup 18541/18885，headroom +344）；
`gen.py --check` 12 文件 up to date；主控端测试基线未下降。
真机（装包、exec、通知保活、省电策略）全部 **DEFERRED**，判据见 §7。

## 1. 根因：为什么这件事是「换宿主」而不是「写服务器」

用户 2026-12-05 原话：「我是用手机做服务器，所以给我信令服务器的 Android 版 apk。」
动因不是缺功能，而是**节点位置**：现有信令/中继在 AWS 美东（`100.27.204.28`），国内用户远程
RTT ≈ 894ms；用户手上常开的、自己可控的机器就是手机。

所以本卡的正确形态是：**同一套服务端二进制，换一个宿主**。任何「为了方便打包而改服务端」
（合并成一个进程、换一套端口语义、绕开 TLS）都会让手机端与生产不再是同一个东西 ——
而这种分叉在客户端侧的表现永远是「连不上」，不是「参数不对」。

一条与本题直接相关的既有事实：客户端钉的是**签发叶子的 CA 的 SPKI SHA-256**（D-053，
`apps/android/.../net/TlsPin.kt` 的 `identityOf`），所以手机端必须能显示**它自己那张 CA 的指纹**，
且证书要跨重启复用 —— 每次启动换一张证书，等于每次都要把所有客户端重配一遍。

## 2. 交付内容（file:line）

| 文件 | 行 | 职责 |
|---|---|---|
| `apps/android_server/app/build.gradle.kts` | 232 | 两套 ABI 的四个 Go 二进制 → `jniLibs/{arm64-v8a,armeabi-v7a}`，`useLegacyPackaging = true`，preBuild 依赖 `buildGoBinaries`（32 位走 NDK 的 clang，见 §10） |
| `apps/android_server/app/src/main/AndroidManifest.xml` | 50 | 前台服务 `specialUse`、wakelock、通知、电池优化豁免；`allowBackup=false` |
| `core/ServerPorts.kt` | 115 | 四个端口的默认值/校验/解析（含 STUN alternate 冲突） |
| `core/LaunchPlan.kt` | 134 | 四条命令行 + `ServerPaths`（`plan()` :86，`wildcard()` :129） |
| `core/PortProbe.kt` | 100 | 真绑一次探端口；`blocking()` :65 / `warnings()` :88（STUN 备用端口只警告） |
| `core/CertificatePins.kt` | 59 | SPKI SHA-256（与客户端同一口径，:26）；pin 规范化 :49 |
| `core/CertificateStore.kt` | 65 | 证书生成/复用；只有三件身份文件缺失才重建（:25/:26） |
| `core/ProcessRunner.kt` | 109 | `ProcessBuilder` + 输出泵 + SIGTERM→SIGKILL 的停止 |
| `core/ServerController.kt` | 255 | 状态机：端口预检 → 依次起 signaling/relay/muxd → 等就绪行 → 运行中；停止顺序 muxd→relay→signaling（:84/:136/:167/:253） |
| `core/NetworkAddresses.kt` | 124 | 地址分类（局域网/公网/CGNAT/链路本地）与排序、CGNAT 提示 |
| `core/LogRing.kt` | 53 | 200 行环形缓冲 |
| `core/RelaySecret.kt` | 48 | 中继密钥（64 位 hex，复用不重生成） |
| `ServerService.kt` | 157 | 前台服务 + 常驻通知 + `PARTIAL_WAKE_LOCK`，启停在后台线程 |
| `ServerRuntime.kt` | 295 | 门面：地址枚举、IPv6 判定、证书、密钥、组装 `ServerLaunch`、`start()` :136 |
| `MainActivity.kt` | 374 | 启动/停止、地址、可复制指纹、四个端口、日志尾巴、CGNAT 说明 |
| `scripts/build_native.sh` | 30 | 不起 Gradle 时单独编二进制 |

**服务端零改动**的证据：

```
$ git -C <worktree> status --porcelain     # 提交前
 M .gitignore                     ← 只加一行：apps/android_server/app/build/
 M tools/ci/dup_baseline.json     ← 跑完门禁后 --update-baseline 刷新（数值未变，见 §4.4）
 M tools/ci/rules.lock.json       ← 与上一条同步重签
?? apps/android_server/
?? reports/NYCD-159.md
```
`server/` 下没有任何改动（`git diff --stat server/` 为空）：证书工具用的是仓库既有的
`server/signaling/cmd/devcert`，本轮**没有新增任何 Go 代码**。

## 3. 三个关键选择，以及支撑它们的证据

### 3.1 Go 二进制怎么跑：`CGO_ENABLED=0 GOOS=android` + `lib*.so` + `exec`（没用 gomobile，也没用 NDK）

- Android 10 起禁止从应用数据目录 exec ELF（W^X），而 `nativeLibraryDir` 一直是允许执行的位置，
  所以四个二进制以 `lib<name>.so` 命名打进 `jniLibs/<abi>/`（arm64 + armeabi-v7a，见 §10）；
- `useLegacyPackaging = true` → 合并后的清单里 `extractNativeLibs=true`（实测，见下），
  安装时系统把它们**解压**到 `nativeLibraryDir`，运行时 `ProcessBuilder` 直接 exec；
- `GOOS=android` 是硬条件：`GOOS=linux` 产物的 `PT_INTERP` 指向 `/lib/ld-linux-aarch64.so.1`，
  在 Android 上 exec 报 `ENOENT`（「文件明明在，却说找不到」）。

APK 里的实测证据：

```
$ unzip -lv app-debug.apk | grep lib/
 3576008  Defl:N 1532925  lib/arm64-v8a/libnycdesk-cert.so
 2671944  Defl:N 1083575  lib/arm64-v8a/libnycdesk-muxd.so
 6403112  Defl:N 2658596  lib/arm64-v8a/libnycdesk-relay.so
 6995112  Defl:N 2903556  lib/arm64-v8a/libnycdesk-signaling.so
（Defl = 压缩存放 + extractNativeLibs=true，安装时由系统解压到 nativeLibraryDir；这正是 legacy packaging 的形态）

$ aapt2 dump xmltree --file AndroidManifest.xml app-debug.apk | grep -E 'minSdk|targetSdk|extractNativeLibs|foregroundServiceType'
minSdkVersion=26  targetSdkVersion=35  extractNativeLibs=true  foregroundServiceType=0x40000000 (SPECIAL_USE)
```

四个二进制的 ELF 属性（Android 16 的 16KB 页要求：Go 的 android/arm64 PIE 默认 64KB 对齐）：

```
libnycdesk-cert.so      {'type':'ET_DYN', 'interp':'/system/bin/linker64', 'load_align':['0x10000'×4]}
libnycdesk-muxd.so      {'type':'ET_DYN', 'interp':'/system/bin/linker64', 'load_align':['0x10000'×4]}
libnycdesk-relay.so     {'type':'ET_DYN', 'interp':'/system/bin/linker64', 'load_align':['0x10000'×4]}
libnycdesk-signaling.so {'type':'ET_DYN', 'interp':'/system/bin/linker64', 'load_align':['0x10000'×4]}
```

**没有换 gomobile bind 的理由**：`gomobile bind` 要把四个进程塞进同一个进程，而 muxd 的职责就是
按 8443 上的首字节/SNI 把流量分给 127.0.0.1 上的两个后端 —— 合成一个进程等于改拓扑，
§1 说的「手机端与生产必须是同一个东西」当场不成立。
**如果 Android 16 真机上 exec 被挡住**（未验证，见 §6），App 的失败信息会直接指出这一点
（`ServerRuntime.start()` 先 `File.canExecute()` 检查四个二进制，失败文案是「二进制缺失或不可执行」），
那时才需要换 gomobile，并同时接受拓扑变化。

### 3.2 三个独立进程，而不是一个「全功能」进程

生产是 muxd 拆流给 signaling/relay（`docs/ingress.md` §2，顺序不可调换）。
手机上保持三个进程的好处是**排障口径一致**：`route=signaling|relay`、`ready=`、
`event=relay_ready`、`event=muxd_ready` 这些行在手机与服务器上逐字相同。
代价是三次 exec 与一次端口分配，这在手机上可以忽略。

### 3.3 证书与指纹：用既有 `cmd/devcert`，口径由夹具钉住

- 首次启动调 `libnycdesk-cert.so`（= `server/signaling/cmd/devcert`，`-out <私有目录>/tls -hosts …`），
  生成自签 CA + 叶子链，落 `ca.pem` / `server.pem` / `server.key` / `server.pin`；
- 之后**只复用**：只有 `ca.pem`/`server.pem`/`server.key` 缺失或为空才重建；
  `server.pin` 是派生数据，丢了就按 `ca.pem` 重算（`CertificateStore.kt:25`），**不换身份**；
- 界面显示的指纹 = `ca.pem` 的 SPKI SHA-256（`CertificatePins.kt:26`），与客户端
  `TlsPin.spkiPin`、Go `secure.FingerprintSPKI` 同一算法（钉签发 CA，D-053）；
- **跨实现核对**：单测夹具是 Go 侧 `cmd/devcert` 的真实输出
  （`app/src/test/resources/devcert-ca.pem` + `devcert-ca.pin`），Kotlin 独立算出同一个 pin；
  另有一条用例断言「链首是叶子，pin 与 CA 的不同」，防止把叶子 pin 显示给用户。

## 4. 证据

### 4.1 本机端到端：同一份 argv 起四个进程（Windows amd64 构建，逻辑同一份源码）

`cmd/devcert -out … -hosts 127.0.0.1,localhost,192.168.1.10` 之后按 `LaunchPlans.plan()` 的参数起：

```
=== SIG
stun_udp=127.0.0.1:23478 alternate=127.0.0.1:23479
listen=127.0.0.1:29443 transport=ndjson tls=on min=1.3 pin=29623a82
ready=127.0.0.1:29443
relay=127.0.0.1:28443 ttl=1m0s secret_fp=08e080bc
=== RELAY
event=relay_ready listen=127.0.0.1:29444 chunk=32768 queue=4 idle=1m0s pair_timeout=10s
=== MUXD
event=muxd_ready listen=127.0.0.1:28443 signaling=127.0.0.1:29443 tunnel=off relay=127.0.0.1:29444
=== TLS 经 8443 入口
certs=2
issuer=O=NYCDesk Dev, CN=NYCDesk Dev CA
=== 链上 CA 的 SPKI 指纹（openssl 独立算） vs 程序打印的 pin
29623a828e4ce191bb5337ce41b70c25db7dd6d7256776b3c511dcc294bf506f
pin=29623a828e4ce191bb5337ce41b70c25db7dd6d7256776b3c511dcc294bf506f
=== 中继一支（首字节 'N' ≠ 0x16）
b'ERR bad_token\n'
=== STUN binding request → 3478
stun resp type=0x101 len=44
=== muxd 分流日志
event=muxd_route route=signaling reason=sni_other sni="localhost" backend=127.0.0.1:29443
event=muxd_route route=relay reason=first_byte_relay backend=127.0.0.1:29444
```

三件事同时成立才算通：**TLS 真的被转到了 signaling**（链 2 张、issuer 是 CA）、
**明文前导真的被分给了 relay**（有回应，不是 0 字节）、**指纹与链上 CA 一致**（两套实现）。

### 4.2 Kotlin 单测：74 条

```
$ cd apps/android_server && ./gradlew :app:testDebugUnitTest --rerun-tasks
BUILD SUCCESSFUL；ANDROID_SERVER tests 74 failures 0 skipped 0
```

| 用例类 | 条 | 覆盖 |
|---|---|---|
| `ServerPortsTest` | 7 | 默认值/重复/越界/alternate 冲突/解析 |
| `LaunchPlansTest` | 8 | 命令构造（含「下发地址必须是入口而不是中继回环」）、IPv4/IPv6 通配、密钥走文件 |
| `PortChecksTest` + `RealPortProbeTest` | 8 | 占用→阻断并给出动作、回环 vs 通配、STUN alternate 只警告；**真 socket** 证明探针在探测 |
| `CertificatePinsTest` | 5 | 与 Go devcert 夹具一致、链首是叶子、格式、规范化 |
| `CertificateStoreTest` | 8 | 首次生成、**复用同一指纹**、pin 丢失只重算、ca 缺失才重建、失败给原因 |
| `ServerControllerTest` | 10 | 启动顺序/就绪判定/失败收尸/**停止后进程真的没了**/重复启动/重启 |
| `CoreUnitTest`（RelaySecret/LogRing/NetworkAddresses） | 13 | 密钥复用、200 行环、地址分类与 CGNAT 提示 |
| `PlatformCompatTest` | 8 | 21/23/26/33/35 五档版本分叉（§10） |
| `ProcessRunnerCompatTest` | 2 | 没有 `Process.isAlive()` 的平台上，真进程退出/被杀仍能被观察到 |
| `ServerLocksTest` | 5 | 停止后**所有锁都释放**、一把拿不到不影响另一把、释放抛异常也不漏放（§11） |

### 4.3 变异红：每条关键断言都红过一次

| 变异 | 结果 |
|---|---|
| M1 指纹改成对整张证书求哈希（只改 `pinOf` 一处） | RED：`CertificatePinsTest` 2 条红（与 Go 夹具不一致、链首是叶子那条也红） |
| M2 `stop()` 里不再 `stopAll()` | RED：`停止之后进程真的没了` / `停止顺序` / `意外退出收尸` 3 条红 |
| M3 端口预检不再探信令口 | RED：`信令与中继的冲突按回环探测` 红 |
| M4 `CertificateStore.ensure` 永远走「生成」分支 | RED：`再次启动复用同一张证书、同一指纹`、`pin 文件丢了…`、`ca 损坏…` 等 4 条红 |
| M5 `-relay-addr` 改成写死 `127.0.0.1` | RED：`下发给客户端的中继地址必须是入口…` 红 |

（M4 第一次的变异写法（把 `if` 改成 `false &&`）**没有变红**：那样会落到「按 ca.pem 重算」，
指纹仍然相同 —— 这条废掉的变异本身说明了正确做法：把判别式改成恒真才真正验证了「复用」，
如实记在这里而不是把第一次的绿当成证据。）

### 4.4 门禁与基线

```
$ python tools/ci/runall.py                       # 10/10
PASS dup        ratio=0.014727 files=862 tokens=18541/1259020 cap=18885 headroom=+344
PASS boundary   files=163 violations=0
PASS common_sync common=78 win=77 excluded=4 missing=0 stale=0
PASS contract   checks=29 files=11 schema_rev=24
PASS scancode   102 条共用期望 …
PASS secret     files=937 leaks=0
PASS trustpin   files=518 violations=0
PASS authgate   declarations=40 allowlisted=40 unlisted=0 evidence=16/16
PASS metrics    reuse=0.6998 dup=0.014727 platform_loc=32151
PASS rules_guard files=2 keys=50 changed=0 added=0 removed=0
$ python protocol/codegen/gen.py --check
codegen check: 12 file(s) up to date (schema_rev=24, messages=55, errors=34)
```

dup 与 main 对比（同一把尺子，分支自报）：

| 树 | dup tokens | cap | headroom | input_digest |
|---|---|---|---|---|
| `main`（`ddfbf50a`，独立 worktree 实测） | 18541 | 18580 | **+39（黄）** | `b4be58b0df6c` |
| 本分支 | 18541 | 18885 | **+344（绿）** | `1672cfd874f2` |

新增代码**自身 0 重复 token**（第一次测量 19283，duplicated 全部来自新增的 `cmd/androidcert`
与前后的 import 段；删掉那个入口改用既有 `cmd/devcert`、把测试 import 写成显式类名后回到 18541）。
口径提醒：两个 digest 不同，**两行不是同一个样本**；比值 1.48%→1.50% 的变化只是分母变大。

## 5. 界面上有什么（用户能看到/能做什么）

- 启动 / 停止；状态是「已停止 / 启动中（哪一步）/ 运行中 / 失败（原因）」；
  三个组件逐项 ✓/✗（`signaling ✓ relay ✓ muxd ✓`）；
- 「别人该连的地址」：本机所有非回环地址，带分类标注（局域网 IPv4 / 公网 IPv6 / 运营商 NAT / 链路本地），
  加端口；可以手填一个对外地址覆盖自动选择；
- 蜂窝/CGNAT 提示：读到 `100.64.0.0/10` 就明确说「外网无法主动连入，只有同局域网或公网 IPv6 可用」；
- 服务器证书指纹（等宽字体、可选中、一键复制），以及「本次新建了证书」的提醒；
- 四个端口（停止后才能改），并说明改入口端口后客户端地址要跟着换；
- 日志尾巴 200 行（每行带时间戳与来源），可复制、可清空；
- 「忽略电池优化」按钮（`ACTION_REQUEST_IGNORE_BATTERY_OPTIMIZATIONS`）。

## 6. 没做到 / 未验证（不许当「通过」）

1. **真机全部未验证（DEFERRED）**：没有授权测试机（用户 2026-12-04：默认不碰任何手机），
   所以 `nativeLibraryDir` 的 exec、通知是否常驻、wakelock 是否生效、Doze 下端口是否仍可连、
   以及 Android 16 的 W^X 是否放行 —— **一条都没在真机上验过**。
2. **蜂窝网络下外网主动连入**：没有公网 IPv4，CGNAT 是默认情况；只有同局域网或运营商给公网 IPv6
   （入口用 `[::]` 绑定）时才可能。这是网络事实，不是实现缺陷 —— 写进了界面提示与 README。
3. **网络切换**：Wi-Fi ↔ 蜂窝 后本机地址会变，下发给客户端的中继地址（`-relay-addr`）是启动时算的，
   需要**停止再启动**才会更新；界面没有自动重启。这是刻意的（自动重启会打断正在进行的会话）。
4. **x86_64 模拟器装不上**：只出 arm64 + armeabi-v7a（真机都是 ARM；模拟器要另编 x86_64）。
5. **APK 是 debug 签名**：可以 sideload，不适合分发；正式发布要换 release 签名（本轮不做）。
6. **生产证书**：手机端用的是自签 CA（`cmd/devcert`），没有接运维 PKI；对「一人一机」的服务器，
   自签 + 客户端 pin 就是设计上的形态，但它**不适合多台手机共用一个客户端**（每台手机一张身份）。
7. **STUN 备用端口**：3479 绑不上时只跑主端口（服务端自己的行为），界面会如实列出这条警告。

## 7. 真机判据（用户自己点，6 步）

1. 安装 `nycdesk-server-nycd159-debug.apk`（`adb install -r` 或文件管理器），允许通知；
2. 点「启动服务器」→ 状态变「运行中」，三个组件都是 ✓；日志里出现
   `ready=`、`event=relay_ready`、`event=muxd_ready` 三行；
3. 点「复制指纹」，与客户端要填的 pin 比对：**64 位小写 hex**，来自界面「服务器证书指纹」那一栏；
4. 同一局域网内另一台机器：`openssl s_client -connect <手机IP>:8443 -servername localhost` →
   链上 2 张证书，签发者是 `NYCDesk Dev CA`；客户端填 `手机IP:8443` + 上面的指纹，应能 lookup 成功；
5. 完全退出 App 再打开（**不要清数据**）→ 指纹必须**不变**（复用同一张证书）；
6. 点「停止」→ 三个组件 ✗；再从另一台机器连 8443 应超时（端口已释放）。
   日志最后三行应是 `停止 muxd：已退出` / `停止 relay：已退出` / `停止 signaling：已退出`。

## 8. 已知风险与下一步

- **最大风险是「exec 在真机被挡住」**：这条只能靠第 1 步判据确认。若第 2 步失败且日志里是
  `二进制缺失或不可执行`，说明 `nativeLibraryDir` 里的文件没被解压或不可执行 ——
  下一步改成「assets 里的二进制 → 首次启动复制到 `filesDir` → 用 `memfd_create` + `/proc/self/fd/N` 执行」
  （Android 16 + Play 分发才会遇到），或退回 `gomobile bind`（同时要改拓扑，需 Captain 拍板）。
- **下一步（按性价比）**：① 真机跑 §7 六步；② 蜂窝场景下把客户端 STUN 指向手机 3478 实测打洞；
  ③ 网络切换检测（`ConnectivityManager` 回调 → 提示「地址已变，请停止后重启」），而不是自动重启。

## 9. 合并提示（本分支提交后 main 又前进了）

我开工时 main 是 `ddfbf50a`；收尾时 main 已到 `1e91d7ec`（NYCD-158b PunchLoop）。
在 **主工作区之外**跑了一次合并预演：

```
$ git merge-tree --write-tree --name-only main feat/NYCD-159-android-server
tools/ci/dup_baseline.json
tools/ci/rules.lock.json
CONFLICT (content): Merge conflict in tools/ci/dup_baseline.json
CONFLICT (content): Merge conflict in tools/ci/rules.lock.json
rc=1
```

**只有两个门禁文件冲突，代码零冲突**（两条线都刷新过 dup 基线与锁）。合并时按这个顺序处理：

1. 解冲突（两份都不是"谁对"，取合并后的树）；
2. `python tools/ci/dupcheck.py --update-baseline`
3. `python tools/ci/rules_guard.py --update-lock --why "NYCD-159 合并后刷新 dup 基线"`
4. `python tools/ci/runall.py`（应 10/10）

本文 §4.4 的 dup 数字是**在 `ddfbf50a` 基线树上**测的（分支自报），合并后必须按上面重测 ——
两行数字不是同一个样本，别直接比。

另一处口径：main 上的 `reports/stage-b-metrics.md` 已落后于工作树（门禁每次跑都会重写它，
本轮我没有把这份自动重写带进提交）。

## 10. 第二轮（2026-12-06）：minSdk 21 + 双 ABI

用户新要求：服务端 APK 要能装在 Android 5.0 的老手机上（原来 minSdk 26 装不上）。

### 10.1 先红：把 minSdk 改成 21，跑 lint 的 NewApi

```
$ ./gradlew :app:lintDebug
Lint found 19 errors, 9 warnings. First failure:
  MainActivity.kt:227: Error: Call requires API level 26 (current min is 21):
    android.content.ContextWrapper#startForegroundService [NewApi]
```

19 条错误按「需要的 API」分组（原文在 `app/build/intermediates/lint_.../lint-results-debug.txt`）：

| 类别 | 处 | 需要 | 处理 |
|---|---|---|---|
| `startForegroundService` | 1 | 26 | <26 用 `startService`（服务里照样 `startForeground`） |
| `NotificationChannel` / `Notification.Builder(ctx, channel)` | 3 | 26 | <26 用 `Builder(ctx)` + `PRIORITY_LOW` |
| `stopForeground(int)` / `STOP_FOREGROUND_REMOVE` | 2 | 24 | <24 用 `stopForeground(true)` |
| `getSystemService(Class)` | 3 | 23 | 改 `getSystemService(Context.X_SERVICE)` |
| `checkSelfPermission` / `requestPermissions` | 2 | 23 | 版本门；且只有 33+ 才需要申请 |
| `isIgnoringBatteryOptimizations` | 1 | 23 | <23 直接告诉用户去系统白名单里加 |
| `Process.isAlive` / `waitFor(timeout)` / `destroyForcibly` | 7 | 26 | 换 `exitValue()` 轮询 + `destroy()`；强杀按版本分派 |

### 10.2 绿：版本分叉抽成一张表，按 21/23/26/33/35 断言

- `core/PlatformCompat.kt`：阈值全是 `const val`，另有几个纯函数（`serviceStart` /
  `pendingIntentFlags` / `needsNotificationChannel` / …）。生产代码用同一个常量做版本门
  （lint 的 NewApi 从编译器一侧证明调用点真的被挡住），单测按五档断言这张表。
- `PlatformCompatTest`（8 条）：21/23/26/33/35 五档 × 六个决定，外加「手写的平台常量
  必须等于 AOSP 数值」（`FLAG_IMMUTABLE=0x04000000`）。
- `ProcessRunnerCompatTest`（2 条）：用**真进程**证明「没有 `Process.isAlive()` 的平台上
  仍能观察到进程退出 / 被 `destroy()` 杀掉」——那是 21 与 26 之间唯一的行为差异所在。

从用例读出来的表：

| sdk | 通知渠道 | 启动前台服务 | POST_NOTIFICATIONS | 免电池优化 | PendingIntent 不可变 | `stopForeground(int)` |
|---|---|---|---|---|---|---|
| 21 | ✗ | `startService` | ✗ | ✗ | 0 | ✗ |
| 23 | ✗ | `startService` | ✗ | ✓ | `FLAG_IMMUTABLE` | ✗ |
| 26 | ✓ | `startForegroundService` | ✗ | ✓ | ✓ | ✓ |
| 33 | ✓ | `startForegroundService` | ✓ | ✓ | ✓ | ✓ |
| 35 | ✓ | `startForegroundService` | ✓ | ✓ | ✓ | ✓ |

lint 结果：**19 errors → 0**（`BUILD SUCCESSFUL`），剩 7 条 warning，逐条理由见 §10.5。

### 10.3 32 位 ABI：`android/arm` 不能用纯 Go 编（这是本轮的硬坑）

```
$ CGO_ENABLED=0 GOOS=android GOARCH=arm GOARM=7 go build ./cmd/signaling-linux
android/arm requires external (cgo) linking, but cgo is not enabled
```

退而求其次的两条路都走不通：
- `GOOS=linux GOARCH=arm` 能编出 ELF，但解释器是 `/lib/ld-linux-armhf.so.3` —— Android 上没有这个文件，
  exec 直接 `ENOENT`（「文件明明在却说找不到」的经典形态）；
- 加 `-buildmode=pie` 又要求 `CGO_ENABLED=1`（同上一条错误）。

所以 32 位只能走 NDK：`CGO_ENABLED=1 GOOS=android GOARCH=arm GOARM=7 CC=<NDK>/armv7a-linux-androideabi21-clang`。
构建脚本按 `ANDROID_NDK_HOME` → `<sdk>/ndk/<最大版本>` 的顺序找 NDK，找不到就**直接失败**并说明装什么，
不会静默产出一个少了 32 位的 APK。

两套 ABI 的 ELF（实测，`python elfcheck.py app/src/main/jniLibs/*/*.so`）：

```
libnycdesk-cert.so         64-bit EM_AARCH64 ET_DYN  interp=/system/bin/linker64 align=['0x10000'×4] size=3604776
libnycdesk-muxd.so         64-bit EM_AARCH64 ET_DYN  interp=/system/bin/linker64 align=['0x10000'×4] size=2687272
libnycdesk-relay.so        64-bit EM_AARCH64 ET_DYN  interp=/system/bin/linker64 align=['0x10000'×4] size=6422824
libnycdesk-signaling.so    64-bit EM_AARCH64 ET_DYN  interp=/system/bin/linker64 align=['0x10000'×4] size=7012648
libnycdesk-cert.so         32-bit EM_ARM(32) ET_DYN  interp=/system/bin/linker  align=['0x1000'×4] size=3710076
libnycdesk-muxd.so         32-bit EM_ARM(32) ET_DYN  interp=/system/bin/linker  align=['0x1000'×4] size=2475572
libnycdesk-relay.so        32-bit EM_ARM(32) ET_DYN  interp=/system/bin/linker  align=['0x1000'×4] size=6350604
libnycdesk-signaling.so    32-bit EM_ARM(32) ET_DYN  interp=/system/bin/linker  align=['0x1000'×4] size=6971476
```

APK 里两套都在，且清单/打包口径正确（`aapt2` 原文）：

```
$ aapt2 dump badging app-debug.apk | head -3
package: name='com.nycdesk.server' versionCode='2' versionName='0.2.0-nycd159-api21' ...
minSdkVersion:'21'
targetSdkVersion:'35'
$ aapt2 dump badging app-debug.apk | grep native-code
native-code: 'arm64-v8a' 'armeabi-v7a'
$ aapt2 dump xmltree --file AndroidManifest.xml app-debug.apk | grep -E 'minSdk|extractNativeLibs'
minSdkVersion(0x0101020c)=21
extractNativeLibs(0x010104ea)=true
```

`extractNativeLibs=true` 是 `packaging.jniLibs.useLegacyPackaging = true` 在 AGP 8.7.3 上
渲染出来的同一个属性（21-25 本来就没有这个开关，系统一定会把 lib 解压到 `nativeLibraryDir`）。

### 10.4 顺带修掉一个竞态（69 条全跑时抓到的）

`ServerController.stopAll()` 原来先 `running.clear()` 再逐个 `stop()`，于是 `components()`
在「停止中」有一瞬报「三个组件全没了」，而进程其实还在跑。`ServerControllerTest` 里
`运行中某个组件意外退出会把剩下的收掉并置为失败` 因此红了（`assertFalse(signaling.isAlive())`）。
改成「停一个、删一个」之后该用例恢复——这正是「停止之后进程真的没了」这条判据的价值：
它抓的不是被测对象，而是**读状态的那一侧**在说谎。

### 10.5 保留的 7 条 lint warning（逐条理由）

| warning | 为什么保留 |
|---|---|
| `WakelockTimeout` | 服务器要一直收包；超时释放不会有任何回调提醒用户，代价是「几小时后连接开始超时、重启就好」 |
| `BatteryLife` | `REQUEST_IGNORE_BATTERY_OPTIMIZATIONS` 是用户点的按钮，不是偷偷要权限；本 App 不走 Play 分发 |
| `MissingApplicationIcon` | 还没有图标资源（不阻塞安装），正式发布再补 |
| `InlinedApi` | `POST_NOTIFICATIONS` 的字符串常量被内联，21 上无害（那段代码根本不会执行） |
| `DataExtractionRules` | `allowBackup=false` 对 12+ 已不足以挡住设备迁移；本轮没有加 `dataExtractionRules`（见 §8 风险） |
| `SetTextI18n` | 一句 toast 里拼了端口号，不涉及数字本地化 |
| `OldTargetApi` | targetSdk 35（AGP 8.7.3 支持的上界），36 要等工具链升级 |

### 10.6 仍然 DEFERRED（与本轮直接相关）

- **32 位真机**上 exec 未验证（ELF 形状对，但没有设备）。
- **21-25 真机**上：无渠道通知、`startService` 启动路径、没有运行时权限时的首次启动，
  一条都没在设备上走过。
- 装到 32 位手机上后，系统只会解压 `armeabi-v7a` 那一套（APK 里两套都在，由设备自己挑）。
  界面上能直接看出来：日志里 `拉起 signaling：<nativeLibraryDir>/lib/armeabi-v7a/libnycdesk-signaling.so …`
  这一行打的就是实际 exec 的路径。

## 11. 第三轮（2026-12-06 08:11）：现场「周期性掉线」——先让它可观测，再抗休眠

### 11.1 现场事实与判断

- 用户手机主控端报 `ECONNREFUSED`（明确被拒，不是超时）；
- Captain 本机 80 秒 20 次探测：`--++++++----++++++--`，12/20 成功，周期约 16 秒；
- 同一时段从 AWS（真正外网）能连上 8443。

**一个必须先说清的技术点**：`ECONNREFUSED` 是 TCP RST，它至少有**两个**来源 ——
「手机上没人监听」和「路由器把 DNAT 打给一台暂时不在网上的手机，然后自己回 RST」。
16 秒级的周期性起落 + 服务重启需要 1–3 秒才能重新 bind，更像是后者的形态（Wi-Fi 射频节能 /
周期性重关联）。所以本轮第一件事**不是猜着修**，而是把「掉线窗口里服务到底还在不在」
变成日志里的一行事实；抗休眠补丁是随后的**缓解**，不是对根因的断言。

### 11.2 加了什么

**① 服务生命周期全部进日志（500 行环形缓冲，约 30 小时）**

| 事件行 | 什么时候打 | 它能回答什么 |
|---|---|---|
| `event=service_create sdk=… model=… brand=… battery_optimization_exempt=…` | 服务创建 | 这台机器是不是需要额外白名单 |
| `event=service_start_command action=… startId=… flags=… state=…` | 每次启动指令 | 是用户点的、系统重建的、还是重复点击 |
| `event=service_recreated_by_system` | START_STICKY 把服务拉回来 | 上一段是被系统杀掉的 |
| `event=service_task_removed` / `service_restart_scheduled` / `service_restart_fired` / `service_restart_failed` | 划掉任务后的自重启链路 | 自重启有没有触发、有没有被系统拒绝 |
| `event=service_destroy state=… uptime=…min` | 服务销毁 | 活到第几分钟被收掉 |
| `event=component_exit name=… exit=… state=…` | 任一 Go 进程退出 | **哪个进程、退出码、当时状态** |
| `event=component_stop name=… pid=… graceful=…` | 主动停止 | 是「优雅退出」还是「强杀」 |
| `event=network_available / network_lost / network_changed addrs=…` | 网络跳变 | 掉线的那一刻手机是不是掉网了 |
| `锁 cpu(wake)/wifi(high_perf)：已持有 / 已释放` | 拿锁、放锁 | 锁有没有漏放 |
| `event=service_alive uptime=…min restarts=… state=… components=…` | 每 5 分钟 | **连续运行的证据**（截图里最有用的那行） |

界面上同时有一行「已连续运行 X 分钟 · 服务重建 N 次」。

**② 抗休眠四层**

1. 前台服务 + 常驻通知（原有）；
2. `PARTIAL_WAKE_LOCK`（原有）；
3. `WifiManager.WIFI_MODE_FULL_HIGH_PERF`（新增）—— 只持 CPU 锁时射频照样省电，
   AP 侧可能把手机判成休眠、NAT 表项过期；
4. `START_STICKY` + `onTaskRemoved` 里用 `AlarmManager` 留一个 3 秒后的
   `PendingIntent` → `RestartReceiver` 把前台服务拉起来（新增）。12+ 后台启动前台服务
   可能被 `ForegroundServiceStartNotAllowedException` 拒绝，**允许失败但把失败写进日志**
   （`service_restart_failed`），因为「被拒绝」和「没触发」是两条完全不同的排查路径。

另加 `android.os.Process.setThreadPriority(THREAD_PRIORITY_FOREGROUND)`（便宜，失败无害）。

**③ 锁的统一生命周期**

`core/ServerLocks.kt`：一组锁一起拿、一起放、随时可查；`ServerLocksTest` 5 条断言，
其中两条专门盯「停止后所有锁都释放」与「一把锁释放抛异常时其余照样释放」。
`ServerService` 在 `shutdownSelf()` 与 `onDestroy()` 两条路径都调 `releaseAll()`。

**④ 界面：地址可点复制**

「别人该连的地址」现在每个地址一行、**点一下就把 `192.168.1.x:8443` 复制到剪贴板**
（IPv6 自动加方括号），旁边标注「局域网 IPv4 / 公网 IPv6 / 运营商 NAT」。
用户两台手机都在 `192.168.1.x`，走内网是个位数毫秒，比绕公网强得多 —— 前提是地址能一键复制。

### 11.3 怎么用日志判因（给用户的表）

| 掉线窗口里日志的样子 | 结论 | 下一步 |
|---|---|---|
| `service_alive` 连续、没有 `component_exit`，但有 `network_lost` | 服务没死，是手机掉网了 | 换 5GHz / 关 AP 节能；本轮 WifiLock 就是治这个 |
| `service_alive` 连续、**也没有** `network_lost` | 服务和网络都活着 → 问题在路由器 NAT 或公网路径 | 先试内网地址直连；再查端口转发 |
| 出现 `component_exit name=… exit=…` | 那个 Go 进程退了，退出码就是原因 | 把那一行截图发回来 |
| `service_destroy` 之后又 `service_create` / `service_recreated_by_system` | 系统把服务杀了（厂商省电策略） | 关电池优化 + 自启动白名单 |
| 日志在某刻直接断掉，下一段从 `service_create` 开始 | 进程被硬杀（没有 onDestroy） | 同上 |

### 11.4 验证

- Kotlin 单测 **74/0/0**（新增 `ServerLocksTest` 5 条；`ServerControllerTest` 增加一条
  「退出必须留 `event=component_exit … exit=`」）。
- **变异红**：
  - `releaseAll` 漏放最后一把 → `ServerLocksTest` 3 条红（`停止后所有锁都必须释放` 等）；
  - 去掉 `event=component_exit` 那行 → `组件启动即退出时整体失败并且已起的被收掉` 红。
- `:app:lintDebug` **0 error**（版本门与 API-21 口径不回归）。
- 门禁 10/10。

### 11.5 仍然 DEFERRED（这一轮最该说清的部分）

- **没有在真机上复现「16 秒周期」**，所以「WifiLock 是否真的治好」**未验证**。
  这一轮交付的是**判据**：下次掉线时日志能直接指认是「服务没了 / 掉网了 / 被杀」，
  而不是继续在三种可能里猜。
- `onTaskRemoved` 的自重启在 Android 12+ 可能被系统拒绝（已如实写日志，不假装成功）。
- 21-25 上没有 `registerDefaultNetworkCallback`，用的是已废弃的 `CONNECTIVITY_ACTION` 广播，
  手机厂商的定制 ROM 上可能少投递（日志里会缺 `network_*` 行，缺了本身也是线索）。

### 11.6 本轮交付

```
D:\CapyData\build\nycd159\apk\nycdesk-server-nycd159-api21-dualabi-keepalive-debug.apk
size     17,894,382 字节
sha256   5b8f118e2f2f2d96…（前 16 位 5b8f118e2f2f2d96）
versionCode 3 / versionName 0.3.0-nycd159-keepalive     minSdk 21 / targetSdk 35
ABI      arm64-v8a + armeabi-v7a
```

## 12. 第四轮（2026-12-07）：中继广告地址只认对外入口 + App 内中继自检

### 12.1 现场事实（用户真机，2026-12-07 09:10）

客户端切到移动网络后重连失败，报：

```
连接失败：中继暂不可用（RELAY_UNAVAILABLE）：连不上 2408:8215:f1c:8980:c5a:b89a:7593:afd6:8443
（NoRouteToHostException）
```

`2408:8215:…:afd6` 是**手机自己的运营商全局 IPv6**。Captain 同时从外网对
`aisvr.asia:8443` 与 `119.166.153.113:8443` 发中继前导，两条都超时。

### 12.2 根因（两层，第二层是这次真正要改的）

1. **广告地址的取值口径错了。** 第三轮实现里 `ServerRuntime.advertisedHost()` 是
   `用户手填.ifEmpty { NetworkAddresses.preferred(addresses) }`，而 `preferred()` 按
   「越可能是对外地址越靠前」排，公网 IPv6 排第一。于是**用户什么都没填时，手机自己的 IPv6
   被当成「对外入口」下发给信令**（`-relay-addr 2408:…`），客户端照着拨，必然
   `NoRouteToHost`：本机地址不是别人能拨到的地址。
2. **没有可判据的自检。** 日志只能说明「relay 进程起来了我下发了哪个地址」，
   回答不了「从入口拨进来会怎样」。所以上一轮掉了线，也只能在「服务端参数 / 路由器转发 /
   当时正好在掉网窗口」三种可能里猜（Captain 的外网探测显示**转发这一跳当时就不通**，
   说明即便地址填对，公网入口当时也没打通 —— 这一条本轮没能修复，见 12.6）。

### 12.3 改法

| 位置 | 改动 |
|---|---|
| `core/RelayAdvertisement.kt:37` | 新增判定的唯一入口 `resolve(configured, deviceAddresses, entryPort)`：**只认用户配置的对外入口**；空输入 → `Decision.Disabled`（不再回落任何本机地址） |
| `core/RelayAdvertisement.kt:62` | `parseEndpoint` 支持 `host` / `host:port` / `[v6]:port` / `https://host:port/path`；没写端口用入口端口 |
| `core/RelayAdvertisement.kt:19,52` | 显式填本机/内网/回环地址时**接受但警告**（两条：填的是本机地址；本类型地址只有同网段可能通） |
| `core/LaunchPlan.kt:101` | `plan(..., advertisedHost: String?, advertisedPort: Int? = null, ipv6)`：`null` = 不启用中继 |
| `core/LaunchPlan.kt:138` | 没有对外入口时：`relay = null`、信令不带 `-relay-addr/-relay-port`、入口不带 `-relay` —— 三处一起关，不留「指向回环的假中继」 |
| `core/ServerController.kt:101` | steps 改成 `buildList`：relay 可选，只有两件时照常进 `Running` |
| `core/ServerController.kt:130` | 运行日志分行写清「中继下发地址 host:port（入口已开 -relay → 127.0.0.1:9444）」或「中继未启用（没有配置对外入口）」 |
| `ServerRuntime.kt:220` | `relayDecision()` 取代旧的 `advertisedHost()`；`start()` 不再因「找不到对外地址」拒绝启动 |
| `ServerRuntime.kt:245-262` | 启动日志：`event=relay_advertise host=… port=… (source=user|default)` / `event=relay_disabled reason=…` / `event=relay_advertise_warning detail=…` |
| `core/RelaySelfCheck.kt:85` | 自检探针：发 `NYCDESK-RELAY/1 viewer selfcheck <uuid>\n`（首字节 `N`，muxd 据此分流给 relay），超时 3s |
| `ServerRuntime.kt:330` | `selfCheck()` 两条：`127.0.0.1:<入口>`（验 muxd 分流 + relay 进程）与配置的公网入口（验外网路径，注明 NAT 回环可能假失败）；结果写界面并记 `event=relay_selfcheck target=… result=…` |
| `MainActivity.kt:146-176` | 输入框改成「对外入口（中继下发给客户端的地址）」+ 说明；新增「中继广告地址」一行（含警告）与「中继自检」按钮 |
| `app/build.gradle.kts:24-25` | versionCode 4 / `0.4.0-nycd159-relayentry` |

**行为变化要说清**：旧版「对外地址留空 = 自动挑一个」现在变成「留空 = 中继关闭」。
直连（同局域网、或外网 IPv6 直拨）仍然可用，界面上的本机地址照旧列出、可复制；
但中继这一路要工作，必须把**真的转发到手机端口的域名/公网 IPv4** 填进去。

### 12.4 怎么判因（自检结果对照表）

| 自检显示 | 结论 | 下一步 |
|---|---|---|
| 本机那条「通了：ERR bad_token」 | muxd 分流 + relay 都活着 | 看下面那条公网 |
| 本机那条「连不上」 | 服务端内部中继腿坏了（没启动/端口/参数） | 看日志 `event=relay_disabled` 与 `component_exit` |
| 本机那条「连上了但没回应」 | 连接进了入口，但没分给 relay | 查入口 `-relay` 参数与 relay 进程 |
| 公网那条「通了」 | 整条外网路径可用 | —— |
| 公网那条「连不上」 | 端口转发/DDNS/NAT 没通（或地址填错） | 查路由器转发；手机内部发起时还要排 NAT 回环 |
| 公网那条「未测」 | 没配对外入口，中继是关的 | 填对外入口后再启动 |

### 12.5 验证

- Kotlin 单测 **89/0/0**（`--rerun-tasks`；上一轮 74，本轮 +15：`RelayAdvertisementTest` 7、
  `RelaySelfCheckTest` 5、`LaunchPlansTest` 净 +2、`ServerControllerTest` +1）。
- **变异红**（每条都真跑过，改完立刻还原再复跑全绿）：
  1. `resolve()` 改回「空输入回落 `NetworkAddresses.preferred(deviceAddresses)`」→
     `RelayAdvertisementTest` 2 条红（`设备只有公网 IPv6 时不配就关闭中继`、
     `填了本机局域网地址时接受但两条警告`）；
  2. `LaunchPlan.plan` 里 `if (host == null) null` 改成恒起 relay →
     `LaunchPlansTest` 2 条红（`没配对外入口时中继根本不起也不下发地址`、`空白对外入口按没配处理`）；
  3. 控制器 `relay?.let{…}` 改成无条件起 → `ServerControllerTest` 1 条红
     （`中继关闭时只起信令与入口两件`）；
  4. 自检把「连上但静默」判成 `Replied` → `RelaySelfCheckTest` 1 条红（`连上了但没回应报静默`）。
- `:app:lintDebug` **0 error**（8 warning，均是既有的 `WIFI_MODE_FULL_HIGH_PERF` /
  `CONNECTIVITY_ACTION` 弃用告警）。
- 门禁 **10/10 PASS**；`python protocol/codegen/gen.py --check` → `12 file(s) up to date`。
- dup：`tokens=18541 files=866 ratio=0.01469 cap=18932 headroom=391`（上轮 344 → **+47**），
  `input_digest=ee49f232dbd8`，基线已重签（`dup_baseline.json` + `rules.lock.json`，
  `rules_guard changed=0`）。

APK：

```
D:\CapyDatauild
ycd159pk
ycdesk-server-nycd159-api21-dualabi-relayentry-debug.apk
size     17,905,349 字节
sha256   b8062000cbafed84…（前 16 位 b8062000cbafed84）
versionCode 4 / versionName 0.4.0-nycd159-relayentry    minSdk 21 / targetSdk 35
ABI      arm64-v8a + armeabi-v7a
```
`aapt2 dump badging` 实测：`minSdkVersion:'21'`、`native-code: 'arm64-v8a' 'armeabi-v7a'`。

### 12.6 DEFERRED / 仍然不确定

- **relay 腿从外网仍然可能不通。** 本轮修的是「下发的地址是错的」这一半；
  Captain 当时对 `aisvr.asia:8443` 与 `119.166.153.113:8443` 的探测也超时，
  说明**公网入口到手机的转发当时就是断的**（端口转发/DDNS/运营商）。这一半不可能在代码里修掉，
  现在只能靠 App 内自检把「哪一跳不通」指认出来。
- **未在真机上验证**新 APK 的任何一条：没有设备，装机由用户自己做。三步验法：
  1. 填对外入口（`aisvr.asia:8443`）→ 启动 → 界面上「中继广告地址」应显示该地址而不是手机 IPv6；
  2. 点「中继自检」→ 本机那条应为「通了：ERR bad_token」；
  3. 切到移动网络 → 客户端重连；若报 RELAY_UNAVAILABLE，把自检那几行贴回来即可定位到跳。
- 未配对外入口时 signaling/muxd 的实际运行形态只有单测与本地 fake 进程覆盖，
  真机上「没配也不影响直连」这一点未在设备上确认。
