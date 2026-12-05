// Package muxd 是公网 8443 入口的分流器：一个端口同时承载信令、会话隧道与中继。
//
// 为什么需要它（2026-12-04，NYCD-145）：生产上 8443 是一个叫 muxd 的静态 Go 二进制，
// 但**仓库里没有它的源码**——它不可从仓库重建，而且没有中继入口，于是中继永远挂不上去。
// 这个包就是那份二进制的可重建实现：同一组参数、同一条分流规则、同一种日志口味。
//
// 分流规则（顺序不能反，见 docs/relay.md §7）：
//
//	首字节 != 0x16          → 中继（中继前导是明文一行 "NYCDESK-RELAY/1 …"）
//	首字节 == 0x16 且 SNI 命中 -sni-prefix → 会话隧道
//	其余 TLS                → 信令
//
// 为什么必须**先看首字节再解析 TLS**：TLS 记录的 content type 恒为 0x16，而中继前导的
// 首字节是 'N'（0x4E）。把这个顺序写反，中继流量会作为"不是 TLS"被丢给信令后端，
// 表现是"授权拿到了，连上就被踢"——那种失败看起来像票据问题，实际是入口分流错了。
//
// 本包只搬字节：不终止 TLS、不解析会话协议、不读中继票据。它看得见的是"谁的连接、
// 走哪条后端、多久"，看不见任何会话内容。
package muxd

import (
	"errors"
	"fmt"
	"net"
	"strings"
	"time"
)

// 首字节判定用的常量。0x16 是 TLS 记录的 Handshake content type。
const (
	tlsHandshakeRecord = 0x16
	// 单条连接读分流所需的字节上限：正常 ClientHello < 4 KiB，留 8 倍余量给分片与
	// 带大扩展的客户端（后量子密钥共享能让 hello 到 2 KiB 以上）。
	maxHelloBytes = 32 << 10
)

// Route 是一条连接被送去的后端。日志与测试都按这些名字读，改名等于改契约。
type Route string

const (
	RouteSignaling Route = "signaling"
	RouteTunnel    Route = "tunnel"
	RouteRelay     Route = "relay"
)

// Decision 是"这条连接往哪走"的结论，以及**为什么**（日志里要能复核）。
type Decision struct {
	Route  Route
	SNI    string
	Reason string // 人读的原因：first_byte_relay / sni_prefix / sni_absent / ...
	// Head 是已经读走、但属于这条连接本身的字节。分流之后必须先原样写进后端，
	// 否则后端的 TLS/前导握手会缺一个开头——那种失败在下游看起来像"协议不对"。
	Head []byte
}

// Choose 只看首字节：不是 0x16 就一定是中继前导。
//
// 分开返回一个"是否已判定"的布尔，是因为调用方要靠它决定"还要不要继续读 ClientHello"。
func ChooseByFirstByte(b []byte) (Decision, bool) {
	if len(b) == 0 {
		return Decision{}, false
	}
	if b[0] != tlsHandshakeRecord {
		return Decision{Route: RouteRelay, Reason: "first_byte_relay", Head: b}, true
	}
	return Decision{}, false
}

// ChooseBySNI 在首字节是 0x16 之后决定走隧道还是信令。
//
// sniPrefix 为空 = 本入口没有配置隧道后端，一律走信令（这是"只装了信令"的最小部署）。
// 解析失败一律走信令：一个畸形的 ClientHello 里也没有"隧道"可谈，而信令后端会用自己的
// TLS 栈给出一个准确的错误；在这里断掉只会让下游的日志少一行原因。
func ChooseBySNI(b []byte, sniPrefix string) Decision {
	sni, err := ParseClientHelloSNI(b)
	if err != nil {
		return Decision{Route: RouteSignaling, Reason: "hello_parse_failed", Head: b}
	}
	if sni == "" {
		return Decision{Route: RouteSignaling, Reason: "sni_absent", Head: b}
	}
	if sniPrefix != "" && strings.HasPrefix(sni, sniPrefix) {
		return Decision{Route: RouteTunnel, SNI: sni, Reason: "sni_prefix", Head: b}
	}
	return Decision{Route: RouteSignaling, SNI: sni, Reason: "sni_other", Head: b}
}

// ParseClientHelloSNI 从一条连接的**开头字节**里取出 SNI。
//
// 只认第一个 TLS 记录里的 ClientHello；hello 被切到多个记录里时继续拼接（浏览器与部分
// 移动网络设备会这么干）。数据不够时返回 errNeedMore，调用方再读一点。
func ParseClientHelloSNI(b []byte) (string, error) {
	hello, err := handshakeBytes(b)
	if err != nil {
		return "", err
	}
	return snIFromHandshake(hello)
}

// errNeedMore 表示"现在的字节还不够下结论"，与"这份字节是错的"必须分开：
// 前者要再读，后者要当场分流，混在一起会让慢客户端被当成畸形客户端。
var errNeedMore = errors.New("muxd: need more bytes")

// handshakeBytes 把 TCP 流开头拼成**一条完整的 ClientHello 消息体**。
func handshakeBytes(b []byte) ([]byte, error) {
	var out []byte
	rest := b
	for {
		if len(rest) < 5 {
			return nil, errNeedMore
		}
		if rest[0] != tlsHandshakeRecord {
			return nil, fmt.Errorf("muxd: 记录类型 %#x 不是 handshake", rest[0])
		}
		recordLen := int(rest[3])<<8 | int(rest[4])
		if recordLen <= 0 || recordLen > maxHelloBytes {
			return nil, fmt.Errorf("muxd: 记录长度 %d 不合理", recordLen)
		}
		if len(rest) < 5+recordLen {
			return nil, errNeedMore
		}
		out = append(out, rest[5:5+recordLen]...)
		rest = rest[5+recordLen:]
		// 够解析第一条 handshake 消息就够了：ClientHello 永远是第一条。
		if len(out) >= 4 {
			msgLen := int(out[1])<<16 | int(out[2])<<8 | int(out[3])
			if len(out) >= 4+msgLen {
				return out[:4+msgLen], nil
			}
		}
		if len(out) > maxHelloBytes {
			return nil, fmt.Errorf("muxd: ClientHello 超过 %d 字节", maxHelloBytes)
		}
	}
}

// snIFromHandshake 按 RFC 8446 §4.1.2 的布局走一遍 ClientHello，取 server_name 扩展。
func snIFromHandshake(h []byte) (string, error) {
	if len(h) < 4 || h[0] != 0x01 {
		return "", errors.New("muxd: 第一条 handshake 不是 ClientHello")
	}
	body := h[4:]
	// legacy_version(2) + random(32)
	if len(body) < 34 {
		return "", errNeedMore
	}
	body = body[34:]
	// legacy_session_id<0..32>
	if len(body) < 1 {
		return "", errNeedMore
	}
	sidLen := int(body[0])
	if len(body) < 1+sidLen+2 {
		return "", errNeedMore
	}
	body = body[1+sidLen:]
	// cipher_suites<2..2^16-2>
	csLen := int(body[0])<<8 | int(body[1])
	if len(body) < 2+csLen+1 {
		return "", errNeedMore
	}
	body = body[2+csLen:]
	// legacy_compression_methods<1..2^8-1>
	cmLen := int(body[0])
	if len(body) < 1+cmLen {
		return "", errNeedMore
	}
	body = body[1+cmLen:]
	// extensions<8..2^16-1>：整段缺失是合法的（TLS 1.2 老客户端且无 SNI）
	if len(body) < 2 {
		return "", nil
	}
	extLen := int(body[0])<<8 | int(body[1])
	if len(body) < 2+extLen {
		return "", errNeedMore
	}
	exts := body[2 : 2+extLen]
	for len(exts) >= 4 {
		typ := int(exts[0])<<8 | int(exts[1])
		length := int(exts[2])<<8 | int(exts[3])
		if len(exts) < 4+length {
			return "", errNeedMore
		}
		if typ == 0x0000 {
			return serverNameFromExtension(exts[4 : 4+length])
		}
		exts = exts[4+length:]
	}
	return "", nil
}

// serverNameFromExtension 取 server_name 扩展里第一条 host_name（type=0）。
func serverNameFromExtension(ext []byte) (string, error) {
	if len(ext) < 2 {
		return "", errNeedMore
	}
	listLen := int(ext[0])<<8 | int(ext[1])
	if len(ext) < 2+listLen {
		return "", errNeedMore
	}
	list := ext[2 : 2+listLen]
	for len(list) >= 3 {
		nameType := list[0]
		nameLen := int(list[1])<<8 | int(list[2])
		if len(list) < 3+nameLen {
			return "", errNeedMore
		}
		if nameType == 0 {
			return string(list[3 : 3+nameLen]), nil
		}
		list = list[3+nameLen:]
	}
	return "", nil
}

// Sniff 读够分流所需的字节并给出结论。返回值 head 是**已经读走的字节**（必须写回后端），
// 与 server.go 里的拼接配合。
//
// 只在读不到（超时 / 对端一个字节都没发 / 超过上限）时返回错误：那时没有后端可送，
// 连接直接关掉并留一行 reason。
func Sniff(conn net.Conn, sniPrefix string, timeout time.Duration) (Decision, error) {
	if timeout > 0 {
		_ = conn.SetReadDeadline(time.Now().Add(timeout))
		defer conn.SetReadDeadline(time.Time{})
	}
	buf := make([]byte, 4096)
	var head []byte
	for {
		n, err := conn.Read(buf)
		if n > 0 {
			head = append(head, buf[:n]...)
			if decision, done := ChooseByFirstByte(head); done {
				return decision, nil
			}
			decision, parseErr := chooseOrWait(head, sniPrefix)
			if parseErr == nil {
				return decision, nil
			}
			if !errors.Is(parseErr, errNeedMore) {
				// 首字节像 TLS 但内容不是：交给信令后端，让它的 TLS 栈说出真正的错。
				return Decision{Route: RouteSignaling, Reason: "hello_parse_failed", Head: head}, nil
			}
			if len(head) >= maxHelloBytes {
				return Decision{Route: RouteSignaling, Reason: "hello_too_large", Head: head}, nil
			}
		}
		if err != nil {
			if len(head) == 0 {
				return Decision{}, err
			}
			// 已经读了一些但不足以判定：按首字节分流（是 0x16 就是 TLS → 信令），
			// 绝不把半截字节丢掉——丢了后端看到的就是一条残缺连接。
			if head[0] == tlsHandshakeRecord {
				return Decision{Route: RouteSignaling, Reason: "hello_truncated", Head: head}, nil
			}
			return Decision{Route: RouteRelay, Reason: "first_byte_relay", Head: head}, nil
		}
	}
}

// chooseOrWait 是 Sniff 的小包装：把"还要更多字节"与"解析错了"分开返回。
func chooseOrWait(head []byte, sniPrefix string) (Decision, error) {
	if _, err := handshakeBytes(head); err != nil {
		return Decision{}, err
	}
	return ChooseBySNI(head, sniPrefix), nil
}
