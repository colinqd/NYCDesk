package wire

import (
	"bytes"
	"errors"
	"net"
	"strings"
	"testing"
	"time"
)

// 客户端角色的单测（F4/F11 的底座）。
//
// 为什么要单独测：`--transport ws` 的冒烟与 e2e 用的是**同一个**客户端实现，
// 它自己错了（握手放过错误 accept、掩码写错、close 帧不发）会让上层测试
// 「看起来都过了」。这里用 RFC6455 §1.3 的官方样例 key/accept 做交叉验证：
// 期望值来自标准文档，不是从我们自己的 acceptKey 反推出来的（后者是自证）。

// RFC6455 §1.3 的示例：Sec-WebSocket-Key 与它对应的 Sec-WebSocket-Accept。
const (
	rfcSampleKey    = "dGhlIHNhbXBsZSBub25jZQ=="
	rfcSampleAccept = "s3pPLMBiTxaQ9kYGzzhZRbK+xOo="
)

// clientHandshakeResponse 组一个合法的 101 响应。
func clientHandshakeResponse(accept string) string {
	return "HTTP/1.1 101 Switching Protocols\r\n" +
		"Upgrade: websocket\r\n" +
		"Connection: Upgrade\r\n" +
		"Sec-WebSocket-Accept: " + accept + "\r\n\r\n"
}

// newClientOnPipe 在内存管道上建客户端（对端由调用方扮演），key 固定为 RFC 样例。
//
// 返回的 server 端既是「给客户端喂帧」的写入口，也是「读客户端写出的帧」的读入口。
func newClientOnPipe(t *testing.T, response string) (Conn, *pipeEnd) {
	t.Helper()
	client, server := newPipePair()
	// 先准备好响应：memPipe 写不阻塞，所以客户端发完请求立刻就能读到。
	writeAll(t, server, []byte(response))
	conn, err := NewWebSocketClient(client, WSClientOptions{Host: "pipe", Key: rfcSampleKey})
	if err != nil {
		t.Fatalf("客户端握手失败：%v", err)
	}
	t.Cleanup(func() { _ = conn.Close() })
	return conn, server
}

// serverFrameBytes 组一个**不掩码**的服务端帧（客户端读方向专用）。
func serverFrameBytes(fin bool, opcode byte, payload []byte) []byte {
	first := opcode
	if fin {
		first |= 0x80
	}
	frame := []byte{first}
	frame = append(frame, EncodeFrameLength(len(payload))...)
	return append(frame, payload...)
}

// ---------------------------------------------------------------------------
// 握手
// ---------------------------------------------------------------------------

func TestWebSocketClientHandshakeAcceptsRFCExample(t *testing.T) {
	conn, _ := newClientOnPipe(t, clientHandshakeResponse(rfcSampleAccept))
	// 握手成功本身即验收：accept 由 RFC 样例算出，与服务端实现无关。
	if err := conn.Close(); err != nil {
		t.Fatalf("Close 失败：%v", err)
	}
}

func TestWebSocketClientRejectsWrongAccept(t *testing.T) {
	client, server := newPipePair()
	// 假服务端：101 但 accept 瞎写（真实世界里「accept 算错」的实现就长这样）。
	writeAll(t, server, []byte(clientHandshakeResponse("AAAAAAAAAAAAAAAAAAAAAAAAAAA=")))
	_, err := NewWebSocketClient(client, WSClientOptions{Host: "pipe", Key: rfcSampleKey})
	if !errors.Is(err, ErrHandshake) {
		t.Fatalf("accept 不匹配必须判握手失败，实际 %v", err)
	}
	// 握手错误用 ErrHandshake 而不是 ErrBadFrame（上层要区分「连错端口」和
	// 「连上了但对面乱说话」），所以这里只借文案断言，不混用错误类别。
	if !strings.Contains(err.Error(), "Accept") {
		t.Fatalf("错误信息应指明 Accept，实际 %v", err)
	}
}

// S-11：客户端握手响应同样必须有界（无换行的超长行不能无界扩容）。
func TestWebSocketClientRejectsOversizedResponseLine(t *testing.T) {
	client, server := newPipePair()
	writeAll(t, server, bytes.Repeat([]byte("A"), maxHandshakeBytes+4096))
	if _, err := NewWebSocketClient(client, WSClientOptions{Host: "pipe", Key: rfcSampleKey}); !errors.Is(err, ErrHandshake) {
		t.Fatalf("无换行的超长响应行必须判握手失败，实际 %v", err)
	}
}

func TestWebSocketClientRejectsNon101(t *testing.T) {
	client, server := newPipePair()
	writeAll(t, server, []byte("HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n"))
	_, err := NewWebSocketClient(client, WSClientOptions{Host: "pipe", Key: rfcSampleKey})
	if !errors.Is(err, ErrHandshake) {
		t.Fatalf("非 101 必须判握手失败，实际 %v", err)
	}
}

// ---------------------------------------------------------------------------
// 掩码方向（客户端↔服务端最容易搞反的一处）
// ---------------------------------------------------------------------------

func TestWebSocketClientWritesMaskedFrames(t *testing.T) {
	conn, server := newClientOnPipe(t, clientHandshakeResponse(rfcSampleAccept))
	if err := conn.WriteMessage([]byte("hello")); err != nil {
		t.Fatalf("写消息失败：%v", err)
	}
	// readClientFrame 内部断言掩码位，这里再核对 opcode 与载荷。
	opcode, payload := readClientFrame(t, server)
	if opcode != opBinary {
		t.Fatalf("期望二进制帧(0x2)，实际 0x%X", opcode)
	}
	if string(payload) != "hello" {
		t.Fatalf("载荷应原样送达，实际 %q", string(payload))
	}
}

func TestWebSocketClientRejectsMaskedServerFrame(t *testing.T) {
	conn, server := newClientOnPipe(t, clientHandshakeResponse(rfcSampleAccept))

	// 服务端帧不得掩码（RFC6455 §5.1）：这里故意造一个掩码帧。
	frame := append([]byte{0x80 | opBinary, 0x80 | 3}, 0x11, 0x22, 0x33, 0x44, 'a'^0x11, 'b'^0x22, 'c'^0x33)
	writeAll(t, server, frame)
	_, err := conn.ReadMessage()
	assertBadFrameMentions(t, err, "掩码")
}

// ---------------------------------------------------------------------------
// 关闭语义（F3 的客户端侧对称实现）
// ---------------------------------------------------------------------------

func TestWebSocketClientCloseSendsNormalCloseFrame(t *testing.T) {
	conn, server := newClientOnPipe(t, clientHandshakeResponse(rfcSampleAccept))
	if err := conn.Close(); err != nil {
		t.Fatalf("Close 不该失败：%v", err)
	}
	// 对端要读到真正的 close 帧，而不是 EOF。
	opcode, payload := readClientFrame(t, server)
	assertNormalCloseFrame(t, opcode, payload)
}

func TestWebSocketClientCloseIsIdempotent(t *testing.T) {
	conn, _ := newClientOnPipe(t, clientHandshakeResponse(rfcSampleAccept))
	assertCloseIsIdempotent(t, conn)
}

// ---------------------------------------------------------------------------
// 读路径（消息层 + 控制帧 + 分片）
//
// 行为对照表直接抄 RFC6455 §5.4/§5.5：ping 必须回 pong、pong 透明、close 结束消息层、
// 起始帧后只能跟 continuation、保留 opcode 一律拒绝。这些分支如果不测，
// 「客户端偶尔收到一条拼错的 JSON」这种故障会一路飘到业务层。
// ---------------------------------------------------------------------------

func TestWebSocketClientReadMessageEchoesPingAndSkipsPong(t *testing.T) {
	conn, server := newClientOnPipe(t, clientHandshakeResponse(rfcSampleAccept))

	writeAll(t, server, serverFrameBytes(true, opPing, []byte("hb")))
	writeAll(t, server, serverFrameBytes(true, opPong, nil))
	writeAll(t, server, serverFrameBytes(true, opBinary, []byte(`{"id":109}`)))
	if got := readMsg(t, conn); string(got) != `{"id":109}` {
		t.Fatalf("控制帧应被透明处理，实际收到 %q", got)
	}
	// ping → pong 必须原样回显载荷（服务端靠它做 RTT 探针）。
	opcode, payload := readClientFrame(t, server)
	if opcode != opPong || string(payload) != "hb" {
		t.Fatalf("期望 pong 回显 hb，实际 opcode=0x%X payload=%q", opcode, string(payload))
	}
}

func TestWebSocketClientReadMessageReassemblesFragments(t *testing.T) {
	conn, server := newClientOnPipe(t, clientHandshakeResponse(rfcSampleAccept))

	writeAll(t, server, serverFrameBytes(false, opText, []byte("he")))
	writeAll(t, server, serverFrameBytes(false, opContinuation, []byte("ll")))
	writeAll(t, server, serverFrameBytes(true, opContinuation, []byte("o")))
	if got := readMsg(t, conn); string(got) != "hello" {
		t.Fatalf("分片应拼成 hello，实际 %q", got)
	}
}

func TestWebSocketClientReadMessageRejectsProtocolViolations(t *testing.T) {
	cases := map[string]struct {
		frames [][]byte
		hint   string
	}{
		"continuation 前没有起始帧": {
			frames: [][]byte{serverFrameBytes(true, opContinuation, []byte("x"))},
			hint:   "continuation",
		},
		"上一条消息未结束又开新消息": {
			frames: [][]byte{
				serverFrameBytes(false, opText, []byte("a")),
				serverFrameBytes(true, opText, []byte("b")),
			},
			hint: "未结束",
		},
		"保留 opcode": {
			frames: [][]byte{serverFrameBytes(true, 0x3, nil)},
			hint:   "opcode",
		},
		"RSV 位非 0": {
			// 0xC3 = FIN + RSV1 + opcode 0x3；RSV 位没协商扩展就必须拒绝。
			frames: [][]byte{{0xC3, 0x00}},
			hint:   "RSV",
		},
		"1 字节 close 载荷": {
			frames: [][]byte{serverFrameBytes(true, opClose, []byte{0x03})},
			hint:   "close",
		},
	}
	for name, item := range cases {
		item := item
		t.Run(name, func(t *testing.T) {
			conn, server := newClientOnPipe(t, clientHandshakeResponse(rfcSampleAccept))
			for _, frame := range item.frames {
				writeAll(t, server, frame)
			}
			_, err := conn.ReadMessage()
			assertBadFrameMentions(t, err, item.hint)
		})
	}
}

func TestWebSocketClientRejectsIllegalServerControlFrames(t *testing.T) {
	// 服务端也可能主动违规（或中间设备篡改）：客户端同样要挡住超长/分片控制帧。
	cases := map[string][]byte{
		"超长 ping": serverFrameBytes(true, opPing, bytes.Repeat([]byte("p"), maxControlPayload+1)),
		"分片 ping": serverFrameBytes(false, opPing, []byte("hb")),
	}
	for name, frame := range cases {
		t.Run(name, func(t *testing.T) {
			conn, server := newClientOnPipe(t, clientHandshakeResponse(rfcSampleAccept))
			writeAll(t, server, frame)
			_, err := conn.ReadMessage()
			assertBadFrameMentions(t, err, "控制帧")
		})
	}
}

func TestWebSocketClientEnforcesMaxMessageBytes(t *testing.T) {
	client, server := newPipePair()
	writeAll(t, server, []byte(clientHandshakeResponse(rfcSampleAccept)))
	conn, err := NewWebSocketClient(client, WSClientOptions{Host: "pipe", Key: rfcSampleKey, MaxMessageBytes: 4})
	if err != nil {
		t.Fatalf("握手失败：%v", err)
	}
	t.Cleanup(func() { _ = conn.Close() })

	if err := conn.WriteMessage([]byte("12345")); !errors.Is(err, ErrTooLarge) {
		t.Fatalf("超过上限的写必须返回 ErrTooLarge，实际 %v", err)
	}
	writeAll(t, server, serverFrameBytes(true, opBinary, []byte("12345")))
	if _, err := conn.ReadMessage(); !errors.Is(err, ErrTooLarge) {
		t.Fatalf("超过上限的读必须返回 ErrTooLarge，实际 %v", err)
	}
}

// 分片累计超限：每片都不超过 c.max，拼起来超过也必须拒绝。
//
// 先放一条累计恰好等于上限的分片消息做正对照：否则「拒绝超限」可能只是
// 把分片路径整个拒掉了，测试照样绿。
func TestWebSocketClientRejectsFragmentedMessageOverMaxBytes(t *testing.T) {
	client, server := newPipePair()
	writeAll(t, server, []byte(clientHandshakeResponse(rfcSampleAccept)))
	conn, err := NewWebSocketClient(client, WSClientOptions{Host: "pipe", Key: rfcSampleKey, MaxMessageBytes: 4})
	if err != nil {
		t.Fatalf("握手失败：%v", err)
	}
	t.Cleanup(func() { _ = conn.Close() })

	writeAll(t, server, serverFrameBytes(false, opBinary, []byte("12")))
	writeAll(t, server, serverFrameBytes(true, opContinuation, []byte("34")))
	if got, err := conn.ReadMessage(); err != nil || string(got) != "1234" {
		t.Fatalf("累计等于上限的分片消息应放行，实际 %q err=%v", got, err)
	}

	writeAll(t, server, serverFrameBytes(false, opBinary, []byte("123")))
	writeAll(t, server, serverFrameBytes(true, opContinuation, []byte("45")))
	if _, err := conn.ReadMessage(); !errors.Is(err, ErrTooLarge) {
		t.Fatalf("多片累计超过上限必须返回 ErrTooLarge，实际 %v", err)
	}
}

func TestWebSocketClientWriteFrameSendsRawFrame(t *testing.T) {
	conn, server := newClientOnPipe(t, clientHandshakeResponse(rfcSampleAccept))

	writer, ok := conn.(FrameWriter)
	if !ok {
		t.Fatalf("客户端 Conn 必须实现 FrameWriter（诊断/违规帧复现要用），实际 %T", conn)
	}
	// 诊断入口要能写出「WriteMessage 表达不出来」的帧：这里用一个带载荷的 ping。
	if err := writer.WriteFrame(opPing, []byte("probe")); err != nil {
		t.Fatalf("WriteFrame 失败：%v", err)
	}
	opcode, payload := readClientFrame(t, server)
	if opcode != opPing || string(payload) != "probe" {
		t.Fatalf("WriteFrame 应原样写出 ping+probe，实际 opcode=0x%X payload=%q", opcode, string(payload))
	}
}

// ---------------------------------------------------------------------------
// 与服务端真配对 / 真 socket
// ---------------------------------------------------------------------------

// TestWebSocketClientRoundTripWithServer 客户端 ↔ 服务端真配对：握手、双向消息。
func TestWebSocketClientRoundTripWithServer(t *testing.T) {
	clientEnd, serverEnd := newPipePair()
	type serverResult struct {
		conn Conn
		err  error
	}
	ready := make(chan serverResult, 1)
	go func() {
		conn, err := NewWebSocketServer(serverEnd, WSOptions{})
		ready <- serverResult{conn: conn, err: err}
	}()

	client, err := NewWebSocketClient(clientEnd, WSClientOptions{Host: "pipe"})
	if err != nil {
		t.Fatalf("客户端握手失败：%v", err)
	}
	defer func() { _ = client.Close() }()
	result := <-ready
	if result.err != nil {
		t.Fatalf("服务端握手失败：%v", result.err)
	}
	server := result.conn
	defer func() { _ = server.Close() }()

	// 客户端 → 服务端：服务端必须能解开掩码（掩码算错这里就挂）。
	if err := client.WriteMessage([]byte(`{"id":103}`)); err != nil {
		t.Fatalf("客户端写失败：%v", err)
	}
	if got := readMsg(t, server); !bytes.Equal(got, []byte(`{"id":103}`)) {
		t.Fatalf("服务端收到的载荷不对：%q", got)
	}
	// 服务端 → 客户端：非掩码路径。
	if err := server.WriteMessage([]byte(`{"id":108}`)); err != nil {
		t.Fatalf("服务端写失败：%v", err)
	}
	if got := readMsg(t, client); !bytes.Equal(got, []byte(`{"id":108}`)) {
		t.Fatalf("客户端收到的载荷不对：%q", got)
	}
}

// TestDialWebSocketConnectsToRealServer 覆盖 signtool / 冒烟脚本用的便捷入口（真 socket + 超时）。
func TestDialWebSocketConnectsToRealServer(t *testing.T) {
	listener, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatalf("监听失败：%v", err)
	}
	defer func() { _ = listener.Close() }()

	received := make(chan string, 1)
	go func() {
		raw, acceptErr := listener.Accept()
		if acceptErr != nil {
			received <- "accept: " + acceptErr.Error()
			return
		}
		conn, handshakeErr := NewWebSocketServer(raw, WSOptions{})
		if handshakeErr != nil {
			received <- "handshake: " + handshakeErr.Error()
			return
		}
		payload, readErr := conn.ReadMessage()
		if readErr != nil {
			received <- "read: " + readErr.Error()
			return
		}
		received <- string(payload)
	}()

	conn, err := DialWebSocket(listener.Addr().String(), 3*time.Second)
	if err != nil {
		t.Fatalf("DialWebSocket 失败：%v", err)
	}
	if err := conn.WriteMessage([]byte("ping-over-real-socket")); err != nil {
		t.Fatalf("写消息失败：%v", err)
	}
	select {
	case got := <-received:
		if got != "ping-over-real-socket" {
			t.Fatalf("服务端收到 %q", got)
		}
	case <-time.After(3 * time.Second):
		t.Fatal("服务端 3s 内没收到消息")
	}
	if err := conn.Close(); err != nil {
		t.Fatalf("关闭失败：%v", err)
	}
}

// TestDialWebSocketReportsUnreachable 连不上要立刻失败，不能挂到超时之后才报错。
func TestDialWebSocketReportsUnreachable(t *testing.T) {
	listener, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatalf("监听失败：%v", err)
	}
	addr := listener.Addr().String()
	if closeErr := listener.Close(); closeErr != nil {
		t.Fatalf("关闭监听失败：%v", closeErr)
	}
	_, dialErr := DialWebSocket(addr, 300*time.Millisecond)
	if dialErr == nil {
		t.Fatal("端口已关闭时必须连接失败")
	}
	if !strings.Contains(dialErr.Error(), "连接") {
		t.Fatalf("错误信息应说明是连接失败，实际 %v", dialErr)
	}
}
