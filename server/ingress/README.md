# 入口分流器（muxd）

公网 `8443` 上的第一跳：一个端口同时承载**信令**、**会话隧道**与**中继**。

```
                 ┌─ 首字节 != 0x16 ─────────────────────► 中继     127.0.0.1:9444
对方 ──► 8443 ──┼─ TLS 且 SNI 以 -sni-prefix 开头 ─────► 会话隧道 127.0.0.1:9477
                 └─ 其余 TLS ──────────────────────────► 信令     127.0.0.1:9443
```

## 为什么它在这个仓库里

线上 8443 一直跑着一个叫 `muxd` 的二进制，但**源码不在仓库里**：不可重建，也没有中继入口。
中继服务（`server/signaling/cmd/relay`）与它的单元文件早就写好了，却因为没有入口而永远挂不上去；
表现是蜂窝网络下的主控端拿到被控端的局域网候选、直连必然超时，而服务端日志只有 `relay=off`。

本目录是那份二进制的可重建实现：同一组参数（`-listen/-signaling/-tunnel/-sni-prefix`）
加一个 `-relay`，同一套分流规则，同一种日志口味（`route=…`）。

## 运行

```bash
go build ./cmd/muxd
./muxd -listen 0.0.0.0:8443 \
       -signaling 127.0.0.1:9443 \
       -tunnel 127.0.0.1:9477 -sni-prefix nycdesk-tunnel. \
       -relay 127.0.0.1:9444
# event=muxd_ready listen=0.0.0.0:8443 signaling=... tunnel=... relay=... sni_prefix="..."
```

每条连接一行：`event=muxd_route route=signaling|tunnel|relay reason=… sni=… remote=… backend=…`。
拒绝时：`event=muxd_reject reason=backend_unconfigured|backend_dial|no_first_byte …`。

## 纪律

- **只搬字节**：不终止 TLS、不解析会话协议、不读票据。被完全拿下也读不到任何会话内容。
- **顺序不可反**：先看首字节再解析 TLS（TLS 记录恒以 `0x16` 开头，中继前导以 `'N'` 开头）。
  反了的表现是"授权拿到了、连上就被踢"，看起来像票据问题。
- **分流读走的字节必须先写回后端**：少了这一段，后端看到的 ClientHello/前导缺一个开头。

部署与回滚：`docs/ingress.md`。分流规则与信任边界的背景：`docs/relay.md`。

## 测试

```bash
go test ./... -count=1
```

覆盖：首字节判定、SNI 解析（含跨记录分片、无 SNI、真 `crypto/tls` hello）、三条路由到达
各自后端且字节双向贯通、无 `-relay` 时中继被拒且留 reason、`route=` 三行日志。
