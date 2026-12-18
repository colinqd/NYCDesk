# 配对码：唯一来源是用户自设

本文只讲**配对码**这一条链路：谁生成、活多久、怎么失效、冲突怎么报。
协议字段见 `protocol/schema/protocol.toml` 的 `signaling.register.pair_code`（schema_rev 19）。

## 1. 一句话结论

**服务端不生成、也不下发任何配对码。** 码由被控端（用户）自己设定，长期有效，直到下次改码。
没设码的被控端走信令会**直接失败**（服务端 `PAIR_CODE_REQUIRED`；宿主在连信令之前就退出码 2），
而不是拿到一个"看起来能用"的随机码。

| 项 | 值 |
|---|---|
| 谁生成 | 用户（`nycdesk_host --pair-code <码>`，或被控端设置界面） |
| 服务端角色 | 只保存 `码 → 设备` 的映射并做冲突检查，**不生成、不回传** |
| 有效期 | 没有到期时间（`expires_at_ms` 恒为 0），直到被控端改码或离线 |
| 用几次 | 不限次数：主控端可以反复用同一个码连接 |
| 换码 | 用新码重启被控端后，旧码在服务端**立即**失效 |
| 重连 | 同一台设备重新注册自己的码是成功（不是冲突），码不变 |

为什么把随机码整条删除：服务端生成的码每次注册都换一个，用户必须在被控端屏幕上读一次；
更要紧的是，当用户以为自己设了码、服务器却另发一个时，屏幕上那个码与用户设的码不是同一个 ——
主控端输对了也连不上，而服务端日志一切正常。这类故障没有可行动的线索。
"码只有一个来源"把这个歧义整条消掉，代价是**服务端与被控端必须同批升级**（见 §5）。

## 2. 怎么设

```bash
# 自己定一个码：长期有效，直到下次改码
nycdesk_host --via-signaling signal.example.com:3000 --tls-pin <64 hex> \
             --listen 0.0.0.0:24800 --serve --pair-code 123456

# 改码 = 用新码重启（旧码在服务端**立即**作废）
nycdesk_host ... --pair-code 654321

# 清掉本机保存的码（之后走信令会因为没码而直接退出码 2）
nycdesk_host --reset-pair-code
```

- **跨重启保留**：码保存在被控端本机的设置文件里，下次**不传** `--pair-code` 时直接用它。
  不给 `--settings-file` 时位置是：
  - Windows：`%LOCALAPPDATA%\NYCDesk\host-settings.json`
  - Linux：`$XDG_CONFIG_HOME/nycdesk/host-settings.json`，没有该变量则 `~/.config/nycdesk/host-settings.json`
- **格式（2026-12-09 定稿，四端只有一条规则）**：
  - 规范化**只做两件事**：删掉所有 U+0020（空格）与 U+002D（连字符）；ASCII `a-z` 转大写。
    其它字符一律原样保留（不做 NFKC、不动全角、不删其它空白）。
  - 长度：规范化后 **6–64 个 Unicode 码点**（按码点算，不按字节：全角 6 个字就是 6 位）。
  - 拒绝：除空格外的一切空白（制表、换行、NBSP…）、任何控制字符、以及 `@`
    （它是连接串 `码@主机:端口` 的分隔符）。拒绝时文案**点名那一个字符**（`U+0009` / `U+00A0` / `@`）。
  - 生成/展示：31 个易认字符（去掉 `0/O/1/I/L`）取 8 位，展示按 4 分组加 `-`；
    那个 `-` 是展示，不是码的一部分（会被规范化吃掉）。

  改前这里写的是「6 位十进制数字，不放宽」，桌面设置页又是 `^[0-9]{6}$`，宿主/服务端是
  「6 或 8 位、A-Z0-9」，Android 与桌面连接页各自一套 —— 用户设的码能不能用取决于从哪条路设的。
  四端实现：`native/common/include/nycdesk/common/pair_code.hpp`、
  `server/signaling/internal/registry/paircode.go`、
  `apps/android/app/src/main/java/com/nycdesk/app/net/ConnectCode.kt`、
  `apps/desktop_ui/lib/src/connect/connect_string.dart`。
  向量在 `tests/fixtures/paircode_vectors.json`，**四个测试直接读同一份文件**，
  `tools/ci/contract_check.py` 会检查这四处都引用了它（缺一个就红）。
- **走信令必须带码**：缺失时宿主在**连接之前**就打印中文提示并以退出码 2 退出：
  ```
  host: 走信令必须自设配对码：--pair-code <码>（6–64 位，字符不限，不能用 @）

  > **2026-12-09（定稿，四端一致）：输入侧与受理侧是同一条规则。** 桌面连接页、设置页、
  > Android 主控端、宿主、服务端都按上面「格式」那一条判：规范化后 6–64 个码点、字符不限。
  > 规范化后的码才会发给网关（`abcd-1234`、`ABCD 1234`、`aB3! x9` 都发规范形式）。
  > 向量文件是唯一来源：`tests/fixtures/paircode_vectors.json`。
  host: （设过一次会存到 <path>，以后不用再带；服务端不会再替你生成随机码）
  ```

## 3. 文件权限与"读不出来"的行为

| 情况 | 行为 |
|---|---|
| 文件不存在 | 没有码：走信令直接退出码 2（不再有"静默走随机码"这条退路） |
| 文件损坏 / 版本不认识 / `pair_code` 不合规（太短、太长、含空白/控制字符/`@`） | **大声告警**（stderr + `pair_code_settings=unreadable`，文案点名那个字符）并**退出码 2**，不注册 |
| 写失败（例如目录不可写、盘不是 NTFS） | 码**本次仍然生效**（服务端已确认），但打 `pair_code_persist=failed` 并说明"重启后要重新设码" |

权限：写入走 `crypto::WriteFileAtomically` —— Windows 显式 DACL（本用户 FULL、SYSTEM FULL、
Administrators 只读，且禁止继承父目录 ACE），Linux `0600`。**长期有效的码就是一份长期凭证**，
不能是 Everyone 可读的普通文件，也不允许放进仓库、exe 同目录或任何共享目录。

## 4. 冲突：`PAIR_CODE_TAKEN`，绝不静默换码

两台**在线**被控端用同一个码时，后注册的那台拿到：

```
ERROR code=PAIR_CODE_TAKEN message="配对码 123456 已被另一台在线被控端占用"
```

宿主据此打印一行人能看懂的提示，**退出码 2**：

```
host: 自设配对码 123456 已被另一台**在线**被控端占用（服务端 PAIR_CODE_TAKEN）。
host: 换一个码重试：--pair-code <码>（6–64 位，字符不限，不能用 @）；查看本机保存的位置：<path>
host: 本次启动已终止，没有注册，也不会改成随机码。
```

判据是「这个码映射到的 `device_id` 是不是自己」，不是「码在不在表里」：
同一台机器重启、重连、心跳恢复都会重新注册一次，把自己判成冲突会让用户"第一次能用，之后再也连不上"。

设备心跳超时被 `Sweep` 清掉后，它的码也随之释放：冲突只针对**在线**被控端。
代价是：抢一个码不需要一直占着那台机器（见 §5 第 5 条）。

## 5. 安全口径（必须读完再用）

**自设码 = 长期凭证。** 以前随机码的风险窗口是一个 TTL + 一次使用；现在没有窗口。

1. **建议只在「自己的机器 + 自己的服务器」场景使用**：家用/独占的信令服务、自己的被控端。
   公共信令服务器上给多台机器设短数字码，等于在 10⁶ 的空间里长期摆着一个固定目标
   （服务端的单来源失败限流默认 10 次/分钟，能挡住单人扫，但挡不住长期、多来源的慢磨）。
2. **泄漏后的处置就是改码重连**：`--pair-code <新码>` 重启被控端，旧码在服务端立即失效。
   已经建立好的会话不会被踢掉 —— 换码换的是"入场券"，不是断开现有连接。
3. **码不是一次性**：任何拿到这个码的人都能 `lookup` 到该设备的候选地址与 `session_pin`，
   并可以尝试连接。这是"一直用"的必然代价，不是缺陷。
4. **服务端不再有随机码这条路径**：没有开关能把它加回来（`-pair-code-source` / `-pair-code-ttl`
   这两个临时 knob 已随随机码一起删除）。要恢复"服务器发码"，等于回退 schema_rev 19。
5. **冲突只针对在线被控端**（见 §4）：码可以被另一台机器在离线窗口内接管。
   需要独占时，别让那台机器掉线太久。
6. **注入授权策略没有变**：宿主 CLI 默认**拒绝**远程注入（要 `--allow-input`；桌面壳恒定传），
   Windows 宿主沿用既有默认（未给 `--no-input` 即允许）。本条只决定"码怎么来、活多久"，
   不参与任何注入授权判断。

## 6. 升级顺序（写死）

**服务端与所有被控端必须同批升级。**

- 先升服务端：旧被控端（不带 `pair_code` 注册）会收到 `PAIR_CODE_REQUIRED`，宿主打一句
  "走信令必须自设配对码"后退出。这是**有意**的明确失败，不是回归 —— 老被控端本来就没有"用户自设的码"这个概念。
- 先升被控端：新宿主注册时会带 `pair_code`，旧服务端（schema_rev ≤ 18）认得这个字段
  （rev 17 起就在），所以这一步是**兼容**的，可以先做。
- 因此推荐的批处理顺序是：**先升级被控端并设好码 → 再升级服务端**。
  这样升级窗口里没有任何一台机器处于"注册不了"的状态。

## 7. 服务端实现要点（给维护者）

- `registry.RegisterRequest.PairCode` **必填**；`Register` 的第一件事就是校验它，
  且刻意在 `bindIdentity` 之前 —— 被拒的注册不该在 TOFU 库里留下身份绑定。
- 冲突、格式错、无码三条分支都在 `Register` 里，错误码分别是
  `PAIR_CODE_TAKEN` / `PAIR_CODE_INVALID` / `PAIR_CODE_REQUIRED`。
- 码没有到期时间：`deviceState` 不再有 `codeExpires`，`Sweep` 只按设备心跳清理
  （设备离线时码跟着释放）。协议里的 `expires_at_ms` 恒为 0（0 = 无到期）。
- `register_reply` **没有** `pair_code` 字段（rev 19 从 schema 删除）。
- 服务端日志只打来源：`register device=… code_source=preset`。**码值不进日志**
  （secret 门禁也拦这种写法）。

### 7.1 指纹（sha8）的日志口径（2026-12-18，R-13）

6 位码只有 10^6 种，而「规范化后 SHA-256 的前 4 字节」= 32 位摘要，**可以离线穷举还原成码**。
所以三端同一个口径：**任何路径默认都不打指纹**，只有显式打开开关的进程才在**失败之后**打。

| 端 | 成功路径 | 失败路径（默认） | 失败路径（开关打开） | 开关 |
|---|---|---|---|---|
| 宿主 | `srp_require_code canonical_len=N` | `srp_failed code=… reason=…` | `srp_require_code_failed canonical_len=N sha8=… outcome=…` | `--log-code-digest`（默认关） |
| 信令 | 不打 | `*_failed code=… retry_after_ms=… code_len=N` | 同一行多一列 `code_sha8=…` | `--log-code-digest`（默认关） |
| Android | `srp_code canonical_len=N` | `srp_code_failed canonical_len=N result=…` | 无（**能力已删除**） | 无 |

- 失败路径也要**默认关**的原因：失败日志里最常见的 `PAIR_CODE_TAKEN` / `RATE_LIMITED`
  打的恰好是**正确码**的指纹，等于把码泄进了日志。
- Android 侧没有"临时开一下"的入口（不像宿主的 flag），所以不留这条路径：失败日志给长度与
  原因就够定位；真要跨端比口令规范化口径，用宿主/信令那个开关去复现。
- 需要跨端对照时（`AUTH_FAILED` 到底是不是"规范化没统一"），临时开开关重启再复现：
  两端 sha8 不相等 = 规范化不一致；相等 = 对端真给了别的码。
- 长度（`canonical_len` / `code_len`）不是秘密，任何路径都可以打；它已经能区分大部分
  规范化差异。

## 8. 验证

```bash
# 服务端：无码被拒且无残留 / 带码成功 / 回执无码字段 / 冲突 / 长期有效 / 改码
cd server/signaling && go test ./... -count=1

# 协议生成物
python protocol/codegen/gen.py --check

# 原生：设置文件的缺失/损坏/格式/清除
cmake --build <build> && ctest --test-dir <build> -R host_settings --output-on-failure

# 端到端：真服务端 + 真宿主（注册成功 / 冲突 exit=2 / 重启沿用 / 改码 / 损坏 exit=2 / 清除后 exit=2）
bash tools/test/e2e/pair-code-preset-e2e.sh
```
