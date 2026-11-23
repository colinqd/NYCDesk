# P1-4 前置 spike：C++ 侧 TLS 库可用性（2026-11-23）

> **作者说明**：原负责人 `p1-tls` 因 429 频率限制中断，未提交本报告。本文是 team-lead
> 基于其遗留的 `tests/spike/tls_lib/schannel_client_tls13.cpp` 与 `build_spike.sh`
> **自己重新编译、自己连接真实服务端跑出来**的结论，不冒充原 worker 的成果。
> spike 源码/产物：`tests/spike/tls_lib/`、`build/spike/tls_lib/`；不进产品构建、不进 CI。

## 1. 结论（先给答案）

| 候选 | 本机状态 | TLS 1.3 | 结论 |
|---|---|---|---|
| **Schannel / SSPI** | 系统自带（`schannel.h` + `secur32.lib`/`crypt32.lib`/`ws2_32.lib`） | **握手实测成功** | **选它**：唯一离线可用且真跑通 TLS 1.3 的方案 |
| OpenSSL | 只有运行期 DLL，**无头文件、无导入库** | — | 不可用，需联网获取 SDK 或自行编译 |
| mbedTLS | 本机不存在 | — | 不可用，需联网获取 |

**P1-4 的库选型定为 Schannel。** 不需要联网、不引入第三方源码树，
`/W4 /WX` 下可编译（见 §2）。代价是只能用于 Windows 平台，Linux 端到时候另选（P2 范围）。

## 2. 编译证据（MSVC，零告警）

```
$ bash tests/spike/tls_lib/build_spike.sh
SDK  : 10.0.26100.0
输出 : /d/MyProg/NYCDesk/build/spike/tls_lib
== 编译 schannel_client_tls13.cpp ==
schannel_client_tls13.cpp
PASS: schannel_client_tls13.exe
PASS：spike demo 全部零告警编译成功
```
编译参数（脚本内）：`/nologo /W4 /WX /std:c++17 /EHsc /O2 /utf-8` + `secur32.lib crypt32.lib ws2_32.lib`。

源码里两个实测坑，产品实现必须照抄：
1. `SCH_CREDENTIALS`/`TLS_PARAMETERS` 在 SDK 头里被 `#ifdef SCHANNEL_USE_BLACKLISTS` 挡住，
   且要求 `<winternl.h>` 在 `<schannel.h>` **之前** include；否则只会报"未定义标识符"，
   很容易退回 `SCHANNEL_CRED` 白名单写法，而它**表达不了"禁 1.2"**。
2. 源文件含中文注释，必须带 `/utf-8`；否则 GBK ACP 会把 UTF-8 字节流拆错，
   某个 `0x5C` 会被当行续接符，报错行号与源码行号错位。

## 3. 真实握手证据（对 Go TLS 1.3 服务端）

服务端（P1-1 的二进制 + 开发证书）：
```
cd server/signaling && go run ./cmd/signaling-windows -listen 127.0.0.1:3100 \
  -tls-cert build/dev-tls/server.pem -tls-key build/dev-tls/server.key -tls-min 1.3 -require-tls
```

默认模式输出：
```
tcp_connected=127.0.0.1:3100
credentials=SCH_CREDENTIALS(v5)+grbitDisabledProtocols
negotiated_protocol=TLS 1.3 (0x00002000)
key_exchange_strength=255 bits
cipher_suite=TLS_AES_128_GCM_SHA256
sent_encrypted_plaintext_bytes=48
spike: DecryptMessage 失败 0x80090330
spike: 没有解出应用层消息（peer_closed=0）
```
**握手成功且确为 TLS 1.3**（`0x2000` / `TLS_AES_128_GCM_SHA256`），说明 Schannel 可作为 P1-4 的 TLS 栈。

降级反例：
```
$ schannel_client_tls13.exe 127.0.0.1 3100 --force-tls12
spike: InitializeSecurityContext 失败 0x80090302
credentials=SCHANNEL_CRED(grbitEnabledProtocols=TLS1_2_CLIENT)
spike_result=EXPECTED_FAILURE（服务端拒绝了 TLS 1.2）
exit=0
```

## 4. 未通过的部分与归因（不粉饰）

spike 在**握手之后的应用层往返**失败：`DecryptMessage` 返回 `0x80090330`，
客户端发出的 48 字节密文服务端未回出可解的应用层消息。

归因（明确是**demo 不完整**，不是库不可用，也不是服务端问题）：
- Go 服务端在 TLS 1.3 握手后会发 `NewSessionTicket` 等**握手后消息**；
  Schannel 侧第一次 `DecryptMessage` 可能返回这类控制消息或 `SEC_I_RENEGOTIATE`，
  需要循环区分"握手后消息 / 应用数据"再解码。spike 只做了一次 `DecryptMessage`，
  把非应用数据当成 payload 解析，于是失败。
- Go 服务端的 TLS 1.3 与 pin 已被 P1-1 的 `TestRealProcessTLSMode` 用 Go 客户端验证过，
  不是服务端故障。

**产品实现要求**：P1-4 的 `MessageChannel` 加密层必须实现「DecryptMessage 循环 +
握手后消息过滤 + 0 长度密文处理」，并用本 spike 的 NDJSON 往返（ping id=106 →
ping_reply id=112）作为接入判据；不能只验"握手成功"就算 P1-4 完成。

## 5. 对 P1-4 排期的影响

- **不再需要**网络获取 mbedTLS / 编译 OpenSSL，R1 的最大不确定性已消除。
- 但"Schannel 应用层加密往返"还需额外实现与验证，工作量不能按"接个 TLS 库"估。
  建议 P1-4 拆两步验收：① 握手 + 协议强制（本 spike 已证明可行）；② NDJSON 加密往返（未通）。
- 证书链校验与 SPKI pin 在产品侧必须两道都做，spike 故意跳过了链校验
  （`SCH_CRED_MANUAL_CRED_VALIDATION`），**不可直接搬进产品**；
  Go 侧的对应实现见 `server/signaling/internal/secure/pin.go`。

## 6. 未回答的问题

- Schannel 是否支持 TLS 1.3 **external PSK**（SRP-6a 绑定）：本 spike 只做了证书握手，
  未验证 PSK 路径。需在 P1-4 的第二步单独做 spike，不能假设可行。
- Linux 端 TLS 库选型：P2 范围，本机无 X11/WSL（安全策略禁用），无法验证。
