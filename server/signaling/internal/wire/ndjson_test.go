package wire

import (
	"bufio"
	"bytes"
	"encoding/json"
	"fmt"
	"io"
	"strings"
	"sync"
	"testing"
)

// ---------------------------------------------------------------------------
// 测试用的内存管道
//
// 为什么不用 net.Pipe：net.Pipe 是无缓冲的，写会一直阻塞到对端读，测试必须靠 goroutine
// 编排，容易死锁也容易 flaky。这里的 memPipe 写不阻塞、读阻塞（bufio 语义），
// 于是所有收发用例都能写成「先写、再读」的直线代码。
// ws_test.go 也复用它（同包内共用）。
// ---------------------------------------------------------------------------

type memPipe struct {
	mu     sync.Mutex
	cond   *sync.Cond
	buffer bytes.Buffer
	closed bool
}

func newMemPipe() *memPipe {
	pipe := &memPipe{}
	pipe.cond = sync.NewCond(&pipe.mu)
	return pipe
}

func (m *memPipe) Write(p []byte) (int, error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	if m.closed {
		return 0, io.ErrClosedPipe
	}
	m.buffer.Write(p)
	m.cond.Broadcast()
	return len(p), nil
}

func (m *memPipe) Read(p []byte) (int, error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	for m.buffer.Len() == 0 && !m.closed {
		m.cond.Wait()
	}
	if m.buffer.Len() == 0 {
		return 0, io.EOF
	}
	return m.buffer.Read(p)
}

func (m *memPipe) Close() error {
	m.mu.Lock()
	defer m.mu.Unlock()
	m.closed = true
	m.cond.Broadcast()
	return nil
}

// pipeEnd 一端：从 r 读、往 w 写。
type pipeEnd struct {
	r *memPipe
	w *memPipe
}

func (p *pipeEnd) Read(b []byte) (int, error)  { return p.r.Read(b) }
func (p *pipeEnd) Write(b []byte) (int, error) { return p.w.Write(b) }
func (p *pipeEnd) Close() error {
	err := p.r.Close()
	if closeErr := p.w.Close(); err == nil {
		err = closeErr
	}
	return err
}

// newPipePair 返回 (client, server) 两个端点。
func newPipePair() (*pipeEnd, *pipeEnd) {
	clientToServer := newMemPipe()
	serverToClient := newMemPipe()
	client := &pipeEnd{r: serverToClient, w: clientToServer}
	server := &pipeEnd{r: clientToServer, w: serverToClient}
	return client, server
}

// ---------------------------------------------------------------------------
// NDJSON
// ---------------------------------------------------------------------------

func TestNDJSONRoundTrip(t *testing.T) {
	client, server := newPipePair()
	conn := NewNDJSON(server)

	payload := []byte(`{"id":101,"body":{"device_id":"dev-1"}}`)
	writeAll(t, client, []byte(string(payload)+"\n"))
	got := readMsg(t, conn)
	if !bytes.Equal(got, payload) {
		t.Fatalf("载荷不一致：got %q want %q", got, payload)
	}
}

func TestNDJSONMultipleMessagesInOneWrite(t *testing.T) {
	client, server := newPipePair()
	conn := NewNDJSON(server)
	writeAll(t, client, []byte("a\nb\nc\n"))
	for _, want := range []string{"a", "b", "c"} {
		got, err := conn.ReadMessage()
		if err != nil {
			t.Fatalf("ReadMessage(%s) 失败：%v", want, err)
		}
		if string(got) != want {
			t.Fatalf("got %q want %q", got, want)
		}
	}
}

func TestNDJSONSkipsEmptyLinesAndTrimsCRLF(t *testing.T) {
	client, server := newPipePair()
	conn := NewNDJSON(server)
	writeAll(t, client, []byte("\n\r\n  \nfirst\r\n"))
	got := readMsg(t, conn)
	if string(got) != "first" {
		t.Fatalf("got %q want %q", got, "first")
	}
}

func TestNDJSONRejectsOversizedRead(t *testing.T) {
	client, server := newPipePair()
	conn := NewNDJSONWithLimit(server, 8)
	if _, err := client.Write([]byte(strings.Repeat("x", 32) + "\n")); err != nil {
		t.Fatalf("写入失败：%v", err)
	}
	if _, err := conn.ReadMessage(); err != ErrTooLarge {
		t.Fatalf("期望 ErrTooLarge，实际 %v", err)
	}
}

func TestNDJSONRejectsOversizedWrite(t *testing.T) {
	conn := NewNDJSONWithLimit(nil, 8)
	// nil 底层：只要触发上限就不该碰到底层 Write。
	err := conn.WriteMessage([]byte(strings.Repeat("y", 32)))
	if err != ErrTooLarge {
		t.Fatalf("期望 ErrTooLarge，实际 %v", err)
	}
}

func TestNDJSONWriteMessageAddsNewline(t *testing.T) {
	client, server := newPipePair()
	conn := NewNDJSON(server)
	if err := conn.WriteMessage([]byte("hello")); err != nil {
		t.Fatalf("WriteMessage 失败：%v", err)
	}
	line, err := bufio.NewReader(client).ReadString('\n')
	if err != nil {
		t.Fatalf("读失败：%v", err)
	}
	if line != "hello\n" {
		t.Fatalf("got %q want %q", line, "hello\n")
	}
}

func TestNDJSONLastLineWithoutNewline(t *testing.T) {
	client, server := newPipePair()
	conn := NewNDJSON(server)
	if _, err := client.Write([]byte("tail")); err != nil {
		t.Fatalf("写入失败：%v", err)
	}
	_ = client.Close() // 对端关闭 → 半行也能作为一条消息返回

	got, err := conn.ReadMessage()
	if err != nil {
		t.Fatalf("ReadMessage 失败：%v", err)
	}
	if string(got) != "tail" {
		t.Fatalf("got %q want %q", got, "tail")
	}
	if _, err := conn.ReadMessage(); err != io.EOF {
		t.Fatalf("期望 io.EOF，实际 %v", err)
	}
}

func TestNDJSONCloseIsIdempotent(t *testing.T) {
	_, server := newPipePair()
	// 断言集与 WS 服务端/客户端一致：三种承载的关闭语义必须是同一套（F3）。
	assertCloseIsIdempotent(t, NewNDJSON(server))
}

func TestNDJSONConcurrentWritesDoNotInterleave(t *testing.T) {
	client, server := newPipePair()
	conn := NewNDJSON(server)

	const writers = 10
	var wg sync.WaitGroup
	wg.Add(writers)
	for index := 0; index < writers; index++ {
		go func(id int) {
			defer wg.Done()
			payload := fmt.Sprintf(`{"writer":%d,"data":"%s"}`, id, strings.Repeat("z", 64))
			if err := conn.WriteMessage([]byte(payload)); err != nil {
				t.Errorf("并发写入失败：%v", err)
			}
		}(index)
	}
	wg.Wait()

	// 从客户端一侧逐行读：10 条消息必须每条都是完整 JSON（不能被打散/串行化破坏）。
	reader := bufio.NewReader(client)
	seen := make(map[int]bool)
	for index := 0; index < writers; index++ {
		line, err := reader.ReadString('\n')
		if err != nil {
			t.Fatalf("第 %d 条读取失败：%v", index, err)
		}
		var decoded struct {
			Writer int `json:"writer"`
		}
		if err := json.Unmarshal([]byte(strings.TrimSpace(line)), &decoded); err != nil {
			t.Fatalf("第 %d 条不是合法 JSON（说明并发写被打散）：%q", index, line)
		}
		seen[decoded.Writer] = true
	}
	if len(seen) != writers {
		t.Fatalf("期望 %d 个不同 writer，实际 %d", writers, len(seen))
	}
}
