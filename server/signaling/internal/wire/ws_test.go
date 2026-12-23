package wire

import (
	"bufio"
	"bytes"
	"encoding/binary"
	"errors"
	"io"
	"strings"
	"sync"
	"testing"
)

// ---------------------------------------------------------------------------
// 客户端侧的最小帧构造/解析（服务端代码只做 server side，测试自己造 client 帧）
// ---------------------------------------------------------------------------

// 固定的掩码 key（内容不重要，只要客户端帧带上掩码即可）。
var clientMask = [4]byte{0x11, 0x22, 0x33, 0x44}

func clientFrame(fin bool, opcode byte, payload []byte) []byte {
	first := opcode
	if fin {
		first |= 0x80
	}
	frame := []byte{first}
	length := len(payload)
	switch {
	case length < 126:
		frame = append(frame, 0x80|byte(length))
	case length <= 0xFFFF:
		frame = append(frame, 0x80|126, byte(length>>8), byte(length))
	default:
		frame = append(frame, 0x80|127)
		var extended [8]byte
		binary.BigEndian.PutUint64(extended[:], uint64(length))
		frame = append(frame, extended[:]...)
	}
	frame = append(frame, clientMask[:]...)
	for index, value := range payload {
		frame = append(frame, value^clientMask[index%4])
	}
	return frame
}

// readServerFrame 解析服务端发出的帧（服务端不掩码）。
func readServerFrame(reader *bufio.Reader) (byte, bool, []byte, error) {
	var header [2]byte
	if _, err := io.ReadFull(reader, header[:]); err != nil {
		return 0, false, nil, err
	}
	fin := header[0]&0x80 != 0
	opcode := header[0] & 0x0F
	if header[1]&0x80 != 0 {
		return 0, false, nil, ErrBadFrame // 服务端帧不允许掩码
	}
	// 扩展长度解析复用 helpers_test.go 里的测试侧实现（与客户端帧读取同一份）。
	length, lengthErr := decodeTestFrameLength(reader, header[1]&0x7F)
	if lengthErr != nil {
		return 0, false, nil, lengthErr
	}
	payload := make([]byte, length)
	if length > 0 {
		if _, err := io.ReadFull(reader, payload); err != nil {
			return 0, false, nil, err
		}
	}
	return opcode, fin, payload, nil
}

func handshakeRequest(extraHeaders string) string {
	return "GET /signal HTTP/1.1\r\n" +
		"Host: 127.0.0.1\r\n" +
		"Upgrade: websocket\r\n" +
		"Connection: Upgrade\r\n" +
		"Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n" +
		"Sec-WebSocket-Version: 13\r\n" +
		extraHeaders +
		"\r\n"
}

func readHTTPResponse(reader *bufio.Reader) (string, error) {
	var builder strings.Builder
	for {
		line, err := reader.ReadString('\n')
		builder.WriteString(line)
		if err != nil {
			return builder.String(), err
		}
		if line == "\r\n" {
			return builder.String(), nil
		}
	}
}

// dial 完成握手，返回已就绪的服务端 Conn 与客户端读取器。
func dial(t *testing.T, options WSOptions) (Conn, *pipeEnd, *bufio.Reader) {
	t.Helper()
	client, serverSide := newPipePair()
	writeAll(t, client, []byte(handshakeRequest("")))
	conn, err := NewWebSocketServer(serverSide, options)
	if err != nil {
		t.Fatalf("握手失败：%v", err)
	}
	clientReader := bufio.NewReader(client)
	response, err := readHTTPResponse(clientReader)
	if err != nil {
		t.Fatalf("读握手响应失败：%v", err)
	}
	if !strings.HasPrefix(response, "HTTP/1.1 101 ") {
		t.Fatalf("期望 101，实际 %q", response)
	}
	return conn, client, clientReader
}

// ---------------------------------------------------------------------------
// 握手
// ---------------------------------------------------------------------------

func TestWebSocketHandshakeAcceptValue(t *testing.T) {
	client, serverSide := newPipePair()
	if _, err := client.Write([]byte(handshakeRequest(""))); err != nil {
		t.Fatalf("写握手请求失败：%v", err)
	}
	conn, err := NewWebSocketServer(serverSide, WSOptions{})
	if err != nil {
		t.Fatalf("握手失败：%v", err)
	}
	defer func() { _ = conn.Close() }()

	response, err := readHTTPResponse(bufio.NewReader(client))
	if err != nil {
		t.Fatalf("读响应失败：%v", err)
	}
	if !strings.Contains(response, "Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=") {
		t.Fatalf("accept 值不对：%q", response)
	}
}

func TestWebSocketRejectsNonUpgradeRequest(t *testing.T) {
	client, serverSide := newPipePair()
	if _, err := client.Write([]byte("GET / HTTP/1.1\r\nHost: x\r\n\r\n")); err != nil {
		t.Fatalf("写入失败：%v", err)
	}
	conn, err := NewWebSocketServer(serverSide, WSOptions{})
	if err == nil {
		_ = conn.Close()
		t.Fatal("缺少 Upgrade 头时必须握手失败")
	}
	if !strings.Contains(err.Error(), "Upgrade") {
		t.Fatalf("错误信息应指明 Upgrade，实际 %v", err)
	}
}

func TestWebSocketRejectsWrongVersion(t *testing.T) {
	client, serverSide := newPipePair()
	request := strings.Replace(handshakeRequest(""), "Sec-WebSocket-Version: 13", "Sec-WebSocket-Version: 8", 1)
	if _, err := client.Write([]byte(request)); err != nil {
		t.Fatalf("写入失败：%v", err)
	}
	if _, err := NewWebSocketServer(serverSide, WSOptions{}); err == nil {
		t.Fatal("版本不是 13 时必须失败")
	}
}

// S-11：无换行的超长握手行必须有界拒绝（ReadString 会无界扩容）。
func TestWebSocketHandshakeRejectsOversizedLine(t *testing.T) {
	client, serverSide := newPipePair()
	writeAll(t, client, bytes.Repeat([]byte("A"), maxHandshakeBytes+4096))
	if _, err := NewWebSocketServer(serverSide, WSOptions{}); !errors.Is(err, ErrHandshake) {
		t.Fatalf("无换行的超长握手行必须判握手失败，实际 %v", err)
	}
}

func TestWebSocketRejectsOriginOutsideAllowList(t *testing.T) {
	client, serverSide := newPipePair()
	if _, err := client.Write([]byte(handshakeRequest("Origin: http://evil.example\r\n"))); err != nil {
		t.Fatalf("写入失败：%v", err)
	}
	if _, err := NewWebSocketServer(serverSide, WSOptions{AllowedOrigins: []string{"http://localhost"}}); err == nil {
		t.Fatal("Origin 不在白名单时必须失败")
	}
}

// ---------------------------------------------------------------------------
// 帧
// ---------------------------------------------------------------------------

func TestWebSocketSingleFrameRoundTrip(t *testing.T) {
	conn, client, _ := dial(t, WSOptions{})
	defer func() { _ = conn.Close() }()

	payload := []byte(`{"id":101}`)
	writeAll(t, client, clientFrame(true, opBinary, payload))
	got := readMsg(t, conn)
	if !bytes.Equal(got, payload) {
		t.Fatalf("got %q want %q", got, payload)
	}
}

func TestWebSocketUnmasksClientPayload(t *testing.T) {
	conn, client, _ := dial(t, WSOptions{})
	defer func() { _ = conn.Close() }()

	payload := []byte("mask-me-please")
	writeAll(t, client, clientFrame(true, opBinary, payload))
	got := readMsg(t, conn)
	if !bytes.Equal(got, payload) {
		t.Fatalf("掩码未正确解除：got %q want %q", got, payload)
	}
}

func TestWebSocketFragmentedMessageIsReassembled(t *testing.T) {
	conn, client, _ := dial(t, WSOptions{})
	defer func() { _ = conn.Close() }()

	var frame []byte
	frame = append(frame, clientFrame(false, opBinary, []byte("he"))...)
	frame = append(frame, clientFrame(false, opContinuation, []byte("ll"))...)
	frame = append(frame, clientFrame(true, opContinuation, []byte("o"))...)
	writeAll(t, client, frame)
	got := readMsg(t, conn)
	if string(got) != "hello" {
		t.Fatalf("分片重组错误：got %q want %q", got, "hello")
	}
}

func TestWebSocketRejectsUnmaskedClientFrame(t *testing.T) {
	conn, client, _ := dial(t, WSOptions{})
	defer func() { _ = conn.Close() }()

	// 手写一个未掩码的客户端帧（RFC 禁止）。
	unmasked := []byte{0x80 | opBinary, byte(len("bad"))}
	unmasked = append(unmasked, []byte("bad")...)
	if _, err := client.Write(unmasked); err != nil {
		t.Fatalf("写帧失败：%v", err)
	}
	if _, err := conn.ReadMessage(); err == nil {
		t.Fatal("未掩码的客户端帧必须被拒绝")
	}
}

func TestWebSocketRejectsOversizedFrame(t *testing.T) {
	conn, client, _ := dial(t, WSOptions{MaxMessageBytes: 16})
	defer func() { _ = conn.Close() }()

	// 只发头（声明 1000 字节），服务端应当在读载荷之前就拒绝。
	header := []byte{0x80 | opBinary, 0x80 | 126, 0x03, 0xE8, 0x11, 0x22, 0x33, 0x44}
	if _, err := client.Write(header); err != nil {
		t.Fatalf("写帧失败：%v", err)
	}
	if _, err := conn.ReadMessage(); err != ErrTooLarge {
		t.Fatalf("期望 ErrTooLarge，实际 %v", err)
	}
}

func TestWebSocketRejectsContinuationWithoutStart(t *testing.T) {
	conn, client, _ := dial(t, WSOptions{})
	defer func() { _ = conn.Close() }()

	if _, err := client.Write(clientFrame(true, opContinuation, []byte("orphan"))); err != nil {
		t.Fatalf("写帧失败：%v", err)
	}
	if _, err := conn.ReadMessage(); err == nil {
		t.Fatal("无起始帧的 continuation 必须被拒绝")
	}
}

func TestWebSocketPingPong(t *testing.T) {
	conn, client, clientReader := dial(t, WSOptions{})
	defer func() { _ = conn.Close() }()

	if _, err := client.Write(clientFrame(true, opPing, []byte("hb"))); err != nil {
		t.Fatalf("写 ping 失败：%v", err)
	}
	if _, err := client.Write(clientFrame(true, opBinary, []byte("data"))); err != nil {
		t.Fatalf("写数据帧失败：%v", err)
	}

	got, err := conn.ReadMessage()
	if err != nil {
		t.Fatalf("ReadMessage 失败：%v", err)
	}
	if string(got) != "data" {
		t.Fatalf("ping 应被透明处理，实际收到 %q", got)
	}

	opcode, _, payload, err := readServerFrame(clientReader)
	if err != nil {
		t.Fatalf("读 pong 失败：%v", err)
	}
	if opcode != opPong {
		t.Fatalf("期望 pong(0xA)，实际 0x%X", opcode)
	}
	if string(payload) != "hb" {
		t.Fatalf("pong 应回显 ping 载荷，实际 %q", payload)
	}
}

func TestWebSocketCloseFrameReturnsEOF(t *testing.T) {
	conn, client, clientReader := dial(t, WSOptions{})
	if _, err := client.Write(clientFrame(true, opClose, []byte{0x03, 0xE8})); err != nil {
		t.Fatalf("写 close 失败：%v", err)
	}
	if _, err := conn.ReadMessage(); err != io.EOF {
		t.Fatalf("期望 io.EOF，实际 %v", err)
	}
	opcode, _, _, err := readServerFrame(clientReader)
	if err != nil {
		t.Fatalf("读 close 回应失败：%v", err)
	}
	if opcode != opClose {
		t.Fatalf("服务端应回 close，实际 0x%X", opcode)
	}
}

func TestWebSocketWriteUsesExtendedLengths(t *testing.T) {
	conn, _, clientReader := dial(t, WSOptions{})
	defer func() { _ = conn.Close() }()

	// 126 编码（16 位长度）
	medium := bytes.Repeat([]byte("m"), 300)
	if err := conn.WriteMessage(medium); err != nil {
		t.Fatalf("写中等载荷失败：%v", err)
	}
	opcode, _, payload, err := readServerFrame(clientReader)
	if err != nil {
		t.Fatalf("读中等载荷失败：%v", err)
	}
	if opcode != opBinary || len(payload) != len(medium) {
		t.Fatalf("中等载荷不匹配：opcode=0x%X len=%d", opcode, len(payload))
	}

	// 127 编码（64 位长度）
	large := bytes.Repeat([]byte("L"), 70000)
	if err := conn.WriteMessage(large); err != nil {
		t.Fatalf("写大载荷失败：%v", err)
	}
	_, _, payload, err = readServerFrame(clientReader)
	if err != nil {
		t.Fatalf("读大载荷失败：%v", err)
	}
	if len(payload) != len(large) {
		t.Fatalf("大载荷长度不匹配：%d != %d", len(payload), len(large))
	}
}

func TestWebSocketCloseIsIdempotent(t *testing.T) {
	conn, _, _ := dial(t, WSOptions{})
	// 断言集与 NDJSON / WS 客户端一致（重复关不报错、关了写不进、错误可被看见）。
	assertCloseIsIdempotent(t, conn)
}

// ---------------------------------------------------------------------------
// 控制帧校验（QA F2）
//
// 背景：第一版 readFrame 只看 RSV/掩码/总长度，控制帧的 FIN 与 125 字节上限完全没检查。
// 后果是「200 字节 ping」能把服务端拖进无上限缓冲，而 FIN=0 的 ping（分片控制帧）
// 会被当成合法帧吞掉——两者都是 RFC6455 §5.5 明令禁止的。
// ---------------------------------------------------------------------------

func TestWebSocketRejectsOversizedPingPayload(t *testing.T) {
	conn, client, _ := dial(t, WSOptions{})
	defer func() { _ = conn.Close() }()

	writeAll(t, client, clientFrame(true, opPing, bytes.Repeat([]byte("p"), 200)))
	_, err := conn.ReadMessage()
	assertBadFrameMentions(t, err, "控制帧")
}

func TestWebSocketAcceptsMaxSizeControlPayload(t *testing.T) {
	// 125 字节是上限，允许（不能把合规的最大 ping 也拒掉，否则真实的 125 字节探针会断链）。
	conn, client, clientReader := dial(t, WSOptions{})
	defer func() { _ = conn.Close() }()

	payload := bytes.Repeat([]byte("p"), maxControlPayload)
	writeAll(t, client, append(clientFrame(true, opPing, payload), clientFrame(true, opBinary, []byte("ok"))...))
	if got := readMsg(t, conn); string(got) != "ok" {
		t.Fatalf("ping 应被透明处理，实际收到 %q", got)
	}
	opcode, _, echoed, err := readServerFrame(clientReader)
	if err != nil {
		t.Fatalf("读 pong 失败：%v", err)
	}
	if opcode != opPong || !bytes.Equal(echoed, payload) {
		t.Fatalf("pong 必须原样回显 %d 字节，实际 opcode=0x%X len=%d", len(payload), opcode, len(echoed))
	}
}

func TestWebSocketRejectsFragmentedControlFrame(t *testing.T) {
	conn, client, _ := dial(t, WSOptions{})
	defer func() { _ = conn.Close() }()

	writeAll(t, client, clientFrame(false, opPing, []byte("hb")))
	_, err := conn.ReadMessage()
	assertBadFrameMentions(t, err, "FIN")
}

func TestWebSocketRejectsInvalidCloseCode(t *testing.T) {
	cases := map[string][]byte{
		"1 字节载荷":    {0x03},
		"保留码 1005":  {0x03, 0xED},
		"未定义码 1004": {0x03, 0xEC},
		"应用码 2999":  {0x0B, 0xB7},
	}
	for name, payload := range cases {
		name, payload := name, payload
		t.Run(name, func(t *testing.T) {
			conn, client, _ := dial(t, WSOptions{})
			defer func() { _ = conn.Close() }()
			writeAll(t, client, clientFrame(true, opClose, payload))
			if _, err := conn.ReadMessage(); !errors.Is(err, ErrBadFrame) {
				t.Fatalf("非法 close 载荷 %v 必须被拒绝，实际 %v", payload, err)
			}
		})
	}
}

// ---------------------------------------------------------------------------
// 关闭语义（QA F3）
// ---------------------------------------------------------------------------

func TestWebSocketCloseSendsNormalCloseFrame(t *testing.T) {
	conn, _, clientReader := dial(t, WSOptions{})

	if err := conn.Close(); err != nil {
		t.Fatalf("Close 不该失败：%v", err)
	}
	opcode, _, payload, err := readServerFrame(clientReader)
	if err != nil {
		t.Fatalf("读 close 帧失败（说明 close 帧根本没发出去）：%v", err)
	}
	assertNormalCloseFrame(t, opcode, payload)
}

func TestWebSocketCloseReportsSendFailure(t *testing.T) {
	conn, client, _ := dial(t, WSOptions{})
	// 对端整体关闭 → 服务端写 close 帧必然失败。
	if err := client.Close(); err != nil {
		t.Fatalf("关闭客户端失败：%v", err)
	}
	err := conn.Close()
	if err == nil {
		t.Fatal("写 close 帧失败时 Close 必须返回错误（第一版用 `_ =` 把它吞掉了）")
	}
	if !errors.Is(err, io.ErrClosedPipe) {
		t.Fatalf("期望包装 io.ErrClosedPipe，实际 %v", err)
	}
	// 关键：第二次 Close 不能把「发不出去」这个结论抹成 nil —— 否则上层
	// （例如 app 里的连接清理日志）会看到一个假的成功。
	secondErr := conn.Close()
	if !errors.Is(secondErr, io.ErrClosedPipe) {
		t.Fatalf("重复 Close 必须返回同一份错误，实际 %v", secondErr)
	}
}

func TestWebSocketCloseSequenceRunsExactlyOnce(t *testing.T) {
	// sync.Once 的验收：关闭序列（发 close 帧 + 关底层连接）整体只跑一次。
	// 若有人把 sync.Once 去掉、改回「先 markClosed 再 writeFrame」的写法，
	// 这里拿不到 close 帧；若改成「每次 Close 都发一帧」，这里会数到 >1 帧。
	conn, _, clientReader := dial(t, WSOptions{})

	for round := 0; round < 3; round++ {
		if err := conn.Close(); err != nil {
			t.Fatalf("第 %d 次 Close 不该失败：%v", round+1, err)
		}
	}

	closeFrames := 0
	for {
		opcode, _, _, err := readServerFrame(clientReader)
		if err != nil {
			break // 服务端已关底层连接，读到这里就是序列结束
		}
		if opcode == opClose {
			closeFrames++
		}
	}
	if closeFrames != 1 {
		t.Fatalf("Close 三次应只发 1 个 close 帧，实际 %d 个", closeFrames)
	}
}

// recordingConn 记录「按 Write 调用顺序写出的帧 opcode」，用于验证帧序。
//
// 关键设计：Close 之后**仍然接受**写入并把帧记下来（不像真连接会返回 ErrClosed）。
// 这才能暴露「close 帧之后还写了 data 帧」——真连接会用写失败把违规伪装成一次正常错误，
// 而这里要的是「违规是否真的被发出去」这一事实。
type recordingConn struct {
	mu     sync.Mutex
	frames []byte
}

func (r *recordingConn) Write(data []byte) (int, error) {
	r.mu.Lock()
	defer r.mu.Unlock()
	if len(data) > 0 {
		r.frames = append(r.frames, data[0]&0x0F)
	}
	return len(data), nil
}

func (r *recordingConn) Read([]byte) (int, error) { return 0, io.EOF }

func (r *recordingConn) Close() error { return nil }

func (r *recordingConn) opcodes() []byte {
	r.mu.Lock()
	defer r.mu.Unlock()
	return append([]byte(nil), r.frames...)
}

// TestWebSocketCloseIsLastFrameUnderConcurrency 是 QA 复验提出的 TOCTOU 的永久回归。
//
// 缺陷形态（第一版）：writeFrame 里 `beginWrite()` 在**锁外**，通过之后才去拿 writeMu。
// 两步之间 Close 可以插进来：「关闸 → 写 close 帧 → 关连接」，随后那条已经越过闸门的
// WriteMessage 才拿到锁，把 data 帧写在 close 帧**之后** —— RFC6455 §5.5.1 明令禁止。
// 修复：闸门检查与写帧在同一把锁内（见 frameWriter.write 的注释）。
//
// 这是压力型用例（并发交错无法在无钩子的情况下确定性构造），但它断言的是**纯不变量**：
// close 帧必须是最后一帧，且 close 帧只能出现一次。跑 -race 更有意义。
func TestWebSocketCloseIsLastFrameUnderConcurrency(t *testing.T) {
	const rounds = 300
	payload := bytes.Repeat([]byte("x"), 1<<20) // 1MiB：组帧拷贝耗时可放大窗口
	for round := 0; round < rounds; round++ {
		recorder := &recordingConn{}
		conn := &wsConn{rwc: recorder, max: len(payload) + 1}

		var writeGroup sync.WaitGroup
		writeGroup.Add(1)
		var writeErr error
		go func() {
			defer writeGroup.Done()
			writeErr = conn.WriteMessage(payload)
		}()
		closeErr := conn.Close()
		writeGroup.Wait()

		if closeErr != nil {
			t.Fatalf("第 %d 轮 Close 失败：%v", round, closeErr)
		}
		// 写帧要么成功（此时它必然排在 close 帧**之前**，下面用帧序验证），
		// 要么被闸门挡掉（ErrClosed）。注意「写者一定拿到 ErrClosed」**不是**可断言的命题：
		// 写者先拿到 writeMu 时数据帧先出去、close 随后，这是完全合法的「写完再关」，
		// 强行要求 ErrClosed 会写出一条随机失败的用例。真正的不变量是帧序（见下）。
		if writeErr != nil && !errors.Is(writeErr, ErrClosed) {
			t.Fatalf("第 %d 轮 WriteMessage 返回了意外错误：%v", round, writeErr)
		}

		// 关闭后再写必须失败：这一条是确定性的（闸门已关、锁内检查），不依赖竞速。
		if err := conn.WriteMessage([]byte("after-close")); !errors.Is(err, ErrClosed) {
			t.Fatalf("第 %d 轮：关闭后写消息必须返回 ErrClosed，实际 %v", round, err)
		}

		opcodes := recorder.opcodes()
		if len(opcodes) == 0 {
			t.Fatalf("第 %d 轮一个帧都没写出去（close 帧丢了）", round)
		}
		if last := opcodes[len(opcodes)-1]; last != opClose {
			t.Fatalf("第 %d 轮 close 帧之后还有帧：帧序 %v", round, opcodes)
		}
		closeSeen := 0
		for _, opcode := range opcodes {
			if opcode == opClose {
				closeSeen++
			}
		}
		if closeSeen != 1 {
			t.Fatalf("第 %d 轮 close 帧应恰好 1 个，实际 %d（帧序 %v）", round, closeSeen, opcodes)
		}
	}
}
