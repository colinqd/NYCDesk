// Package stun 是 RFC 5389 的**最小**响应器：只认 Binding Request，只回 XOR-MAPPED-ADDRESS
// （以及 RFC 5780 的 OTHER-ADDRESS）。
//
// 为什么用标准 STUN 而不是自造一条"服务器回显来源"的消息（这是我被推翻的第一版设计）：
//   - 自造消息要自己维护三端解析、版本演进与互操作测试，而这条需求（NAT 前面的端点是哪个
//     ip:port）正是 STUN 存在的理由；
//   - NAT 类型判定（RFC 5780）必须能往**多个目标**发包再比较映射，标准里有现成的属性
//     （OTHER-ADDRESS）与流程；自造协议会把这件事变成只有我们自己懂的方言。
//
// 明确**不做**的事（写下来是为了让下一轮不要在这里加需求）：
//   - 不实现 TURN（分配/刷新/Data 指示都不在）—— 中继是 hbbr 那一侧（NYCD-145）的事；
//   - 不做认证（没有 MESSAGE-INTEGRITY）：本服务的输出对任何能发包的人都是"你自己的
//     公网地址"，不是凭据；
//   - 不校验 UNKNOWN-ATTRIBUTES（不区分 comprehension-required）：最小实现只服务一种请求。
package stun

import (
	"encoding/binary"
	"net"
)

const (
	// MagicCookie 是 RFC 5389 固定的 0x2112A442；它是"这确实是 STUN"的唯一判据
	// （没有它，任何 20 字节以上的 UDP 垃圾都会被当成请求）。
	MagicCookie uint32 = 0x2112A442
	// TypeBindingRequest / TypeBindingSuccess 是消息类型（高 2 位已是 0）。
	TypeBindingRequest uint16 = 0x0001
	TypeBindingSuccess uint16 = 0x0101

	headerSize = 20
	// attrXorMappedAddress 是客户端真正会读的那一个属性（RFC 5389 §15.2）。
	attrXorMappedAddress uint16 = 0x0020
	// attrOtherAddress 是 RFC 5780 的扩展：告诉客户端"换这个目标再问一次"，
	// 用它比较两次的映射端口是否相同，就是 NAT 映射行为的判据。
	attrOtherAddress uint16 = 0x802C
	// familyIPv4 是 XOR-MAPPED-ADDRESS 的地址族字节（IPv6 = 0x02，本实现不支持）。
	familyIPv4 = 0x01
)

// BindingSuccess 把一条 Binding Request 变成 Binding Success Response。
//
// from 是服务器看到的来源（客户端实际的公网映射）；other 非 nil 时附上 OTHER-ADDRESS
// （同 IP、另一个端口），客户端据此做 RFC 5780 的映射行为测试。other 为 nil 表示本服务
// 只有一个端口可用 —— 客户端会拿到 Unknown 的映射行为，但地址本身照常可用。
//
// ok=false 表示这条数据报不是一条合法的 Binding Request（扫描器、上一次会话的残留、
// 被截断的包）：**不回**任何东西，避免这个端口变成反射放大器。
func BindingSuccess(datagram []byte, from *net.UDPAddr, other *net.UDPAddr) ([]byte, bool) {
	if len(datagram) < headerSize || from == nil {
		return nil, false
	}
	// 高 2 位必须为 0（RFC 5389 §6：消息类型的前两位是 0）。
	if datagram[0]&0xC0 != 0 {
		return nil, false
	}
	messageType := binary.BigEndian.Uint16(datagram[0:2])
	if messageType != TypeBindingRequest {
		return nil, false
	}
	if binary.BigEndian.Uint32(datagram[4:8]) != MagicCookie {
		return nil, false
	}
	length := int(binary.BigEndian.Uint16(datagram[2:4]))
	// length 必须 4 字节对齐且不越界：不校验就会读到最后一条数据报之外的字节。
	if length%4 != 0 || headerSize+length > len(datagram) {
		return nil, false
	}

	ip4 := from.IP.To4()
	if ip4 == nil {
		// 本服务只支持 IPv4 映射（家宽无全局 IPv6 是任务书里的现场事实）。
		return nil, false
	}

	response := make([]byte, headerSize, 128)
	binary.BigEndian.PutUint16(response[0:2], TypeBindingSuccess)
	binary.BigEndian.PutUint32(response[4:8], MagicCookie)
	// 事务 ID 原样回显（请求的 8..20 字节）；客户端按它匹配回包。
	copy(response[8:20], datagram[8:20])

	response = appendXorMappedAddress(response, ip4, uint16(from.Port))

	if other != nil {
		if other4 := other.IP.To4(); other4 != nil {
			// OTHER-ADDRESS 用 **MAPPED-ADDRESS 的格式**（不异或），见 RFC 5780 §6.2。
			response = appendAddress(response, attrOtherAddress, other4, uint16(other.Port))
		}
	}
	binary.BigEndian.PutUint16(response[2:4], uint16(len(response)-headerSize))
	return response, true
}

// appendXorMappedAddress 追加 XOR-MAPPED-ADDRESS：端口与地址都按 magic cookie 异或，
// 这样中间设备不会把它当成合法的私有地址改掉（RFC 5389 §15.2 的全部理由）。
func appendXorMappedAddress(dst []byte, ip4 net.IP, port uint16) []byte {
	xorPort := port ^ uint16(MagicCookie>>16)
	xorIP := make(net.IP, 4)
	cookie := make([]byte, 4)
	binary.BigEndian.PutUint32(cookie, MagicCookie)
	for index := 0; index < 4; index++ {
		xorIP[index] = ip4[index] ^ cookie[index]
	}
	return appendAddress(dst, attrXorMappedAddress, xorIP, xorPort)
}

// appendAddress 追加一个 MAPPED-ADDRESS 形状的属性（RFC 5389 §15.1）：
//
//	type(2) length(2) reserved(1)=0 family(1) port(2) address(4)
//
// 注意 reserved 占一个字节、family 紧跟其后 —— 把它俩写反是本实现第一版的实际错误，
// 表现是"服务端回了包、客户端解析不出地址"，而 RFC 5769 的样例向量一比对就暴露了。
func appendAddress(dst []byte, attrType uint16, ip net.IP, port uint16) []byte {
	var body [12]byte
	binary.BigEndian.PutUint16(body[0:2], attrType)
	binary.BigEndian.PutUint16(body[2:4], 8) // 属性值的长度：族 1 + 端口 2 + 地址 4
	body[4] = 0                              // reserved
	body[5] = familyIPv4
	binary.BigEndian.PutUint16(body[6:8], port)
	copy(body[8:12], ip.To4())
	dst = append(dst, body[:]...)
	return dst
}

// DecodeXorMappedAddress 从一条 Binding Success Response 里取出映射地址。
//
// 它存在的理由不是"完整性"，而是**测试与被测对象不能同源**：服务端用
// BindingSuccess 编码，客户端用这个函数解码，两边各自独立实现，写歪一处立刻红。
func DecodeXorMappedAddress(datagram []byte) (*net.UDPAddr, bool) {
	if len(datagram) < headerSize || binary.BigEndian.Uint32(datagram[4:8]) != MagicCookie {
		return nil, false
	}
	length := int(binary.BigEndian.Uint16(datagram[2:4]))
	if headerSize+length > len(datagram) {
		return nil, false
	}
	offset := headerSize
	cookie := make([]byte, 4)
	binary.BigEndian.PutUint32(cookie, MagicCookie)
	for offset+4 <= headerSize+length {
		attrType := binary.BigEndian.Uint16(datagram[offset : offset+2])
		attrLen := int(binary.BigEndian.Uint16(datagram[offset+2 : offset+4]))
		body := offset + 4
		if body+attrLen > headerSize+length {
			return nil, false
		}
		if attrType == attrXorMappedAddress && attrLen >= 8 && datagram[body+1] == familyIPv4 {
			port := binary.BigEndian.Uint16(datagram[body+2:body+4]) ^ uint16(MagicCookie>>16)
			ip := make(net.IP, 4)
			for index := 0; index < 4; index++ {
				ip[index] = datagram[body+4+index] ^ cookie[index]
			}
			return &net.UDPAddr{IP: ip, Port: int(port)}, true
		}
		offset = body + attrLen
		// 属性长度按 4 字节对齐补齐（RFC 5389 §15）。
		if remainder := attrLen % 4; remainder != 0 {
			offset += 4 - remainder
		}
	}
	return nil, false
}
