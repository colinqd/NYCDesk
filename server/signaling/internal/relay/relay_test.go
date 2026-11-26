package relay

import (
	"bufio"
	"bytes"
	"context"
	"crypto/rand"
	"encoding/json"
	"fmt"
	"io"
	"log"
	"net"
	"net/http"
	"strings"
	"sync"
	"testing"
	"time"

	"nycdesk/signaling/internal/relaytoken"
)

// testSecret 与生产同一条校验路径（≥32 字节），只是值固定。
var testSecret = bytes.Repeat([]byte{0x6B}, relaytoken.MinSecretBytes)

// startRelay 起一个真监听的中继，返回实例与地址。
func startRelay(t *testing.T, mutate func(*Config)) (*Server, string) {
	t.Helper()
	// 逐字段赋值而不是一个字面量：日志泄漏门禁会把"含 log.New 的那条语句"整体扫一遍，
	// 字面量里的 Secret / PairTimeout 于是被当成"敏感标识符进了日志"（误报，但改法更清楚）。
	cfg := Config{}
	cfg.Listen = "127.0.0.1:0"
	cfg.Secret = testSecret
	cfg.PairTimeout = 2 * time.Second
	cfg.IdleTimeout = 5 * time.Second
	cfg.Logger = log.New(io.Discard, "", 0)
	if mutate != nil {
		mutate(&cfg)
	}
	server, err := New(cfg)
	if err != nil {
		t.Fatalf("New: %v", err)
	}
	ctx, cancel := context.WithCancel(context.Background())
	ready := make(chan string, 1)
	server.cfg.Ready = func(addr net.Addr) { ready <- addr.String() }
	go func() { _ = server.Run(ctx) }()
	t.Cleanup(func() {
		cancel()
		_ = server.Close()
	})
	select {
	case addr := <-ready:
		return server, addr
	case <-time.After(3 * time.Second):
		t.Fatal("中继 3s 内没有就绪")
		return nil, ""
	}
}

// issue 用给定 TTL 签一张票。ttl<0 表示"已过期"：用过去的时钟签发，
// 这样走的仍是真实签发路径，而不是手工改 exp 字段（改了就不是在测这个实现）。
func issue(t *testing.T, sid string, role relaytoken.Role, ttl time.Duration) string {
	t.Helper()
	now := time.Now
	if ttl < 0 {
		// 冻结在"过去的某一刻"再签发。闭包里直接引用 ttl 会被下面的取反正改写
		// （Go 闭包按变量捕获），那样签出来的是未来票 —— 这条用例会假绿。
		frozen := time.Now().Add(ttl - time.Minute)
		now = func() time.Time { return frozen }
		ttl = -ttl
	}
	issuer, err := relaytoken.NewIssuer(testSecret, ttl, now, rand.Reader)
	if err != nil {
		t.Fatalf("NewIssuer: %v", err)
	}
	token, _, err := issuer.Issue(relaytoken.Claims{
		SessionID: sid, HostDevice: "dev-host", ViewerDevice: "dev-view", Role: role,
	})
	if err != nil {
		t.Fatalf("Issue: %v", err)
	}
	return token
}

// preludeConn 是"已经过完前导、可以读业务字节"的连接。
//
// PAIRED 单独一步读：配对由**后到者**触发，所以只有两端都连上之后它才会到达。
// 把这两步糊在一起，测试自己就会把自己锁死（先到的那端永远等不到 PAIRED）。
type preludeConn struct {
	conn   net.Conn
	reader *bufio.Reader
}

func (c *preludeConn) waitPaired(t *testing.T) *bufferedConn {
	t.Helper()
	_ = c.conn.SetReadDeadline(time.Now().Add(5 * time.Second))
	line, err := c.reader.ReadString('\n')
	if err != nil || !strings.HasPrefix(line, preludePaired) {
		t.Fatalf("期望 %s，实际 %q（err=%v）", preludePaired, line, err)
	}
	_ = c.conn.SetDeadline(time.Time{})
	return &bufferedConn{conn: c.conn, reader: c.reader}
}

func (c *preludeConn) close() { _ = c.conn.Close() }

// dialOK 连上并读掉 OK 行；返回值可以继续按行读（等 PAIRED 或读 ERR）。
func dialOK(t *testing.T, addr, role, sid, token string) *preludeConn {
	t.Helper()
	conn, err := net.Dial("tcp", addr)
	if err != nil {
		t.Fatalf("连接中继失败：%v", err)
	}
	t.Cleanup(func() { _ = conn.Close() })
	_ = conn.SetDeadline(time.Now().Add(10 * time.Second))
	if _, err := conn.Write([]byte(fmt.Sprintf("%s %s %s %s\n", preludeMagic, role, sid, token))); err != nil {
		t.Fatalf("写前导失败：%v", err)
	}
	reader := bufio.NewReader(conn)
	reply, err := reader.ReadString('\n')
	if err != nil {
		t.Fatalf("读前导应答失败：%v", err)
	}
	if !strings.HasPrefix(reply, preludeOK) {
		t.Fatalf("期望 %s，实际 %q", preludeOK, reply)
	}
	return &preludeConn{conn: conn, reader: reader}
}

// paired 建一对已配对的会话（host 先到、viewer 后到，两端都读掉 PAIRED）。
func paired(t *testing.T, addr, sid string) (*bufferedConn, *bufferedConn) {
	t.Helper()
	host := dialOK(t, addr, string(relaytoken.RoleHost), sid, issue(t, sid, relaytoken.RoleHost, time.Minute))
	viewer := dialOK(t, addr, string(relaytoken.RoleViewer), sid, issue(t, sid, relaytoken.RoleViewer, time.Minute))
	return host.waitPaired(t), viewer.waitPaired(t)
}

// bufferedConn 把 bufio.Reader 包回 net.Conn，保证前导之后立刻到达的字节不丢。
type bufferedConn struct {
	conn   net.Conn
	reader *bufio.Reader
}

func (c *bufferedConn) Read(p []byte) (int, error)          { return c.reader.Read(p) }
func (c *bufferedConn) Write(p []byte) (int, error)         { return c.conn.Write(p) }
func (c *bufferedConn) Close() error                        { return c.conn.Close() }
func (c *bufferedConn) LocalAddr() net.Addr                 { return c.conn.LocalAddr() }
func (c *bufferedConn) RemoteAddr() net.Addr                { return c.conn.RemoteAddr() }
func (c *bufferedConn) SetDeadline(at time.Time) error      { return c.conn.SetDeadline(at) }
func (c *bufferedConn) SetReadDeadline(at time.Time) error  { return c.conn.SetReadDeadline(at) }
func (c *bufferedConn) SetWriteDeadline(at time.Time) error { return c.conn.SetWriteDeadline(at) }
func TestRelayPairsAndForwardsBytes(t *testing.T) {
	server, addr := startRelay(t, nil)

	host, viewer := paired(t, addr, "sess-happy")

	// 中继只搬字节：这里刻意发一份"看起来像协议帧"的载荷（u32 长度头 + 随机内容），
	// 如果中继哪天开始解析业务消息，它会在这里把字节改坏或拒收。
	payload := make([]byte, 1<<20)
	if _, err := rand.Read(payload); err != nil {
		t.Fatalf("生成随机载荷失败：%v", err)
	}
	payload[0], payload[1], payload[2], payload[3] = 0x10, 0x20, 0x00, 0x00

	writeErr := make(chan error, 2)
	go func() {
		_, err := host.Write(payload)
		writeErr <- err
	}()
	go func() {
		_, err := viewer.Write(payload)
		writeErr <- err
	}()

	got := make([]byte, len(payload))
	if _, err := io.ReadFull(viewer, got); err != nil {
		t.Fatalf("观众读回数据失败：%v", err)
	}
	if !bytes.Equal(got, payload) {
		t.Fatal("host → viewer 的字节被改动了（中继不允许修改载荷）")
	}
	if _, err := io.ReadFull(host, got); err != nil {
		t.Fatalf("被控端读回数据失败：%v", err)
	}
	if !bytes.Equal(got, payload) {
		t.Fatal("viewer → host 的字节被改动了（中继不允许修改载荷）")
	}
	for i := 0; i < 2; i++ {
		if err := <-writeErr; err != nil {
			t.Fatalf("发送方写入失败：%v", err)
		}
	}

	// 指标必须反映双向字节数（这是"真的过了一遍中继"的量化证据）。
	deadline := time.Now().Add(3 * time.Second)
	for time.Now().Before(deadline) {
		stats := server.Stats()
		if stats.BytesHostToViewer >= uint64(len(payload)) && stats.BytesViewerToHost >= uint64(len(payload)) {
			if stats.Sessions != 1 || stats.ActiveSessions != 1 {
				t.Fatalf("会话计数不对：sessions=%d active=%d", stats.Sessions, stats.ActiveSessions)
			}
			return
		}
		time.Sleep(10 * time.Millisecond)
	}
	stats := server.Stats()
	t.Fatalf("字节计数没有达到预期：h2v=%d v2h=%d（应为 %d）",
		stats.BytesHostToViewer, stats.BytesViewerToHost, len(payload))
}

func TestRejectsForgedToken(t *testing.T) {
	server, addr := startRelay(t, nil)
	valid := issue(t, "sess-forged", relaytoken.RoleHost, time.Minute)
	// 改签名段**中间**一个字符：base64 末字符带填充位，改末字符可能没改到有效比特。
	parts := strings.Split(valid, ".")
	if len(parts) != 3 {
		t.Fatalf("票据形态不对：%q", valid)
	}
	middle := []byte(parts[2])
	middle[len(middle)/2] ^= 0x01
	forged := parts[0] + "." + parts[1] + "." + string(middle)

	if reply := expectReject(t, addr, string(relaytoken.RoleHost), "sess-forged", forged); reply != reasonBadToken {
		t.Fatalf("伪造票据应回 %s，实际 %s", reasonBadToken, reply)
	}
	if got := server.Stats().RejectedByReason[reasonBadToken]; got != 1 {
		t.Fatalf("拒绝计数应为 1，实际 %d", got)
	}
}

func TestRejectsExpiredToken(t *testing.T) {
	_, addr := startRelay(t, nil)
	const sid = "sess-expired"
	expired := issue(t, sid, relaytoken.RoleHost, -2*time.Minute)
	if reply := expectReject(t, addr, string(relaytoken.RoleHost), sid, expired); reply != reasonExpired {
		t.Fatalf("过期票据应回 %s，实际 %s", reasonExpired, reply)
	}
}

func TestRejectsReplayedToken(t *testing.T) {
	_, addr := startRelay(t, nil)
	const sid = "sess-replay"

	token := issue(t, sid, relaytoken.RoleHost, time.Minute)
	first := dialOK(t, addr, string(relaytoken.RoleHost), sid, token)
	first.close()

	// 第二次用同一张票：必须拒。记账发生在票据被消费的那一刻，与第一次连接后来
	// 是活是死无关 —— 否则"连上再断"就能反复占用 host 位。
	if reply := expectReject(t, addr, string(relaytoken.RoleHost), sid, token); reply != reasonReplay {
		t.Fatalf("重放票据应回 %s，实际 %s", reasonReplay, reply)
	}
}

func TestRejectsCrossSessionAndWrongRole(t *testing.T) {
	_, addr := startRelay(t, nil)

	crossSession := issue(t, "sess-a", relaytoken.RoleHost, time.Minute)
	if reply := expectReject(t, addr, string(relaytoken.RoleHost), "sess-b", crossSession); reply != reasonSessionMis {
		t.Fatalf("跨会话挪用应回 %s，实际 %s", reasonSessionMis, reply)
	}

	wrongRole := issue(t, "sess-a", relaytoken.RoleHost, time.Minute)
	if reply := expectReject(t, addr, string(relaytoken.RoleViewer), "sess-a", wrongRole); reply != reasonRoleMis {
		t.Fatalf("跨角色挪用应回 %s，实际 %s", reasonRoleMis, reply)
	}
}

func TestRejectsBadPrelude(t *testing.T) {
	_, addr := startRelay(t, nil)
	conn, err := net.Dial("tcp", addr)
	if err != nil {
		t.Fatalf("连接中继失败：%v", err)
	}
	defer conn.Close()
	_ = conn.SetDeadline(time.Now().Add(5 * time.Second))
	if _, err := conn.Write([]byte("HELLO-WORLD\n")); err != nil {
		t.Fatalf("写前导失败：%v", err)
	}
	line, err := bufio.NewReader(conn).ReadString('\n')
	if err != nil {
		t.Fatalf("读应答失败：%v", err)
	}
	if !strings.HasPrefix(line, preludeError+" "+reasonBadPrelude) {
		t.Fatalf("畸形前导应回 %s，实际 %q", reasonBadPrelude, line)
	}
}

func TestSameRoleTwiceIsRejected(t *testing.T) {
	_, addr := startRelay(t, nil)
	const sid = "sess-dup-role"

	first := dialOK(t, addr, string(relaytoken.RoleHost), sid, issue(t, sid, relaytoken.RoleHost, time.Minute))
	defer first.close()
	// 第二个 host 位：它手里有**自己的一张有效票**，但仍然不该插进来。
	second := issue(t, sid, relaytoken.RoleHost, time.Minute)
	if reply := expectReject(t, addr, string(relaytoken.RoleHost), sid, second); reply != reasonRoleTaken {
		t.Fatalf("同角色第二次应回 %s，实际 %s", reasonRoleTaken, reply)
	}
}

func TestPairTimeout(t *testing.T) {
	server, addr := startRelay(t, func(cfg *Config) { cfg.PairTimeout = 80 * time.Millisecond })
	const sid = "sess-lonely"
	token := issue(t, sid, relaytoken.RoleHost, time.Minute)
	if reply := expectReject(t, addr, string(relaytoken.RoleHost), sid, token); reply != reasonPairTimeout {
		t.Fatalf("无人配对应回 %s，实际 %s", reasonPairTimeout, reply)
	}
	// 超时之后槽位必须被清掉，否则下一轮会话会卡在脏槽位上。
	if pending := server.Stats().PendingWaiters; pending != 0 {
		t.Fatalf("超时后不应残留等待中的槽位，实际 %d", pending)
	}
}

func TestHealthzAndMetrics(t *testing.T) {
	server, _ := startRelay(t, func(cfg *Config) { cfg.HookAddr = "127.0.0.1:0" })
	hook := server.HookAddr()
	if hook == nil {
		t.Fatal("健康检查没有起来")
	}
	body := httpGet(t, "http://"+hook.String()+"/healthz")
	var health map[string]any
	if err := json.Unmarshal(body, &health); err != nil {
		t.Fatalf("/healthz 不是 JSON：%v\n%s", err, body)
	}
	if health["status"] != "ok" {
		t.Fatalf("/healthz status=%v", health["status"])
	}
	metrics := string(httpGet(t, "http://"+hook.String()+"/metrics"))
	for _, name := range []string{
		"relay_conns_accepted_total",
		"relay_sessions_total",
		"relay_bytes_total{direction=\"host_to_viewer\"}",
		"relay_bytes_total{direction=\"viewer_to_host\"}",
	} {
		if !strings.Contains(metrics, name) {
			t.Fatalf("/metrics 缺 %s：\n%s", name, metrics)
		}
	}
}

// 背压：队列满 + 写端一个字节都推不动 → 必须在 WriteTimeout 内断开并计 stalled。
//
// 用假连接直接打 pumpDirection：真实 TCP 的内核缓冲会把"谁是瓶颈"掩盖掉，
// 而这里要断言的恰恰是"队列满了就停手"这个**代码级**保证。
func TestPumpStopsOnStalledPeerAndCounts(t *testing.T) {
	server, err := New(Config{Secret: testSecret, ChunkSize: 16, QueueDepth: 1, WriteTimeout: 40 * time.Millisecond})
	if err != nil {
		t.Fatalf("New: %v", err)
	}
	src := newFeeder(16)
	dst := newBlockingSink()
	defer dst.Close()
	done := make(chan struct{})
	var once sync.Once
	reason := ""
	stop := func(got string) { once.Do(func() { reason = got; close(done) }) }

	go server.pumpDirection(done, src, dst, stop, true)

	select {
	case <-done:
	case <-time.After(3 * time.Second):
		t.Fatal("对端僵死时 pumpDirection 没有自行收尾（会无限吃内存）")
	}
	if reason != reasonStalled {
		t.Fatalf("僵死原因应为 %s，实际 %q", reasonStalled, reason)
	}
	// 关键断言：读端停手了。上限是 QueueDepth + 写端正在写的那一块 + 竞态余量。
	// 若代码退化成无界缓冲，这里会看到几十块。
	if read := src.readCount(); read > 5 {
		t.Fatalf("队列满后读端仍在吞数据（读了 %d 块）——内存上限失效", read)
	}
}

// 写超时（真实 TCP 的表现）：SetWriteDeadline 到点返回超时，同样记 stalled。
func TestPumpWriteTimeoutIsStalled(t *testing.T) {
	server, err := New(Config{Secret: testSecret, ChunkSize: 16, QueueDepth: 4, WriteTimeout: time.Second})
	if err != nil {
		t.Fatalf("New: %v", err)
	}
	src := newFeeder(16)
	dst := &timeoutSink{}
	done := make(chan struct{})
	var once sync.Once
	reason := ""
	stop := func(got string) { once.Do(func() { reason = got; close(done) }) }

	go server.pumpDirection(done, src, dst, stop, true)
	select {
	case <-done:
	case <-time.After(3 * time.Second):
		t.Fatal("写超时后 pumpDirection 没有收尾")
	}
	if reason != reasonStalled {
		t.Fatalf("写超时应记 %s，实际 %q", reasonStalled, reason)
	}
}

// 空闲超时：配对成功后两端都不发字节，会话必须被断开（票据不会因为挂着而永久有效）。
func TestIdleTimeoutClosesSession(t *testing.T) {
	server, addr := startRelay(t, func(cfg *Config) { cfg.IdleTimeout = 120 * time.Millisecond })
	host, viewer := paired(t, addr, "sess-idle")

	_ = host.SetReadDeadline(time.Now().Add(3 * time.Second))
	if _, err := host.Read(make([]byte, 1)); err == nil {
		t.Fatal("空闲会话没有被断开（对端应收到 EOF）")
	}
	_ = viewer.SetReadDeadline(time.Now().Add(3 * time.Second))
	if _, err := viewer.Read(make([]byte, 1)); err == nil {
		t.Fatal("空闲会话没有被断开（观众侧应收到 EOF）")
	}
	deadline := time.Now().Add(2 * time.Second)
	for time.Now().Before(deadline) {
		if server.Stats().ClosedByReason[reasonIdle] >= 1 {
			return
		}
		time.Sleep(10 * time.Millisecond)
	}
	t.Fatalf("空闲关闭没有计入 idle：%v", server.Stats().ClosedByReason)
}

// ---- 测试用的小工具 ----

func expectReject(t *testing.T, addr, role, sid, token string) string {
	t.Helper()
	conn, err := net.Dial("tcp", addr)
	if err != nil {
		t.Fatalf("连接中继失败：%v", err)
	}
	defer conn.Close()
	_ = conn.SetDeadline(time.Now().Add(5 * time.Second))
	if _, err := conn.Write([]byte(fmt.Sprintf("%s %s %s %s\n", preludeMagic, role, sid, token))); err != nil {
		t.Fatalf("写前导失败：%v", err)
	}
	reader := bufio.NewReader(conn)
	// 鉴权成功的连接会先收到 OK，失败后才收到 ERR（同角色占位、配对超时都属这类）。
	// 所以必须读到 ERR 为止：只看第一行会把"先 OK 后 ERR"误判成通过，那是假绿。
	for attempt := 0; attempt < 4; attempt++ {
		line, err := reader.ReadString('\n')
		if err != nil {
			t.Fatalf("读应答失败：%v", err)
		}
		fields := strings.Fields(strings.TrimSpace(line))
		if len(fields) == 2 && fields[0] == preludeError {
			return fields[1]
		}
	}
	t.Fatal("4 行之内没有等到 ERR")
	return ""
}

func httpGet(t *testing.T, url string) []byte {
	t.Helper()
	response, err := http.Get(url)
	if err != nil {
		t.Fatalf("GET %s 失败：%v", url, err)
	}
	defer response.Body.Close()
	body, err := io.ReadAll(response.Body)
	if err != nil {
		t.Fatalf("读 %s 失败：%v", url, err)
	}
	if response.StatusCode != 200 {
		t.Fatalf("GET %s 状态码 %d：%s", url, response.StatusCode, body)
	}
	return body
}

// feeder 无限产出定长块，并记下被读走了多少块（用来量"背压是否真的停住了读端"）。
type feeder struct {
	size  int
	mu    sync.Mutex
	reads int
}

func newFeeder(size int) *feeder { return &feeder{size: size} }

func (f *feeder) Read(p []byte) (int, error) {
	f.mu.Lock()
	f.reads++
	f.mu.Unlock()
	n := len(p)
	if n > f.size {
		n = f.size
	}
	for i := 0; i < n; i++ {
		p[i] = byte(i)
	}
	// 稍作停顿，让"队列满"稳定发生，而不是让读端把 CPU 打满。
	time.Sleep(time.Millisecond)
	return n, nil
}

func (f *feeder) readCount() int {
	f.mu.Lock()
	defer f.mu.Unlock()
	return f.reads
}

func (f *feeder) Write(p []byte) (int, error)         { return len(p), nil }
func (f *feeder) Close() error                        { return nil }
func (f *feeder) LocalAddr() net.Addr                 { return fixedAddr("local") }
func (f *feeder) RemoteAddr() net.Addr                { return fixedAddr("remote") }
func (f *feeder) SetDeadline(at time.Time) error      { return nil }
func (f *feeder) SetReadDeadline(at time.Time) error  { return nil }
func (f *feeder) SetWriteDeadline(at time.Time) error { return nil }

// blockingSink 的 Write 一直阻塞（模拟"对端内核缓冲也满，一个字节都推不动"）。
type blockingSink struct {
	closed chan struct{}
	once   sync.Once
}

func newBlockingSink() *blockingSink { return &blockingSink{closed: make(chan struct{})} }

func (b *blockingSink) Read(p []byte) (int, error) {
	<-b.closed
	return 0, io.EOF
}

func (b *blockingSink) Write(p []byte) (int, error) {
	<-b.closed
	return 0, io.ErrClosedPipe
}

func (b *blockingSink) Close() error {
	b.once.Do(func() { close(b.closed) })
	return nil
}

func (b *blockingSink) LocalAddr() net.Addr                 { return fixedAddr("local") }
func (b *blockingSink) RemoteAddr() net.Addr                { return fixedAddr("remote") }
func (b *blockingSink) SetDeadline(at time.Time) error      { return nil }
func (b *blockingSink) SetReadDeadline(at time.Time) error  { return nil }
func (b *blockingSink) SetWriteDeadline(at time.Time) error { return nil }

// timeoutSink 的 Write 立刻返回超时错误（真实 TCP 在 SetWriteDeadline 到点后的行为）。
type timeoutSink struct{}

func (t *timeoutSink) Read(p []byte) (int, error)          { time.Sleep(time.Hour); return 0, io.EOF }
func (t *timeoutSink) Write(p []byte) (int, error)         { return 0, timeoutError{} }
func (t *timeoutSink) Close() error                        { return nil }
func (t *timeoutSink) LocalAddr() net.Addr                 { return fixedAddr("local") }
func (t *timeoutSink) RemoteAddr() net.Addr                { return fixedAddr("remote") }
func (t *timeoutSink) SetDeadline(at time.Time) error      { return nil }
func (t *timeoutSink) SetReadDeadline(at time.Time) error  { return nil }
func (t *timeoutSink) SetWriteDeadline(at time.Time) error { return nil }

// timeoutError 让错误看起来像 net.Error 超时（平台实现就是这么报的）。
type timeoutError struct{}

func (timeoutError) Error() string   { return "i/o timeout" }
func (timeoutError) Timeout() bool   { return true }
func (timeoutError) Temporary() bool { return true }

type fixedAddr string

func (a fixedAddr) Network() string { return "tcp" }
func (a fixedAddr) String() string  { return string(a) }
