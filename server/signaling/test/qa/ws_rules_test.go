// QA regression（F2/F3 补充）：控制帧边界、关闭语义的对抗用例。
//
// 与 qa_test.go 同一包，复用其 dialWS/writeFrame/readFrame 三个自写夹具；
// 不复用 internal/wire 的解码器（否则等于用被测代码验证被测代码）。
package qa_test

import (
	"bytes"
	"encoding/base64"
	"encoding/binary"
	"errors"
	"io"
	"sync"
	"testing"
	"time"

	"nycdesk/signaling/internal/wire"
)

// TestWSControlFrameSizeBoundary：控制帧载荷上限是 125 字节（RFC6455 §5.5）。
//   - 125 → 必须接受并回 pong（合规上限不能被顺手拒掉）
//   - 126 → 必须断开
func TestWSControlFrameSizeBoundary(t *testing.T) {
	t.Run("125字节必须接受", func(t *testing.T) {
		payload := bytes.Repeat([]byte{'p'}, 125)
		opcode, got, err := pingThenRead(t, true, 0x9, payload)
		if err != nil {
			t.Fatalf("125 字节 ping 被拒（合规上限不能拒）：%v", err)
		}
		if opcode != 0xA || !bytes.Equal(got, payload) {
			t.Fatalf("pong = opcode 0x%X / %d 字节", opcode, len(got))
		}
	})

	t.Run("126字节必须断开", func(t *testing.T) {
		if _, _, err := pingThenRead(t, true, 0x9, bytes.Repeat([]byte{'p'}, 126)); err == nil {
			t.Fatal("126 字节 ping 未被断开")
		}
	})
}

// TestWSControlFrameMustNotFragment：控制帧 FIN 必须为 1（§5.5）。
func TestWSControlFrameMustNotFragment(t *testing.T) {
	for _, name := range []string{"ping", "close"} {
		t.Run(name+"_FIN=0", func(t *testing.T) {
			opcode := byte(0x9)
			payload := []byte("x")
			if name == "close" {
				opcode = 0x8
				payload = []byte{0x03, 0xE8}
			}
			if _, _, err := pingThenRead(t, false, opcode, payload); err == nil {
				t.Fatalf("FIN=0 的 %s 未被拒绝", name)
			}
		})
	}
}

// TestWSCloseExactlyOneFrame：Close 连调 3 次只能产生 1 个 close 帧（幂等）。
func TestWSCloseExactlyOneFrame(t *testing.T) {
	_, client, ws := newWSLink(t)

	var wg sync.WaitGroup
	for i := 0; i < 3; i++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			_ = ws.Close()
		}()
	}
	wg.Wait()

	client.setDeadline(2 * time.Second)
	frames := 0
	for {
		_, opcode, _, err := client.readFrame()
		if err != nil {
			break
		}
		if opcode == 0x8 {
			frames++
		}
	}
	if frames != 1 {
		t.Fatalf("并发 Close×3 产生了 %d 个 close 帧，期望 1", frames)
	}
}

// TestWSCloseAfterPeerGoneReportsError：对端先断时 Close 必须把"发不出去"报出来，
// 不能被第二次调用或 `_ =` 吞成 nil。
func TestWSCloseAfterPeerGoneReportsError(t *testing.T) {
	_, client, ws := newWSLink(t)

	_ = client.conn.Close() // 对端先走
	time.Sleep(50 * time.Millisecond)

	first := ws.Close()
	second := ws.Close()
	if first == nil && second == nil {
		t.Fatal("对端已断，Close 仍返回 nil —— 关闭失败被吞掉了")
	}
	if first == nil || second == nil {
		t.Fatalf("两次 Close 结果不一致（first=%v second=%v）：第二次抹掉了第一次的错误", first, second)
	}
}

// ---------------------------------------------------------------------------
// TOCTOU：Close 与 WriteMessage 并发时，close 帧之后不得再出现数据帧
// ---------------------------------------------------------------------------

// recordingRWC 是一个"假连接"：只服务握手读取，然后记录所有写出的字节。
// 用它才能观察帧的**顺序**（socket 一关就什么都看不到了）。
type recordingRWC struct {
	mu       sync.Mutex
	written  []byte
	pending  []byte
	readOnce bool
	// 只用于「确定性交错」用例：第一个写者会阻塞在 Write 里，直到用例放行。
	blockCh chan struct{}
	entered chan struct{}
	blocked bool
}

func (r *recordingRWC) Read(p []byte) (int, error) {
	r.mu.Lock()
	defer r.mu.Unlock()
	if !r.readOnce {
		r.readOnce = true
		key := base64.StdEncoding.EncodeToString([]byte("0123456789abcdef"))
		r.pending = []byte("GET /qa HTTP/1.1\r\n" +
			"Host: qa.local\r\n" +
			"Upgrade: websocket\r\n" +
			"Connection: Upgrade\r\n" +
			"Sec-WebSocket-Version: 13\r\n" +
			"Sec-WebSocket-Key: " + key + "\r\n\r\n")
	}
	if len(r.pending) == 0 {
		return 0, io.EOF
	}
	n := copy(p, r.pending)
	r.pending = r.pending[n:]
	return n, nil
}

func (r *recordingRWC) Write(p []byte) (int, error) {
	if r.blockCh != nil && !r.blocked {
		r.mu.Lock()
		r.blocked = true
		r.mu.Unlock()
		r.entered <- struct{}{} // 告诉用例「已经有写者在 Write 里了」
		<-r.blockCh             // 等用例放行
	}
	r.mu.Lock()
	defer r.mu.Unlock()
	r.written = append(r.written, p...)
	return len(p), nil
}

func (r *recordingRWC) Close() error { return nil }

// opcodes 按出现顺序解出帧的操作码（服务端→客户端不掩码，长度最多 127 扩展）。
func (r *recordingRWC) opcodes(t *testing.T) []byte {
	t.Helper()
	r.mu.Lock()
	defer r.mu.Unlock()
	buf := r.written
	// 握手响应（HTTP/1.1 101 ...\r\n\r\n）也走 Write，先切掉
	if i := bytes.Index(buf, []byte("\r\n\r\n")); i >= 0 {
		buf = buf[i+4:]
	}
	var out []byte
	for len(buf) > 0 {
		if len(buf) < 2 {
			t.Fatalf("帧头不完整，剩余 %d 字节", len(buf))
		}
		out = append(out, buf[0]&0x0F)
		length := uint64(buf[1] & 0x7F)
		idx := 2
		switch length {
		case 126:
			length = uint64(binary.BigEndian.Uint16(buf[2:4]))
			idx = 4
		case 127:
			length = binary.BigEndian.Uint64(buf[2:10])
			idx = 10
		}
		if buf[1]&0x80 != 0 { // 掩码位：本用例不会出现，但解出来更严谨
			idx += 4
		}
		idx += int(length)
		if idx > len(buf) {
			t.Fatalf("帧体不完整：需要 %d，实际 %d", idx, len(buf))
		}
		buf = buf[idx:]
	}
	return out
}

// TestWSCloseIsLastFrameUnderConcurrency：契约是「close 帧必须是最后一帧、且恰好 1 个」。
//
// 注意断言口径（team-lead 更正过、我也同意）：
//
//	**不能**断言"所有并发写者都拿到 ErrClosed" —— 写者先拿锁时数据帧先出、close 随后，是合法时序。
//	唯一不变量是帧序。只有"Close 返回之后再写"才必然 ErrClosed（见下一个用例）。
//
// 强度边界：这是统计性的，不是确定性证明。检测能力依赖「大载荷组帧拷贝」把交错窗口放大，
// 本机 300 轮 × 1MiB 未复现；工程师把实现改回旧形态时第 0 轮即命中（帧序 [8 2]）。
func TestWSCloseIsLastFrameUnderConcurrency(t *testing.T) {
	const rounds = 300
	payload := bytes.Repeat([]byte{0xA5}, 1<<20) // 1MiB：放大组帧拷贝窗口
	violations := 0
	var example []byte

	for round := 0; round < rounds; round++ {
		rwc := &recordingRWC{}
		conn, err := wire.NewWebSocketServer(rwc, wire.WSOptions{})
		if err != nil {
			t.Fatalf("握手失败：%v", err)
		}
		var wg sync.WaitGroup
		wg.Add(1)
		go func() {
			defer wg.Done()
			_ = conn.WriteMessage(payload)
		}()
		_ = conn.Close()
		wg.Wait()

		ops := rwc.opcodes(t)
		closeCount := 0
		closeAt := -1
		for i, op := range ops {
			if op == 0x8 {
				closeCount++
				closeAt = i
			}
		}
		if closeCount != 1 {
			t.Fatalf("第 %d 轮 close 帧出现 %d 次（期望 1）：帧序 %v", round, closeCount, ops)
		}
		for _, op := range ops[closeAt+1:] {
			if op == 0x1 || op == 0x2 || op == 0x0 {
				violations++
				example = ops
				break
			}
		}
	}
	if violations > 0 {
		t.Fatalf("%d/%d 轮出现「close 之后还有数据帧」：示例 %v", violations, rounds, example)
	}
	t.Logf("%d 轮 × 1MiB：close 恒为最后一帧且恰好 1 个（统计性，非确定性证明）", rounds)
}

// TestWSWriteAfterCloseRejected：确定性的那部分契约 —— Close 返回之后再写必 ErrClosed，
// 且线上不得再多出任何帧。这条不依赖调度，任何实现只要闸门正确就必须过。
func TestWSWriteAfterCloseRejected(t *testing.T) {
	rwc := &recordingRWC{}
	conn, err := wire.NewWebSocketServer(rwc, wire.WSOptions{})
	if err != nil {
		t.Fatalf("握手失败：%v", err)
	}
	if err := conn.Close(); err != nil {
		t.Fatalf("Close: %v", err)
	}
	before := len(rwc.opcodes(t))

	for i := 0; i < 5; i++ {
		err := conn.WriteMessage([]byte("after-close"))
		if !errors.Is(err, wire.ErrClosed) {
			t.Fatalf("Close 之后第 %d 次写返回 %v，期望 ErrClosed", i+1, err)
		}
	}
	ops := rwc.opcodes(t)
	if len(ops) != before {
		t.Fatalf("Close 之后的写仍然产生了帧：帧序 %v", ops)
	}
	if len(ops) == 0 || ops[len(ops)-1] != 0x8 {
		t.Fatalf("最后一帧不是 close：帧序 %v", ops)
	}
}

// TestWSCloseWaitsForInFlightWrite：确定性的顺序用例 —— 已经进入 Write 的数据帧
// 必须完整写完后 close 才能出队（close 不得"插队"）。用阻塞式假连接构造，不依赖调度。
func TestWSCloseWaitsForInFlightWrite(t *testing.T) {
	rwc := &recordingRWC{}
	conn, err := wire.NewWebSocketServer(rwc, wire.WSOptions{})
	if err != nil {
		t.Fatalf("握手失败：%v", err)
	}
	// 握手响应已经写完，现在才武装"阻塞写"，否则会把 101 响应也挡住。
	rwc.blockCh = make(chan struct{})
	rwc.entered = make(chan struct{}, 1)

	writeDone := make(chan error, 1)
	go func() { writeDone <- conn.WriteMessage([]byte("payload")) }()

	select {
	case <-rwc.entered: // 写者已持有锁并在 Write 里阻塞
	case <-time.After(2 * time.Second):
		t.Fatal("写者没有进入 Write")
	}

	closeDone := make(chan struct{})
	go func() { _ = conn.Close(); close(closeDone) }()

	// Close 此时必然阻塞在 writeMu 上：300ms 内不该完成
	select {
	case <-closeDone:
		t.Fatal("Close 在数据帧写出之前就完成了 —— close 插队了")
	case <-time.After(300 * time.Millisecond):
	}

	close(rwc.blockCh) // 放行数据帧
	if err := <-writeDone; err != nil {
		t.Fatalf("在途写失败：%v", err)
	}
	select {
	case <-closeDone:
	case <-time.After(2 * time.Second):
		t.Fatal("数据帧写完后 Close 没完成")
	}

	ops := rwc.opcodes(t)
	if len(ops) < 2 || ops[0] != 0x2 || ops[len(ops)-1] != 0x8 {
		t.Fatalf("帧序 = %v，期望 [binary..., close]", ops)
	}
}
