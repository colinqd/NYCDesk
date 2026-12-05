# NYCD-159 手机当服务器：信令 / 中继 / 入口的 Android APK

分支 `feat/NYCD-159-android-server`（从 `ddfbf50a` 起），**未 push、未开 PR**（按任务书）。
本文每条结论都附命令或输出；做不到的写「未验证 + 原因」。

交付的 APK（用户自己装）：

```
D:\CapyData\build\nycd159\apk\nycdesk-server-nycd159-debug.apk
size     9,040,064 字节
sha256   1eea7072e4d27d60…（前 16 位 1eea7072e4d27d60）
包名     com.nycdesk.server     versionName 0.1.0-nycd159     minSdk 26 / targetSdk 35
```

## 0. 一句话结论

新增一个**独立的 Android 工程** `apps/android_server`（与主控端 `apps/android` 平级、另装一个
App）：点一次「启动」，在前台服务里把**与生产完全一样的四个 Go 进程**起齐 ——
`muxd`(8443) → `signaling`(9443) / `relay`(9444)，外加 STUN 3478（alternate 3479）——
并把**客户端要钉的 CA 指纹**、本机地址、日志尾巴 200 行摆在界面上。

服务端代码**一行没改**（`git diff --stat server/` 为空；证书用仓库既有的 `cmd/devcert`），
只做了交叉编译与包装。59 条 Kotlin 单测全绿；十道门禁 10/10（dup 18541/18822，headroom +281）；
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
| `apps/android_server/app/build.gradle.kts` | 139 | 交叉编译四个 Go 二进制到 `jniLibs/arm64-v8a`，`useLegacyPackaging = true`（:39），preBuild 依赖 `buildGoBinaries`（:89/:134） |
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
  所以四个静态二进制以 `lib<name>.so` 命名打进 `jniLibs/arm64-v8a/`；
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

### 4.2 Kotlin 单测：59 条

```
$ cd apps/android_server && ./gradlew :app:testDebugUnitTest --rerun-tasks
BUILD SUCCESSFUL；ANDROID_SERVER tests 59 failures 0 skipped 0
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
PASS dup        ratio=0.014775 files=858 tokens=18541/1254867 cap=18823 headroom=+282
PASS boundary   files=163 violations=0
PASS common_sync common=78 win=77 excluded=4 missing=0 stale=0
PASS contract   checks=29 files=11 schema_rev=24
PASS scancode   102 条共用期望 …
PASS secret     files=937 leaks=0
PASS trustpin   files=518 violations=0
PASS authgate   declarations=40 allowlisted=40 unlisted=0 evidence=16/16
PASS metrics    reuse=0.6998 dup=0.014775 platform_loc=32151
PASS rules_guard files=2 keys=50 changed=0 added=0 removed=0
$ python protocol/codegen/gen.py --check
codegen check: 12 file(s) up to date (schema_rev=24, messages=55, errors=34)
```

dup 与 main 对比（同一把尺子，分支自报）：

| 树 | dup tokens | cap | headroom | input_digest |
|---|---|---|---|---|
| `main`（`ddfbf50a`，独立 worktree 实测） | 18541 | 18580 | **+39（黄）** | `b4be58b0df6c` |
| 本分支 | 18541 | 18823 | **+282（绿）** | `bce7b04dac05` |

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
4. **只出 arm64-v8a**：x86_64 模拟器装不上（Go 的 android/amd64 需要 CGO 与 NDK）。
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
