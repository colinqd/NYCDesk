package muxd

import (
	"bytes"
	"crypto/tls"
	"encoding/binary"
	"net"
	"strings"
	"testing"
	"time"
)

// buildClientHello 造一段真实的 TLS record：握手体是 ClientHello，扩展里带/不带 SNI。
//
// 为什么不用 crypto/tls 抓一个真 hello：那样测的是"Go 的 TLS 栈今天怎么写 hello"，
// 而不是"我们的解析器认不认布局里的每个长度前缀"。两者要分开测，这里测解析器。
func buildClientHello(sni string) []byte {
	var body bytes.Buffer
	body.Write([]byte{0x03, 0x03})             // legacy_version = TLS1.2
	body.Write(bytes.Repeat([]byte{0x41}, 32)) // random
	body.WriteByte(32)                         // session_id 长度
	body.Write(bytes.Repeat([]byte{0x42}, 32)) // session_id
	body.Write([]byte{0x00, 0x02, 0x13, 0x01}) // cipher_suites
	body.Write([]byte{0x01, 0x00})             // compression_methods
	var exts bytes.Buffer
	if sni != "" {
		name := []byte(sni)
		var entry bytes.Buffer
		entry.WriteByte(0) // host_name
		entry.Write(binary.BigEndian.AppendUint16(nil, uint16(len(name))))
		entry.Write(name)
		var list bytes.Buffer
		list.Write(binary.BigEndian.AppendUint16(nil, uint16(entry.Len())))
		list.Write(entry.Bytes())
		exts.Write(binary.BigEndian.AppendUint16(nil, 0x0000))
		exts.Write(binary.BigEndian.AppendUint16(nil, uint16(list.Len())))
		exts.Write(list.Bytes())
		// 再挂一个无关扩展，证明解析器按长度走而不是按位置猜。
		exts.Write(binary.BigEndian.AppendUint16(nil, 0x0017))
		exts.Write(binary.BigEndian.AppendUint16(nil, 0))
	}
	body.Write(binary.BigEndian.AppendUint16(nil, uint16(exts.Len())))
	body.Write(exts.Bytes())

	var handshake bytes.Buffer
	handshake.WriteByte(0x01)
	handshake.Write([]byte{byte(body.Len() >> 16), byte(body.Len() >> 8), byte(body.Len())})
	handshake.Write(body.Bytes())

	record := []byte{0x16, 0x03, 0x01}
	record = binary.BigEndian.AppendUint16(record, uint16(handshake.Len()))
	return append(record, handshake.Bytes()...)
}

func TestParseClientHelloSNI(t *testing.T) {
	sni, err := ParseClientHelloSNI(buildClientHello("nycdesk-tunnel.example.com"))
	if err != nil || sni != "nycdesk-tunnel.example.com" {
		t.Fatalf("带 SNI 的 hello 解析失败：sni=%q err=%v", sni, err)
	}
	sni, err = ParseClientHelloSNI(buildClientHello("signal.example.com"))
	if err != nil || sni != "signal.example.com" {
		t.Fatalf("普通 SNI 解析失败：sni=%q err=%v", sni, err)
	}
	sni, err = ParseClientHelloSNI(buildClientHello(""))
	if err != nil || sni != "" {
		t.Fatalf("无 SNI 的 hello 应返回空串：sni=%q err=%v", sni, err)
	}
}

// 分片：真实链路上一个 4 KiB 的 hello 会被切成好几次 Read，解析器必须一直等到够为止。
// 这条用例是防"读到一半就按首字节分流"——那种 bug 在回环上永远看不到。
func TestParseClientHelloSNIAcrossRecords(t *testing.T) {
	hello := buildClientHello("nycdesk-tunnel.split.example")
	body := hello[5:]
	var fragmented bytes.Buffer
	for i := 0; i < len(body); i += 7 {
		end := i + 7
		if end > len(body) {
			end = len(body)
		}
		chunk := body[i:end]
		fragmented.Write([]byte{0x16, 0x03, 0x01})
		fragmented.Write(binary.BigEndian.AppendUint16(nil, uint16(len(chunk))))
		fragmented.Write(chunk)
	}
	sni, err := ParseClientHelloSNI(fragmented.Bytes())
	if err != nil || sni != "nycdesk-tunnel.split.example" {
		t.Fatalf("跨记录分片的 hello 解析失败：sni=%q err=%v", sni, err)
	}
}

func TestParseClientHelloSNINeedsMore(t *testing.T) {
	hello := buildClientHello("nycdesk-tunnel.example.com")
	for _, cut := range []int{1, 4, 6, len(hello) / 2, len(hello) - 1} {
		if _, err := ParseClientHelloSNI(hello[:cut]); err == nil {
			t.Fatalf("截断到 %d 字节应报「还要更多」，却给了结论", cut)
		}
	}
}

func TestChooseByFirstByte(t *testing.T) {
	prelude := []byte("NYCDESK-RELAY/1 viewer sess-1 token\n")
	decision, done := ChooseByFirstByte(prelude)
	if !done || decision.Route != RouteRelay {
		t.Fatalf("中继前导应判给 relay：done=%v route=%s", done, decision.Route)
	}
	if !bytes.Equal(decision.Head, prelude) {
		t.Fatalf("分流读走的字节必须原样带回给后端（否则前导缺开头）")
	}
	if _, done := ChooseByFirstByte(buildClientHello("x")); done {
		t.Fatalf("首字节 0x16 不应在「只看首字节」这一步定案（还要看 SNI）")
	}
	if _, done := ChooseByFirstByte(nil); done {
		t.Fatalf("空输入不能定案")
	}
}

func TestChooseBySNI(t *testing.T) {
	cases := []struct {
		sni    string
		prefix string
		want   Route
	}{
		{"nycdesk-tunnel.example.com", "nycdesk-tunnel.", RouteTunnel},
		{"signal.example.com", "nycdesk-tunnel.", RouteSignaling},
		{"nycdesk-tunnel.example.com", "", RouteSignaling},                // 没配隧道：不许猜
		{"", "nycdesk-tunnel.", RouteSignaling},                           // 无 SNI：信令
		{"NYCDESK-TUNNEL.example.com", "nycdesk-tunnel.", RouteSignaling}, // 前缀区分大小写
	}
	for _, c := range cases {
		got := ChooseBySNI(buildClientHello(c.sni), c.prefix)
		if got.Route != c.want {
			t.Fatalf("sni=%q prefix=%q 判成了 %s，期望 %s", c.sni, c.prefix, got.Route, c.want)
		}
	}
}

// 真 TLS 客户端的 hello 必须也能解析：上面那几条都是自造的字节，如果 Go 的 TLS 栈
// 今天换了一种布局，只有这条能发现。
func TestParseClientHelloSNIRealTLS(t *testing.T) {
	client, server := net.Pipe()
	defer client.Close()
	defer server.Close()
	go func() {
		tlsClient := tls.Client(client, &tls.Config{ServerName: "nycdesk-tunnel.real.example", InsecureSkipVerify: true})
		_ = tlsClient.Handshake()
	}()
	buf := make([]byte, 4096)
	n, err := server.Read(buf)
	if err != nil {
		t.Fatalf("读 ClientHello 失败：%v", err)
	}
	sni, parseErr := ParseClientHelloSNI(buf[:n])
	if parseErr != nil || sni != "nycdesk-tunnel.real.example" {
		t.Fatalf("真 TLS hello 解析失败：sni=%q err=%v", sni, parseErr)
	}
}

func TestSniffRoutesRealConnections(t *testing.T) {
	cases := []struct {
		name    string
		payload string
		want    Route
	}{
		{"relay prelude", "NYCDESK-RELAY/1 host sess token\n", RouteRelay},
		{"tls tunnel", string(buildClientHello("nycdesk-tunnel.a")), RouteTunnel},
		{"tls signaling", string(buildClientHello("signal.example")), RouteSignaling},
	}
	for _, c := range cases {
		client, server := net.Pipe()
		go func() { _, _ = client.Write([]byte(c.payload)) }()
		decision, err := Sniff(server, "nycdesk-tunnel.", 2*time.Second)
		if err != nil {
			t.Fatalf("%s：Sniff 出错 %v", c.name, err)
		}
		if decision.Route != c.want {
			t.Fatalf("%s：判成了 %s，期望 %s", c.name, decision.Route, c.want)
		}
		if string(decision.Head) != c.payload {
			t.Fatalf("%s：head 与原始字节不一致（后端会看到残缺的握手）", c.name)
		}
		client.Close()
		server.Close()
	}
}

func TestSniffTruncatedHelloGoesToSignaling(t *testing.T) {
	hello := buildClientHello("nycdesk-tunnel.example.com")
	cut := len(hello) / 3
	client, server := net.Pipe()
	go func() {
		_, _ = client.Write(hello[:cut])
		client.Close()
	}()
	decision, err := Sniff(server, "nycdesk-tunnel.", 2*time.Second)
	if err != nil {
		t.Fatalf("半截 hello 不该让 Sniff 报错（要把它整个交给后端）：%v", err)
	}
	if decision.Route != RouteSignaling || !strings.Contains(decision.Reason, "truncated") {
		t.Fatalf("半截 hello 应送信令并留 reason=hello_truncated：route=%s reason=%s",
			decision.Route, decision.Reason)
	}
	if !bytes.Equal(decision.Head, hello[:cut]) {
		t.Fatalf("半截 hello 的字节必须原样转给后端")
	}
}
