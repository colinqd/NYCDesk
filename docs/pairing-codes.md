# 配对码：默认随机码，可选"被控端自设、长期有效"

本文只讲**配对码**这一条链路：谁生成、活多久、怎么失效、冲突怎么报。协议字段见
`protocol/schema/protocol.toml` 的 `signaling.register.pair_code`（schema_rev 17），
服务端部署开关见 `docs/signaling-deploy-runbook.md` §11。

## 1. 默认行为没有变

不传 `--pair-code` 时一切照旧：

| 项 | 值 |
|---|---|
| 谁生成 | 信令服务器（`registry.GeneratePairCode`，均匀 6 位十进制） |
| 有效期 | 默认 10 分钟（`-pair-code-ttl`，可被运维改成 0） |
| 用几次 | **一次**：`lookup` 成功即销毁，第二次必然 `PAIR_CODE_INVALID` |
| 重连 | 每次注册都换一个新码，用户要去被控端控制台重读 |

这条路径是老客户端/老宿主唯一走过的路，本功能**一个字节都没动它**：
`tests/native`、`server/signaling/internal/registry/pair_code_preset_test.go`
里的 `TestRandomPairCodeStaysOneShotWithoutPreset`、以及端到端脚本第 6 组场景都在钉这一点。

## 2. 自设码：`--pair-code <6 位数字>`

```bash
# 自己定一个码：长期有效，直到下次改码
nycdesk_host --via-signaling signal.example.com:3000 --tls-pin <64 hex> \
             --listen 0.0.0.0:24800 --serve --pair-code 123456

# 改码 = 用新码重启（旧码在服务端**立即**作废）
nycdesk_host ... --pair-code 654321

# 回到随机码：清掉本机保存的自设码
nycdesk_host --reset-pair-code
```

语义：

- **长期有效**：不随服务端 TTL 过期，也不因一次 `lookup` 被消费。主控端可以反复用同一个码连接。
- **到下次修改为止**：再次以新码启动（或将来用设置界面改码）后，旧码在服务端立即删除；
  同一台被控端重复注册**自己的**码（重连、心跳恢复、改监听参数）是成功，不是冲突。
- **跨重启保留**：码保存在被控端本机的设置文件里，下次**不传** `--pair-code` 时直接用它。
  不给 `--settings-file` 时位置是：
  - Windows：`%LOCALAPPDATA%\NYCDesk\host-settings.json`
  - Linux：`$XDG_CONFIG_HOME/nycdesk/host-settings.json`，没有该变量则 `~/.config/nycdesk/host-settings.json`
- **格式**：6 位十进制数字。**不放宽到 6–12 位**是刻意的：主控端（Android 与桌面壳）的输入框
  与 SRP 口令都按 6 位设计，服务端放长只会产出用户打不进去的码 —— 那不是更安全，是永远连不上。

## 3. 文件权限与"读不出来"的行为

| 情况 | 行为 |
|---|---|
| 文件不存在 | 静默走随机码（= 没设过，老行为） |
| 文件损坏 / 版本不认识 / `pair_code` 不是 6 位数字 | **大声告警**（stderr 两行 + `pair_code_settings=unreadable`），回到随机码 |
| 写失败（例如目录不可写、盘不是 NTFS） | 码**本次仍然生效**（服务端已确认），但打 `pair_code_persist=failed` 并说明"重启后会回到随机码" |

权限：写入走 `crypto::WriteFileAtomically` —— Windows 显式 DACL（本用户 FULL、SYSTEM FULL、
Administrators 只读，且禁止继承父目录 ACE），Linux `0600`。**长期有效的码就是一份长期凭证**，
不能是 Everyone 可读的普通文件，也不允许放进仓库、exe 同目录或任何共享目录。

## 4. 冲突：`PAIR_CODE_TAKEN`，绝不静默降级

两台**在线**被控端用同一个自设码时，后注册的那台拿到：

```
ERROR code=PAIR_CODE_TAKEN message="配对码 123456 已被另一台在线被控端占用"
```

宿主据此打印一行人能看懂的提示，**退出码 2**，并且**不会**改随机码：

```
host: 自设配对码 123456 已被另一台**在线**被控端占用（服务端 PAIR_CODE_TAKEN）。
host: 换一个码重试：--pair-code <6 位数字>；查看本机保存的位置：<path>
host: 本次启动已终止，没有注册，也不会改成随机码。
```

为什么不允许降级：降级之后用户以为自设码生效了，而主控端输进去的却是另一个码，
表现就是"连不上，且没有任何线索"——这正是本功能要消灭的体验。

判据是「这个码映射到的 `device_id` 是不是自己」，不是「码在不在表里」：
同一台机器重启、重连、心跳恢复都会重新注册一次，把自己判成冲突会让用户"第一次能用，之后再也连不上"。

设备心跳超时被 `Sweep` 清掉后，它的码也随之释放：冲突只针对**在线**被控端。
离线设备永久占住一个用户想用的码，会让"换一台机器继续用这个码"变成不可能。
（代价写在 §5：这也意味着抢码不需要**一直**占着那台机器。）

## 5. 安全口径（必须读完再用）

**自设码 = 长期凭证。** 随机码的风险窗口是一个 TTL（默认 10 分钟）+ 一次使用；自设码没有窗口。

1. **默认仍然走随机码**。不传 `--pair-code` 的用户不受任何影响。
2. 自设码建议只在「自己的机器 + 自己的服务器」场景使用：家用/独占的信令服务、自己的被控端。
   公共信令服务器上给多台机器设短数字码，等于在 10⁶ 的空间里长期摆着一个固定目标
   （服务端的单来源失败限流默认 10 次/分钟，能挡住单人扫，但挡不住长期、多来源的慢磨）。
3. **泄漏后的处置就是改码重连**：`--pair-code <新码>` 重启被控端，旧码在服务端立即失效。
   注意已经建立好的会话不会被踢掉 —— 换码换的是"入场券"，不是断开现有连接。
4. **码不再一次性**：任何拿到这个码的人都能 `lookup` 到该设备的候选地址与 `session_pin`，
   并可以尝试连接。这是"一直用"的必然代价，不是缺陷。
5. **冲突只针对在线被控端**（见 §4）：码可以被另一台机器在离线窗口内接管。
   需要独占时，别让那台机器掉线太久。
6. **注入授权策略没有变**：Linux 宿主默认**拒绝**远程注入（要 `--allow-input`），
   Windows 宿主沿用既有默认（未给 `--no-input` 即允许）。本功能只决定"码怎么来、活多久"，
   不参与任何注入授权判断。

## 6. 服务端实现要点（给维护者）

- `registry.RegisterRequest.PairCode` 非空即自设码；`deviceState.codePersistent` 一位同时表达
  "不随 TTL 过期"与"不被一次 lookup 消费"（`--pair-code-ttl=0` 只关前者）。
- 冲突、格式错、重复注册三条分支都在 `Register` 里，错误码分别是
  `PAIR_CODE_TAKEN` / `PAIR_CODE_INVALID` / 成功。
- `Sweep` 不需要为自设码加特例：`codeExpired` 对零值截止时间返回 false，
  设备在线时码不会被扫掉；设备离线被清理时码跟着释放（§4 的语义）。
- 服务端日志只打来源：`register device=… code_source=preset|random`。**码值不进日志**
  （secret 门禁也拦这种写法）。

## 7. 验证

```bash
# 服务端：冲突 / 长期有效 / 一次性回归
cd server/signaling && go test ./... -count=1

# 原生：设置文件的缺失/损坏/格式/清除
cmake --build <build> && ctest --test-dir <build> -R host_settings --output-on-failure

# 端到端：真服务端 + 真宿主（TTL 5s，跨 TTL 仍有效；冲突 exit=2；重启沿用；损坏告警；清除后随机）
bash tools/test/e2e/pair-code-preset-e2e.sh
```
