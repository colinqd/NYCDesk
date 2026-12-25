package stun

import (
	"bytes"
	"context"
	"encoding/binary"
	"net"
	"testing"
	"time"
)

// DecodeXorMappedAddress 从一条 Binding Success Response 里取出映射地址。
//
// 它存在的理由不是"完整性"，而是**测试与被测对象不能同源**：服务端用
// BindingSuccess 编码，客户端用这个函数解码，两边各自独立实现，写歪一处立刻红。
func DecodeXorMappedAddress(datagram []byte) (*net.UDPAddr, bool) {
	if len(datagram) < headerSize {
		return nil, false
	}
	length := int(binary.BigEndian.Uint16(datagram[2:4]))
	if headerSize+length > len(datagram) {
		return nil, false
	}
	if binary.BigEndian.Uint32(datagram[4:8]) != MagicCookie {
		return nil, false
	}
	offset := headerSize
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
				ip[index] = datagram[body+4+index] ^ byte(MagicCookie>>uint(24-8*index))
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

// stun_test.go：RFC 5389 最小响应器的证据（NYCD-147）。
//
// 编码一侧对着 **RFC 5769 的样例向量**断言，而不是"用 DecodeXorMappedAddress 解自己
// 刚编出来的东西"——那是检验器与被检对象同源，坏了也绿（CREW 里 NYCD-124 的反面教材）。
// 样例：192.0.2.1:32853 的 XOR-MAPPED-ADDRESS 值必须是 00 01 A1 47 E1 12 A6 43。

// buildBindingRequest 造一条不带任何属性的 Binding Request（20 字节头）。
// 测试里手写而不复用服务端任何函数：请求这一侧本来就该由客户端实现，服务端只认字节。
func buildBindingRequest(transactionID [12]byte) []byte {
	request := make([]byte, headerSize)
	binary.BigEndian.PutUint16(request[0:2], TypeBindingRequest)
	binary.BigEndian.PutUint16(request[2:4], 0) // body 长度
	binary.BigEndian.PutUint32(request[4:8], MagicCookie)
	copy(request[8:20], transactionID[:])
	return request
}

func TestBindingSuccessMatchesRFC5769Vector(t *testing.T) {
	var transactionID [12]byte
	copy(transactionID[:], []byte{0x2A, 0x3D, 0xC5, 0xF4, 0x22, 0xD5, 0x2B, 0x70, 0x44, 0x8C, 0xA1, 0xBB})
	response, ok := BindingSuccess(buildBindingRequest(transactionID), &net.UDPAddr{
		IP: net.IPv4(192, 0, 2, 1), Port: 32853,
	}, nil)
	if !ok {
		t.Fatalf("合法 Binding Request 必须回包")
	}
	if got := binary.BigEndian.Uint16(response[0:2]); got != TypeBindingSuccess {
		t.Fatalf("消息类型 = %#x，期望 %#x", got, TypeBindingSuccess)
	}
	if !bytes.Equal(response[8:20], transactionID[:]) {
		t.Fatalf("事务 ID 没原样回显：客户端会匹配不上回包")
	}
	// RFC 5769 §2.2：192.0.2.1:32853 → 00 01 A1 47 E1 12 A6 43。
	want := []byte{0x00, 0x01, 0xA1, 0x47, 0xE1, 0x12, 0xA6, 0x43}
	if !bytes.Contains(response, want) {
		t.Fatalf("XOR-MAPPED-ADDRESS 值不对，期望包含 %x，实际整条 %x", want, response)
	}
	if got := binary.BigEndian.Uint16(response[2:4]); int(got) != len(response)-headerSize {
		t.Fatalf("body 长度字段 = %d，实际 body %d 字节（长度写错会让客户端整条丢弃）", got, len(response)-headerSize)
	}
}

func TestBindingSuccessRejectsForeignDatagrams(t *testing.T) {
	var transactionID [12]byte
	request := buildBindingRequest(transactionID)
	from := &net.UDPAddr{IP: net.IPv4(198, 51, 100, 7), Port: 40000}

	badMagic := append([]byte(nil), request...)
	binary.BigEndian.PutUint32(badMagic[4:8], 0xDEADBEEF)
	otherType := append([]byte(nil), request...)
	binary.BigEndian.PutUint16(otherType[0:2], 0x0003) // Allocate（TURN）
	truncated := append([]byte(nil), request...)
	binary.BigEndian.PutUint16(truncated[2:4], 12) // 声称还有 12 字节 body

	cases := []struct {
		name     string
		datagram []byte
		from     *net.UDPAddr
	}{
		{"bogus magic cookie", badMagic, from},
		{"turn allocate", otherType, from},
		{"truncated body", truncated, from},
		{"too short", request[:19], from},
		{"ipv6 source", request, &net.UDPAddr{IP: net.ParseIP("2001:db8::1"), Port: 40000}},
		{"no source address", request, nil},
	}
	for _, entry := range cases {
		if reply, ok := BindingSuccess(entry.datagram, entry.from, nil); ok {
			t.Fatalf("%s：不该回包，实际回了 %x", entry.name, reply)
		}
	}
}

func TestServerAnswersOverRealUDP(t *testing.T) {
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	server, err := Start(ctx, "127.0.0.1:0", t.Logf)
	if err != nil || server == nil {
		t.Fatalf("Start: %v", err)
	}
	defer func() { _ = server.Close() }()

	client, err := net.DialUDP("udp", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)},
		server.Addr().(*net.UDPAddr))
	if err != nil {
		t.Fatalf("DialUDP: %v", err)
	}
	defer func() { _ = client.Close() }()
	if err := client.SetDeadline(time.Now().Add(3 * time.Second)); err != nil {
		t.Fatalf("SetDeadline: %v", err)
	}
	var transactionID [12]byte
	copy(transactionID[:], "nycd147-txid")
	if _, err := client.Write(buildBindingRequest(transactionID)); err != nil {
		t.Fatalf("Write: %v", err)
	}
	buffer := make([]byte, 1500)
	read, err := client.Read(buffer)
	if err != nil {
		t.Fatalf("Read: %v", err)
	}
	mapped, ok := DecodeXorMappedAddress(buffer[:read])
	if !ok {
		t.Fatalf("回包解不出 XOR-MAPPED-ADDRESS：%x", buffer[:read])
	}
	local := client.LocalAddr().(*net.UDPAddr)
	if mapped.Port != local.Port || !mapped.IP.Equal(local.IP) {
		t.Fatalf("映射 = %s，期望 %s（映射错一个字节，客户端就会向外打一个没人听的端口）",
			mapped.String(), local.String())
	}
}

// 第二块端口必须真的是主端口 +1：映射行为测试的全部输入就是这个差值。
func TestServerBindsAlternatePort(t *testing.T) {
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	server, err := Start(ctx, "127.0.0.1:0", t.Logf)
	if err != nil {
		t.Fatalf("Start: %v", err)
	}
	defer func() { _ = server.Close() }()

	primary := server.Addr().(*net.UDPAddr)
	alternate, ok := server.AlternateAddr().(*net.UDPAddr)
	if !ok || alternate == nil {
		t.Fatalf("另一端口没绑上（客户端会把映射行为报成 Unknown）")
	}
	if alternate.Port != primary.Port+1 {
		t.Fatalf("另一端口 = %d，期望 %d", alternate.Port, primary.Port+1)
	}

	// 从另一端口问，回包里必须指向主端口（两个方向都要能比较）。
	client, err := net.DialUDP("udp", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)}, alternate)
	if err != nil {
		t.Fatalf("DialUDP(alternate): %v", err)
	}
	defer func() { _ = client.Close() }()
	if err := client.SetDeadline(time.Now().Add(3 * time.Second)); err != nil {
		t.Fatalf("SetDeadline: %v", err)
	}
	var transactionID [12]byte
	if _, err := client.Write(buildBindingRequest(transactionID)); err != nil {
		t.Fatalf("Write: %v", err)
	}
	buffer := make([]byte, 1500)
	read, err := client.Read(buffer)
	if err != nil {
		t.Fatalf("Read: %v", err)
	}
	if _, ok := DecodeXorMappedAddress(buffer[:read]); !ok {
		t.Fatalf("另一端口也必须能回映射：%x", buffer[:read])
	}
	// OTHER-ADDRESS 指向主端口：解析出属性体里的端口即可（RFC 5780 §6.2，非异或）。
	want := []byte{0x80, 0x2C, 0x00, 0x08, 0x00, 0x01}
	wantPort := []byte{byte(primary.Port >> 8), byte(primary.Port & 0xFF)}
	want = append(want, wantPort...)
	if !bytes.Contains(buffer[:read], want) {
		t.Fatalf("OTHER-ADDRESS 没指向主端口 %d：%x", primary.Port, buffer[:read])
	}
}
