# W1.6 请求：schema v4 需要收编的两处 connect/relay 字段

> 提出：W1.6（2026-11-24）｜状态：**待 schema owner 裁定**｜影响：`protocol/schema/protocol.toml` → `python protocol/codegen/gen.py`

## 1. `connect`(103) 缺少请求方 `pub_key`

任务卡 W1.6 要求「connect(103) 增加请求方 `pub_key` 校验（TOFU；不一致 → `AUTH_FAILED`）」，实施方案 §3.4 的伪代码也是 `Connect(deviceID, pubKey, session)`。但 schema rev=3 的 `[signaling.connect.fields]` 只有 `session_id` / `device_id` / `remote_addr`（`device_id` 是**目标设备**），没有请求方身份与公钥。

本卡允许写面是 `server/signaling/{internal/app,internal/registry,internal/wire,test,cmd/signtool}/**`，不含 `protocol/**`，所以没有改 schema，也没有手改任何生成物。过渡实现：

- `internal/app/server.go` 的 `connectRequest` 在生成结构体上多解一个**可选**字段：

```go
type connectRequest struct {
    protocol.SignalingConnect
    PubKey []byte `json:"pub_key,omitempty"`
}
```

- `registry.ConnectWithPeer` 的规则：`pub_key` 非空 → 请求方必须已注册且公钥与注册值逐字节一致，否则 `AUTH_FAILED`；未注册连接声明公钥 → `AUTH_FAILED`；不声明 → 放行（旧客户端兼容）。

**请求**：在 v4 里给 `[signaling.connect.fields]` 增加 `pub_key`（bytes，可选），并决定是否同时增加请求方 `device_id`（当前请求方身份取自"同连接上是否 register 过"）。收编后删除 `connectRequest`，避免出现"schema 之外的第二份定义"。

## 2. `relay`(105) 的方向

schema 里 `[signaling.relay] direction = "server_to_client"`，body 必填 `addr`/`port`/`token`。任务卡要求「`app.Serve` 增 `MsgSignalingRelay`(105) 分支」且「relay 分支可达」，意味着客户端必须能**发起**中继申请。当前实现只从入站 105 读 `session_id`（`relayRequest`），授权 body 由服务器填充后推给双方：

- 已注册的两端都收到 105；
- 请求方保证收到（即使尚未入会）。

**请求**：把 `direction` 改为 `"both"`，并把 `addr`/`port`/`token` 标注为"服务器填充，客户端申请时可省略"；或者新增一条 `relay_request` 消息。二者取其一，避免"客户端发一条必填字段永远填不全的消息"。

## 3. 已避免的坑（供 schema owner 参考）

- 生成物零改动：`protocol/gen/**`、`*_gen.go`、`*_gen.hpp`、`*_gen.dart` 的 `git status` 是干净的。
- 无静默降级：声明公钥就对不上就拒绝，没有"校验失败当没看见"的分支。
- wire 兼容：`connectRequest` 嵌入了生成结构体，未知字段在旧服务器上会被忽略，新旧客户端互通不受影响。
