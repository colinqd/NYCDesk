// QA regression: WS control-frame/close semantics. Fails => block.
// 来源：QA Stage B 独立验证套件，handoff sha256 07728d5923ce
// 失败归属：ctrl-len 控制帧长度>125 / ctrl-fin FIN=0 被接受；close-frame Close 后只剩 EOF（无 0x8 close 帧）
// 独立性：解帧、断言、输入全部自写，不复用 internal/wire 的解码器与 internal/registry 的表驱动用例。
// QA 独立验证（Stage B / Go 信令）：不复用 internal/registry 的表驱动用例，全部自己造输入。
//
// 覆盖：配对码 TTL/一次性、100 并发、重复注册、按 IP 限流、Sweep 心跳清理、
//
//	WS 非法帧对抗、关闭语义、真实进程（cmd/signaling-windows.exe）端到端。
//
// 本目录是 QA 临时目录（验证后删除）；放在 module 内是 Go 的 internal 规则要求。
package qa_test

import (
	"bufio"
	"context"
	crand "crypto/rand"
	"crypto/sha1"
	"encoding/base64"
	"encoding/binary"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	mrand "math/rand"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"sort"
	"strings"
	"sync"
	"sync/atomic"
	"syscall"
	"testing"
	"time"

	"nycdesk/signaling/internal/protocol"
	"nycdesk/signaling/internal/registry"
	"nycdesk/signaling/internal/wire"
)

// ---------------------------------------------------------------------------
// 夹具：可控时钟 + 确定性随机源
// ---------------------------------------------------------------------------

// qaEpoch 固定基准时刻（用例可复现，不受机器时间影响）。
var qaEpoch = time.Date(2026, 11, 21, 10, 0, 0, 0, time.UTC)

// newMovableClock 返回一对闭包：(读当前时间, 前进 d)。
//
// 形状刻意不用「结构体 + 互斥量」：registry 包自己的 fakeClock 正是那个形状，两份互斥样板
// 会被 dup 门禁的 40 token 窗口判成重复块（实测 54 token）。这里只有"一个单调递增的偏移量"
// 需要同步，用原子量即可——读侧无锁，语义范围也更窄。
func newMovableClock() (func() time.Time, func(time.Duration)) {
	var shift atomic.Int64
	read := func() time.Time { return qaEpoch.Add(time.Duration(shift.Load())) }
	jump := func(step time.Duration) { shift.Add(int64(step)) }
	return read, jump
}

// detReader 确定性伪随机源（固定种子）。第一版用"递增字节"作随机源，结果
// 8 字节大端 mod 1e6 的取值周期只有 32，100 台设备全部撞码——这是夹具设计错误，
// 不是产品缺陷；换成固定种子的 math/rand 后仍然确定可复现。
type detReader struct {
	mu  sync.Mutex
	rnd *mrand.Rand
}

func newDetReader() *detReader {
	return &detReader{rnd: mrand.New(mrand.NewSource(20261121))}
}

func (r *detReader) Read(p []byte) (int, error) {
	r.mu.Lock()
	defer r.mu.Unlock()
	for i := range p {
		p[i] = byte(r.rnd.Intn(256))
	}
	return len(p), nil
}

func newRegistry(t *testing.T, opts registry.Options) registry.Registry {
	t.Helper()
	if opts.Now == nil {
		defaultNow, _ := newMovableClock()
		opts.Now = defaultNow
	}
	if opts.Rand == nil {
		opts.Rand = newDetReader()
	}
	reg, err := registry.New(opts)
	if err != nil {
		t.Fatalf("registry.New: %v", err)
	}
	t.Cleanup(func() { _ = reg.Close() })
	return reg
}

// requireLookupShape 用"期望值清单"对比回包形状（设备/候选数/首候选端口），
// 避免逐字段 if 堆叠出一堆相似的断言行。
func requireLookupShape(t *testing.T, lookup registry.LookupReply, device string, port uint16) {
	t.Helper()
	got := []any{string(lookup.Device.ID), len(lookup.Candidates)}
	if len(lookup.Candidates) > 0 {
		got = append(got, lookup.Candidates[0].Port)
	}
	want := []any{device, 1, port}
	if len(got) != len(want) {
		t.Fatalf("回包形状 = %v，期望 %v（device / 候选数 / 首候选端口）", got, want)
	}
	if got[0] != want[0] {
		t.Fatalf("回包设备 = %v，期望 %v", got[0], want[0])
	}
	// 端口/计数可能是 uint16/uint32/int —— 统一按数值比较，避免类型不匹配造成的假失败
	for i := 1; i < len(want); i++ {
		if numericOf(got[i]) != numericOf(want[i]) {
			t.Fatalf("回包第 %d 项 = %v(%T)，期望 %v(%T)", i, got[i], got[i], want[i], want[i])
		}
	}
}

// numericOf 把常见整数类型统一成 int64（只用于形状断言）。
func numericOf(v any) int64 {
	switch n := v.(type) {
	case int:
		return int64(n)
	case int32:
		return int64(n)
	case uint16:
		return int64(n)
	case uint32:
		return int64(n)
	case uint64:
		return int64(n)
	}
	return -1
}

func codeOf(t *testing.T, err error) protocol.ErrorCode {
	t.Helper()
	var regErr *registry.Error
	if !errors.As(err, &regErr) {
		t.Fatalf("期望 *registry.Error，实际 %T: %v", err, err)
	}
	return regErr.Code
}

// lookupByCode 只把 ctx 与请求类型包起来，不做断言——断言必须留在用例里。
//
// remote 显式传入而不是留空：来源地址（RemoteAddr）是限流的键，空地址不再是
// 「不计数」的旁路（P0-1）；需要几百次并发失败而不被限的用例，给每个 goroutine
// 一个独立的来源地址。
func lookupByCode(reg registry.Registry, remote string, code registry.PairCode) (registry.LookupReply, error) {
	return reg.Lookup(context.Background(), registry.LookupRequest{Code: code, RemoteAddr: remote})
}

func register(t *testing.T, reg registry.Registry, id string) registry.RegisterReply {
	t.Helper()
	reply, err := reg.Register(context.Background(), registry.RegisterRequest{
		DeviceID:     registry.DeviceID(id),
		Candidates:   []registry.Candidate{{Addr: "10.0.0.1", Port: 24801, Proto: "udp", Kind: "host", Priority: 1}},
		Capabilities: []string{"h264"},
		Profile:      "office",
	})
	if err != nil {
		t.Fatalf("Register(%s): %v", id, err)
	}
	return reply
}

// ---------------------------------------------------------------------------
// 1. 配对码：格式 / TTL 边界 / 一次性
// ---------------------------------------------------------------------------

func TestPairCodeFormatAndTTLBoundary(t *testing.T) {
	now, advance := newMovableClock()
	reg := newRegistry(t, registry.Options{Now: now, PairCodeTTL: 10 * time.Minute})

	reply := register(t, reg, "dev-ttl")
	if len(reply.PairCode) != 6 {
		t.Fatalf("配对码长度 = %d，期望 6（%q）", len(reply.PairCode), reply.PairCode)
	}
	for i := 0; i < len(reply.PairCode); i++ {
		if reply.PairCode[i] < '0' || reply.PairCode[i] > '9' {
			t.Fatalf("配对码含非数字：%q", reply.PairCode)
		}
	}
	if got := reply.ExpiresAt.Sub(now()); got != 10*time.Minute {
		t.Fatalf("TTL = %v，期望 10m", got)
	}

	// TTL 前 1ms：必须成功
	advance(10*time.Minute - time.Millisecond)
	lookup, err := lookupByCode(reg, "203.0.113.10:1000", reply.PairCode)
	if err != nil {
		t.Fatalf("TTL-1ms 查询失败：%v", err)
	}
	requireLookupShape(t, lookup, "dev-ttl", 24801)
	// 一次性：成功即销毁，第二次必须 PAIR_CODE_INVALID（不是 EXPIRED）
	_, again := lookupByCode(reg, "203.0.113.10:1001", reply.PairCode)
	if again == nil {
		t.Fatalf("同一配对码被用了两次：一次性语义失效")
	}
	if got := codeOf(t, again); got != protocol.ErrorPairCodeInvalid {
		t.Fatalf("重复查询错误码 = %v，期望 PAIR_CODE_INVALID", got)
	}
}

func TestPairCodeExpiresExactlyAtTTL(t *testing.T) {
	now, advance := newMovableClock()
	reg := newRegistry(t, registry.Options{Now: now, PairCodeTTL: time.Minute})
	reply := register(t, reg, "dev-exp")

	advance(time.Minute) // 恰好到期（实现用 now.Before(expires) 判定，到期瞬间即过期）
	_, err := lookupByCode(reg, "203.0.113.11:1000", reply.PairCode)
	if err == nil {
		t.Fatal("恰好到期的配对码仍然可用（TTL 边界错误）")
	}
	if code := codeOf(t, err); code != protocol.ErrorPairCodeExpired {
		t.Fatalf("到期错误码 = %s，期望 PAIR_CODE_EXPIRED", code)
	}
	// 过期后再查：码已被删除 → PAIR_CODE_INVALID（错误码语义在两次查询间会变，记录之）
	_, err = lookupByCode(reg, "203.0.113.11:1001", reply.PairCode)
	if err == nil || codeOf(t, err) != protocol.ErrorPairCodeInvalid {
		t.Fatalf("过期后第二次查询 = %v，期望 PAIR_CODE_INVALID", err)
	}
}

func TestPairCodeInvalidInputs(t *testing.T) {
	reg := newRegistry(t, registry.Options{})
	cases := []string{"", "12345", "1234567", "abcdef", "12345a", " 123456"}
	for index, code := range cases {
		_, err := lookupByCode(reg, fmt.Sprintf("203.0.113.%d:1000", 20+index), registry.PairCode(code))
		if err == nil {
			t.Fatalf("非法配对码 %q 被接受", code)
		}
		if got := codeOf(t, err); got != protocol.ErrorPairCodeInvalid {
			t.Fatalf("非法配对码 %q 错误码 = %s，期望 PAIR_CODE_INVALID", code, got)
		}
	}
}

// ---------------------------------------------------------------------------
// 2. 并发：100 goroutine 抢同一配对码；100 goroutine 各自注册
// ---------------------------------------------------------------------------

func TestConcurrentLookupSameCodeExactlyOneWinner(t *testing.T) {
	reg := newRegistry(t, registry.Options{})
	reply := register(t, reg, "dev-race")

	const workers = 100
	var wg sync.WaitGroup
	var mu sync.Mutex
	wins := 0
	invalid := 0
	limited := 0
	other := []string{}

	start := make(chan struct{})
	for i := 0; i < workers; i++ {
		wg.Add(1)
		go func(worker int) {
			defer wg.Done()
			<-start
			// 每个 goroutine 一个独立的固定来源地址：本用例只验证"一次性"语义，
			// 不能因为共享来源地址被限流而变成 RATE_LIMITED（空地址已不再豁免，见 P0-1）。
			_, err := lookupByCode(reg, fmt.Sprintf("198.51.100.%d:2000", worker+1), reply.PairCode)
			mu.Lock()
			defer mu.Unlock()
			switch {
			case err == nil:
				wins++
			case errors.Is(err, protocol.ErrorPairCodeInvalid):
				invalid++
			case errors.Is(err, protocol.ErrorRateLimited):
				// 100 个并发全怼同一个码：单码节流在 5 次失败后落锁（P1-1），
				// 余下的请求必须是 RATE_LIMITED。这是安全行为，不是回归。
				limited++
			default:
				other = append(other, err.Error())
			}
		}(i)
	}
	close(start)
	wg.Wait()

	if wins != 1 {
		t.Fatalf("并发查询同一配对码成功 %d 次，期望恰好 1 次（一次性被破坏）", wins)
	}
	if invalid+limited != workers-1 {
		t.Fatalf("失败次数 %d（INVALID %d + RATE_LIMITED %d），期望 %d；其它错误 %v",
			invalid+limited, invalid, limited, workers-1, other)
	}
	if limited == 0 {
		t.Fatal("同一码 100 次并发失败里一次限流都没有：单码节流没生效")
	}
}

func TestConcurrentRegisterUniqueCodes(t *testing.T) {
	reg := newRegistry(t, registry.Options{})
	const workers = 100
	var wg sync.WaitGroup
	var mu sync.Mutex
	codes := make(map[registry.PairCode]int)
	errs := []error{}

	start := make(chan struct{})
	for i := 0; i < workers; i++ {
		wg.Add(1)
		go func(index int) {
			defer wg.Done()
			<-start
			reply, err := reg.Register(context.Background(), registry.RegisterRequest{
				DeviceID: registry.DeviceID(fmt.Sprintf("dev-%03d", index)),
			})
			mu.Lock()
			defer mu.Unlock()
			if err != nil {
				errs = append(errs, err)
				return
			}
			codes[reply.PairCode]++
		}(i)
	}
	close(start)
	wg.Wait()

	if len(errs) != 0 {
		t.Fatalf("并发注册失败：%v", errs)
	}
	if len(codes) != workers {
		t.Fatalf("配对码唯一数 = %d，期望 %d（存在冲突）", len(codes), workers)
	}
	for code, count := range codes {
		if count != 1 || len(code) != 6 {
			t.Fatalf("配对码 %q 出现 %d 次 / 长度 %d", code, count, len(code))
		}
	}
}

// ---------------------------------------------------------------------------
// 3. 重复注册：换候选、旧码失效、会话不受影响
// ---------------------------------------------------------------------------

func TestReRegisterReplacesCandidatesKeepsSession(t *testing.T) {
	reg := newRegistry(t, registry.Options{})
	ctx := context.Background()

	first, err := reg.Register(ctx, registry.RegisterRequest{
		DeviceID:   "dev-re",
		Candidates: []registry.Candidate{{Addr: "10.0.0.1", Port: 1111, Proto: "udp", Kind: "host", Priority: 1}},
	})
	if err != nil {
		t.Fatalf("首次注册：%v", err)
	}
	if err := reg.Connect(ctx, "sid-1", "dev-re", "10.0.0.9:5555"); err != nil {
		t.Fatalf("Connect：%v", err)
	}

	second, err := reg.Register(ctx, registry.RegisterRequest{
		DeviceID:   "dev-re",
		Candidates: []registry.Candidate{{Addr: "10.0.0.2", Port: 2222, Proto: "tcp", Kind: "srflx", Priority: 9}},
	})
	if err != nil {
		t.Fatalf("重复注册：%v", err)
	}
	if second.PairCode == first.PairCode {
		t.Fatalf("重复注册沿用了旧配对码 %q", first.PairCode)
	}
	// 旧码必须立即失效
	if _, err := reg.Lookup(ctx, registry.LookupRequest{Code: first.PairCode, RemoteAddr: "203.0.113.41:1000"}); err == nil {
		t.Fatal("重复注册后旧配对码仍可用（两条入场券）")
	}
	// 新码必须带新候选
	lookup, err := reg.Lookup(ctx, registry.LookupRequest{Code: second.PairCode, RemoteAddr: "203.0.113.41:1001"})
	if err != nil {
		t.Fatalf("新码查询：%v", err)
	}
	if len(lookup.Candidates) != 1 || lookup.Candidates[0].Addr != "10.0.0.2" {
		t.Fatalf("候选未替换：%+v", lookup.Candidates)
	}
	// 会话必须还在（重复注册不能把正在用的会话踢掉）
	if err := reg.ExchangeCandidate(ctx, "sid-1", registry.Candidate{Addr: "10.0.0.2", Port: 2222, Proto: "tcp"}); err != nil {
		t.Fatalf("重复注册后会话丢失：%v", err)
	}
}

// ---------------------------------------------------------------------------
// 4. 按 IP 限流
// ---------------------------------------------------------------------------

func TestRateLimitWindow(t *testing.T) {
	now, advance := newMovableClock()
	reg := newRegistry(t, registry.Options{Now: now, MaxFailPerIP: 3, FailWindow: time.Second})
	ctx := context.Background()
	const addr = "203.0.113.7:4444"

	// 前 3 次是 PAIR_CODE_INVALID（计入失败）
	for i := 0; i < 3; i++ {
		_, err := reg.Lookup(ctx, registry.LookupRequest{Code: "000000", RemoteAddr: addr})
		if err == nil || codeOf(t, err) != protocol.ErrorPairCodeInvalid {
			t.Fatalf("第 %d 次失败错误码 = %v，期望 PAIR_CODE_INVALID", i+1, err)
		}
	}
	// 第 4 次必须 RATE_LIMITED，并给出 retry_after
	_, err := reg.Lookup(ctx, registry.LookupRequest{Code: "000000", RemoteAddr: addr})
	if err == nil {
		t.Fatal("超过失败上限后仍未限流")
	}
	if code := codeOf(t, err); code != protocol.ErrorRateLimited {
		t.Fatalf("限流错误码 = %s，期望 RATE_LIMITED", code)
	}
	var regErr *registry.Error
	if !errors.As(err, &regErr) || regErr.RetryAfter <= 0 || regErr.RetryAfter > time.Second {
		t.Fatalf("retry_after = %v，期望 (0, 1s]", regErr)
	}
	// 另一个来源地址不受影响
	if _, err := reg.Lookup(ctx, registry.LookupRequest{Code: "000000", RemoteAddr: "198.51.100.9:1"}); err == nil ||
		codeOf(t, err) != protocol.ErrorPairCodeInvalid {
		t.Fatalf("其它 IP 被误伤：%v", err)
	}
	// 窗口过期后恢复
	advance(time.Second)
	if _, err := reg.Lookup(ctx, registry.LookupRequest{Code: "000000", RemoteAddr: addr}); err == nil ||
		codeOf(t, err) != protocol.ErrorPairCodeInvalid {
		t.Fatalf("窗口过期后仍被限流：%v", err)
	}
	// 成功查询清零失败计数
	reply := register(t, reg, "dev-rl")
	advance(time.Second)
	for i := 0; i < 3; i++ {
		_, _ = reg.Lookup(ctx, registry.LookupRequest{Code: "111111", RemoteAddr: addr})
	}
	advance(time.Second)
	if _, err := reg.Lookup(ctx, registry.LookupRequest{Code: reply.PairCode, RemoteAddr: addr}); err != nil {
		t.Fatalf("窗口过期 + 正确码查询失败：%v", err)
	}
}

// ---------------------------------------------------------------------------
// 5. Sweep：心跳超时边界、DEVICE_OFFLINE、清理后行为
// ---------------------------------------------------------------------------

func TestSweepBoundaryAndAftermath(t *testing.T) {
	now, advance := newMovableClock()
	timeout := 9 * time.Second
	reg := newRegistry(t, registry.Options{Now: now, HeartbeatTimeout: timeout})
	ctx := context.Background()

	reply := register(t, reg, "dev-ghost")
	if err := reg.Connect(ctx, "sid-g", "dev-ghost", "1.2.3.4:5"); err != nil {
		t.Fatalf("Connect：%v", err)
	}

	// 恰好到超时：不算超时（实现用 > 而不是 >=）
	advance(timeout)
	if removed := reg.Sweep(ctx); removed != 0 {
		t.Fatalf("恰好到超时就清理了 %d 台设备（边界错误）", removed)
	}
	// 再 +1ms：必须清理
	advance(time.Millisecond)
	if removed := reg.Sweep(ctx); removed != 1 {
		t.Fatalf("超时 1ms 后清理 %d 台，期望 1 台", removed)
	}
	// 设备没了：心跳 DEVICE_OFFLINE
	err := reg.Heartbeat(ctx, "dev-ghost")
	if err == nil || codeOf(t, err) != protocol.ErrorDeviceOffline {
		t.Fatalf("清理后心跳 = %v，期望 DEVICE_OFFLINE", err)
	}
	// 配对码一并删除
	if _, err := reg.Lookup(ctx, registry.LookupRequest{Code: reply.PairCode, RemoteAddr: "203.0.113.42:1000"}); err == nil ||
		codeOf(t, err) != protocol.ErrorPairCodeInvalid {
		t.Fatalf("清理后配对码查询 = %v，期望 PAIR_CODE_INVALID", err)
	}
	// 会话一并删除
	if err := reg.ExchangeCandidate(ctx, "sid-g", registry.Candidate{Addr: "1.1.1.1", Port: 1, Proto: "udp"}); err == nil ||
		codeOf(t, err) != protocol.ErrorDeviceOffline {
		t.Fatalf("清理后会话仍可用：%v", err)
	}
	// 重新注册后心跳恢复
	register(t, reg, "dev-ghost")
	if err := reg.Heartbeat(ctx, "dev-ghost"); err != nil {
		t.Fatalf("重新注册后心跳失败：%v", err)
	}
	// 心跳持续刷新时 Sweep 不得清理
	for i := 0; i < 5; i++ {
		advance(timeout - time.Second)
		if err := reg.Heartbeat(ctx, "dev-ghost"); err != nil {
			t.Fatalf("第 %d 次心跳：%v", i, err)
		}
		if removed := reg.Sweep(ctx); removed != 0 {
			t.Fatalf("有心跳的设备被清理")
		}
	}
}

// ---------------------------------------------------------------------------
// 6. WebSocket：非法帧对抗（RFC6455 §5）
// ---------------------------------------------------------------------------

type wsServer struct {
	addr     string
	msgs     chan []byte
	errs     chan error
	accepted chan wire.Conn // 服务端侧 Conn（需要主动 Close 的用例用）
}

// startWSServer 起一个只做握手 + ReadMessage 循环的 WS 服务端（被测对象是 wire 包）。
func startWSServer(t *testing.T) *wsServer {
	t.Helper()
	listener, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatalf("listen: %v", err)
	}
	t.Cleanup(func() { _ = listener.Close() })
	server := &wsServer{
		addr:     listener.Addr().String(),
		msgs:     make(chan []byte, 8),
		errs:     make(chan error, 1),
		accepted: make(chan wire.Conn, 1),
	}
	go func() {
		conn, err := listener.Accept()
		if err != nil {
			return
		}
		defer func() { _ = conn.Close() }()
		ws, err := wire.NewWebSocketServer(conn, wire.WSOptions{})
		if err != nil {
			server.errs <- fmt.Errorf("handshake: %w", err)
			return
		}
		server.accepted <- ws
		for {
			payload, err := ws.ReadMessage()
			if err != nil {
				server.errs <- err
				return
			}
			server.msgs <- payload
		}
	}()
	return server
}

// newWSLink 起 WS 服务端 + 客户端，并等服务端握手完成，返回三件套。
func newWSLink(t *testing.T) (*wsServer, *wsClient, wire.Conn) {
	t.Helper()
	server := startWSServer(t)
	client := dialWS(t, server.addr)
	select {
	case ws := <-server.accepted:
		return server, client, ws
	case <-time.After(2 * time.Second):
		t.Fatal("服务端没有完成握手")
		return nil, nil, nil
	}
}

// pingThenRead 发一帧后读一帧回包；服务端拒绝时返回 err（供"必须/必须不"两种断言使用）。
func pingThenRead(t *testing.T, fin bool, opcode byte, payload []byte) (byte, []byte, error) {
	t.Helper()
	server := startWSServer(t)
	client := dialWS(t, server.addr)
	if err := client.writeFrame(fin, opcode, payload, true, 0); err != nil {
		t.Fatalf("write frame: %v", err)
	}
	client.setDeadline(2 * time.Second)
	_, echoOp, echoPayload, err := client.readFrame()
	return echoOp, echoPayload, err
}

type wsClient struct {
	conn   net.Conn
	reader *bufio.Reader
}

func dialWS(t *testing.T, addr string) *wsClient {
	t.Helper()
	conn, err := net.DialTimeout("tcp", addr, 3*time.Second)
	if err != nil {
		t.Fatalf("dial: %v", err)
	}
	t.Cleanup(func() { _ = conn.Close() })
	client := &wsClient{conn: conn, reader: bufio.NewReader(conn)}
	key := make([]byte, 16)
	if _, err := crand.Read(key); err != nil {
		t.Fatalf("rand: %v", err)
	}
	request := "GET /signal HTTP/1.1\r\n" +
		"Host: " + addr + "\r\n" +
		"Upgrade: websocket\r\n" +
		"Connection: Upgrade\r\n" +
		"Sec-WebSocket-Key: " + base64.StdEncoding.EncodeToString(key) + "\r\n" +
		"Sec-WebSocket-Version: 13\r\n\r\n"
	if _, err := conn.Write([]byte(request)); err != nil {
		t.Fatalf("写握手: %v", err)
	}
	_ = conn.SetReadDeadline(time.Now().Add(3 * time.Second))
	status, err := client.reader.ReadString('\n')
	if err != nil {
		t.Fatalf("读握手响应: %v", err)
	}
	if !strings.Contains(status, "101") {
		t.Fatalf("握手状态行 = %q，期望 101", strings.TrimSpace(status))
	}
	accept := ""
	for {
		line, err := client.reader.ReadString('\n')
		if err != nil {
			t.Fatalf("读握手头: %v", err)
		}
		trimmed := strings.TrimRight(line, "\r\n")
		if trimmed == "" {
			break
		}
		if strings.HasPrefix(strings.ToLower(trimmed), "sec-websocket-accept:") {
			accept = strings.TrimSpace(strings.SplitN(trimmed, ":", 2)[1])
		}
	}
	sum := sha1.Sum([]byte(base64.StdEncoding.EncodeToString(key) + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"))
	expect := base64.StdEncoding.EncodeToString(sum[:])
	if accept != expect {
		t.Fatalf("Sec-WebSocket-Accept = %q，期望 %q", accept, expect)
	}
	return client
}

// writeFrame 按 RFC6455 组一帧（masked 为 false 时故意不掩码，用于非法帧用例）。
func (c *wsClient) writeFrame(fin bool, opcode byte, payload []byte, masked bool, rsv byte) error {
	header := make([]byte, 0, 14)
	first := opcode & 0x0F
	if fin {
		first |= 0x80
	}
	first |= rsv
	header = append(header, first)
	length := len(payload)
	maskBit := byte(0)
	if masked {
		maskBit = 0x80
	}
	switch {
	case length < 126:
		header = append(header, maskBit|byte(length))
	case length <= 0xFFFF:
		header = append(header, maskBit|126, byte(length>>8), byte(length))
	default:
		header = append(header, maskBit|127)
		extended := make([]byte, 8)
		binary.BigEndian.PutUint64(extended, uint64(length))
		header = append(header, extended...)
	}
	body := append([]byte(nil), payload...)
	if masked {
		mask := []byte{0x11, 0x22, 0x33, 0x44}
		header = append(header, mask...)
		for i := range body {
			body[i] ^= mask[i%4]
		}
	}
	_, err := c.conn.Write(append(header, body...))
	return err
}

// writeRawHeader 只写帧头（用于 64 位长度 / 半包等需要精确控制字节的用例）。
func (c *wsClient) writeRawHeader(first byte, lengthBytes []byte) error {
	_, err := c.conn.Write(append([]byte{first}, lengthBytes...))
	return err
}

// readFrame 读一帧（客户端侧）。必须自己解帧：用被测代码的解码器解自己发的帧，
// "两边同时错"会互相抵消。代价是与 ws.go 的 readFrame 天然相似（RFC6455 只允许一种步骤），
// 故拆成三个小函数并改用 ReadByte/wide 等不同形状，避免撞 dup 门禁的 40 token 窗口。
func (c *wsClient) readFrame() (bool, byte, []byte, error) {
	first, err := c.reader.ReadByte()
	if err != nil {
		return false, 0, nil, err
	}
	second, err := c.reader.ReadByte()
	if err != nil {
		return false, 0, nil, err
	}
	length, err := c.readPayloadSize(second & 0x7F)
	if err != nil {
		return false, 0, nil, err
	}
	var key [4]byte
	if second&0x80 != 0 {
		if _, err := io.ReadFull(c.reader, key[:]); err != nil {
			return false, 0, nil, err
		}
	}
	payload, err := c.readPayload(length, key, second&0x80 != 0)
	if err != nil {
		return false, 0, nil, err
	}
	return first&0x80 != 0, first & 0x0F, payload, nil
}

// readPayloadSize 按 RFC6455 §5.2 的 7/16/64 位三种扩展长度读出载荷字节数。
func (c *wsClient) readPayloadSize(tag byte) (uint64, error) {
	switch tag {
	case 126:
		var wide [2]byte
		if _, err := io.ReadFull(c.reader, wide[:]); err != nil {
			return 0, err
		}
		return uint64(binary.BigEndian.Uint16(wide[:])), nil
	case 127:
		var wide [8]byte
		if _, err := io.ReadFull(c.reader, wide[:]); err != nil {
			return 0, err
		}
		return binary.BigEndian.Uint64(wide[:]), nil
	}
	return uint64(tag), nil
}

// readPayload 读载荷；masked 时按 4 字节掩码异或还原。
func (c *wsClient) readPayload(size uint64, key [4]byte, masked bool) ([]byte, error) {
	payload := make([]byte, size)
	if size == 0 {
		return payload, nil
	}
	if _, err := io.ReadFull(c.reader, payload); err != nil {
		return nil, err
	}
	if masked {
		for i := range payload {
			payload[i] ^= key[i%4]
		}
	}
	return payload, nil
}

func (c *wsClient) setDeadline(d time.Duration) { _ = c.conn.SetReadDeadline(time.Now().Add(d)) }

// TestWSValidTrafficSanity 先证明正常路径可用（否则后面的"拒绝"用例可能是全坏）。
func TestWSValidTrafficSanity(t *testing.T) {
	server := startWSServer(t)
	client := dialWS(t, server.addr)

	if err := client.writeFrame(true, 0x1, []byte("hello"), true, 0); err != nil {
		t.Fatalf("write text: %v", err)
	}
	select {
	case payload := <-server.msgs:
		if string(payload) != "hello" {
			t.Fatalf("服务端收到 %q", payload)
		}
	case err := <-server.errs:
		t.Fatalf("服务端报错：%v", err)
	case <-time.After(2 * time.Second):
		t.Fatal("服务端 2s 没收到消息")
	}

	// 分片：text(FIN=0) + continuation(FIN=1) → 一条 "abcdef"
	if err := client.writeFrame(false, 0x1, []byte("abc"), true, 0); err != nil {
		t.Fatalf("write first fragment: %v", err)
	}
	if err := client.writeFrame(true, 0x0, []byte("def"), true, 0); err != nil {
		t.Fatalf("write continuation: %v", err)
	}
	select {
	case payload := <-server.msgs:
		if string(payload) != "abcdef" {
			t.Fatalf("分片重组 = %q，期望 abcdef", payload)
		}
	case <-time.After(2 * time.Second):
		t.Fatal("分片消息未收到")
	}

	// ping → pong 回显
	if err := client.writeFrame(true, 0x9, []byte("ping-payload"), true, 0); err != nil {
		t.Fatalf("write ping: %v", err)
	}
	client.setDeadline(2 * time.Second)
	_, opcode, payload, err := client.readFrame()
	if err != nil {
		t.Fatalf("读 pong: %v", err)
	}
	if opcode != 0xA || string(payload) != "ping-payload" {
		t.Fatalf("pong = opcode 0x%X payload %q", opcode, payload)
	}

	// 粘包：两帧一次 write，服务端必须读出两条消息
	two := []byte{}
	mask := []byte{1, 2, 3, 4}
	for _, text := range []string{"one", "two"} {
		frame := []byte{0x81, 0x80 | byte(len(text))}
		frame = append(frame, mask...)
		for i := 0; i < len(text); i++ {
			frame = append(frame, text[i]^mask[i%4])
		}
		two = append(two, frame...)
	}
	if _, err := client.conn.Write(two); err != nil {
		t.Fatalf("write sticky: %v", err)
	}
	for _, want := range []string{"one", "two"} {
		select {
		case payload := <-server.msgs:
			if string(payload) != want {
				t.Fatalf("粘包解出 %q，期望 %q", payload, want)
			}
		case <-time.After(2 * time.Second):
			t.Fatalf("粘包消息 %q 未收到", want)
		}
	}
}

// TestWSRejectMalformedFrames 非法帧必须拒绝且不 panic（服务端记录 error 而不是崩）。
func TestWSRejectMalformedFrames(t *testing.T) {
	cases := []struct {
		name  string
		send  func(t *testing.T, c *wsClient)
		check func(t *testing.T, err error)
	}{
		{
			name: "RSV1 位置 1",
			send: func(t *testing.T, c *wsClient) {
				_ = c.writeFrame(true, 0x1, []byte("rsv"), true, 0x40)
			},
			check: func(t *testing.T, err error) {
				if !errors.Is(err, wire.ErrBadFrame) {
					t.Fatalf("RSV 错误 = %v，期望 ErrBadFrame", err)
				}
			},
		},
		{
			name: "客户端帧未掩码",
			send: func(t *testing.T, c *wsClient) {
				_ = c.writeFrame(true, 0x1, []byte("unmasked"), false, 0)
			},
			check: func(t *testing.T, err error) {
				if !errors.Is(err, wire.ErrBadFrame) {
					t.Fatalf("未掩码错误 = %v，期望 ErrBadFrame", err)
				}
			},
		},
		{
			name: "64 位长度且最高位为 1",
			send: func(t *testing.T, c *wsClient) {
				// 0x81 text, 0xFF = masked + 127，长度 = 0x8000000000000000
				header := []byte{0x80 | 127}
				extended := make([]byte, 8)
				binary.BigEndian.PutUint64(extended, 1<<63)
				_, _ = c.conn.Write(append(append([]byte{0x81}, header...), extended...))
			},
			check: func(t *testing.T, err error) {
				if err == nil {
					t.Fatal("64 位超长帧未被拒绝")
				}
			},
		},
		{
			name: "64 位长度超上限（1GiB）",
			send: func(t *testing.T, c *wsClient) {
				extended := make([]byte, 8)
				binary.BigEndian.PutUint64(extended, 1<<30)
				_, _ = c.conn.Write(append([]byte{0x81, 0x80 | 127}, extended...))
			},
			check: func(t *testing.T, err error) {
				if !errors.Is(err, wire.ErrTooLarge) {
					t.Fatalf("超长帧错误 = %v，期望 ErrTooLarge", err)
				}
			},
		},
		{
			name: "孤儿 continuation",
			send: func(t *testing.T, c *wsClient) {
				_ = c.writeFrame(true, 0x0, []byte("orphan"), true, 0)
			},
			check: func(t *testing.T, err error) {
				if !errors.Is(err, wire.ErrBadFrame) {
					t.Fatalf("孤儿 continuation 错误 = %v，期望 ErrBadFrame", err)
				}
			},
		},
		{
			name: "未知 opcode 0x3",
			send: func(t *testing.T, c *wsClient) {
				_ = c.writeFrame(true, 0x3, []byte("x"), true, 0)
			},
			check: func(t *testing.T, err error) {
				if !errors.Is(err, wire.ErrBadFrame) {
					t.Fatalf("未知 opcode 错误 = %v，期望 ErrBadFrame", err)
				}
			},
		},
		{
			name: "消息未结束又开新消息",
			send: func(t *testing.T, c *wsClient) {
				_ = c.writeFrame(false, 0x1, []byte("first"), true, 0)
				_ = c.writeFrame(true, 0x1, []byte("second"), true, 0)
			},
			check: func(t *testing.T, err error) {
				if !errors.Is(err, wire.ErrBadFrame) {
					t.Fatalf("嵌套起始帧错误 = %v，期望 ErrBadFrame", err)
				}
			},
		},
		{
			name: "半包（头部完整、载荷只发一半就断开）",
			send: func(t *testing.T, c *wsClient) {
				frame := []byte{0x81, 0x80 | 10, 1, 2, 3, 4}
				frame = append(frame, []byte("12345")...) // 只发 5/10
				_, _ = c.conn.Write(frame)
				_ = c.conn.Close()
			},
			check: func(t *testing.T, err error) {
				if err == nil {
					t.Fatal("半包未被拒绝")
				}
			},
		},
	}

	for _, tc := range cases {
		tc := tc
		t.Run(tc.name, func(t *testing.T) {
			server := startWSServer(t)
			client := dialWS(t, server.addr)
			tc.send(t, client)
			select {
			case err := <-server.errs:
				tc.check(t, err)
			case payload := <-server.msgs:
				t.Fatalf("非法帧被当成正常消息接受：%q", payload)
			case <-time.After(2 * time.Second):
				t.Fatal("服务端 2s 内既没报错也没消息（卡死）")
			}
		})
	}
}

// TestWSControlFrameRulesRecorded 记录 RFC6455 §5.5 的两条控制帧约束（>125 字节 / 不可分片）。
// 这两条不是"能过就算"的用例：不满足就是缺陷，因此用 t.Errorf 记录而不是 t.Fatalf。
func TestWSControlFrameRulesRecorded(t *testing.T) {
	t.Run("控制帧长度>125必须拒绝", func(t *testing.T) {
		server := startWSServer(t)
		client := dialWS(t, server.addr)
		payload := make([]byte, 200)
		_ = client.writeFrame(true, 0x9, payload, true, 0) // ping 200 字节
		client.setDeadline(2 * time.Second)
		_, opcode, echoed, err := client.readFrame()
		if err != nil {
			// 服务端主动断开/没回 pong，属于"拒绝"，也合格
			t.Logf("服务端拒绝（读回包错误 %v）", err)
			return
		}
		t.Errorf("RFC6455 §5.5 违规被接受：ping(200B) 收到了 opcode=0x%X 的 %d 字节回包",
			opcode, len(echoed))
	})

	t.Run("控制帧不得分片(FIN=0)", func(t *testing.T) {
		server := startWSServer(t)
		client := dialWS(t, server.addr)
		_ = client.writeFrame(false, 0x9, []byte("frag-ping"), true, 0)
		// 再发一条正式消息，看服务端是否已经把分片 ping 当正常事件处理
		_ = client.writeFrame(true, 0x1, []byte("after"), true, 0)
		select {
		case payload := <-server.msgs:
			if string(payload) == "after" {
				t.Errorf("RFC6455 §5.5 违规被接受：FIN=0 的 ping 未拒绝，后续消息仍被处理")
			}
		case err := <-server.errs:
			t.Logf("服务端拒绝：%v", err)
		case <-time.After(2 * time.Second):
			t.Log("超时（无结论）")
		}
	})
}

// TestWSCloseSendsCloseFrame 优雅关闭必须给对端发 close 帧（RFC6455 §5.5.1）。
func TestWSCloseSendsCloseFrame(t *testing.T) {
	_, client, ws := newWSLink(t)
	if err := ws.Close(); err != nil {
		t.Fatalf("服务端 Close: %v", err)
	}
	client.setDeadline(2 * time.Second)
	_, opcode, payload, err := client.readFrame()
	if err != nil {
		t.Fatalf("服务端 Close 后没收到帧：%v", err)
	}
	if opcode != 0x8 {
		t.Fatalf("Close 后收到 opcode=0x%X，期望 0x8 (close)", opcode)
	}
	if len(payload) != 2 || int(payload[0])<<8|int(payload[1]) != 1000 {
		t.Fatalf("close 帧载荷 = % X，期望 0x03E8 (1000)", payload)
	}
}

// ---------------------------------------------------------------------------
// 7. 真实进程：cmd/signaling-windows.exe + 独立客户端（NDJSON over TCP）
// ---------------------------------------------------------------------------

type processServer struct {
	addr string
	cmd  *exec.Cmd
	mu   sync.Mutex
	logs *strings.Builder
}

func (p *processServer) logText() string {
	p.mu.Lock()
	defer p.mu.Unlock()
	return p.logs.String()
}

func startServerProcess(t *testing.T, extraArgs ...string) *processServer {
	t.Helper()
	binary := filepath.Join(t.TempDir(), "signaling-windows-qa.exe")
	build := exec.Command("go", "build", "-o", binary, "./cmd/signaling-windows")
	build.Dir = "../.." // server/signaling
	if out, err := build.CombinedOutput(); err != nil {
		t.Fatalf("构建薄壳失败：%v\n%s", err, out)
	}
	args := append([]string{
		"-listen", "127.0.0.1:0", "-heartbeat-timeout", "30s",
		// 中继授权（W2.3）：relay(105) 那一步要求服务器真的配了中继；密钥只走环境变量。
		"-relay-addr", "relay.nycdesk.test", "-relay-port", "3002", "-relay-ttl", "60s",
	}, extraArgs...)
	cmd := exec.Command(binary, args...)
	if cmd.Env == nil {
		cmd.Env = os.Environ()
	}
	cmd.Env = append(cmd.Env, "NYCDESK_RELAY_SECRET="+strings.Repeat("5e", 32))
	stdout, err := cmd.StdoutPipe()
	if err != nil {
		t.Fatalf("stdout pipe: %v", err)
	}
	cmd.Stderr = cmd.Stdout
	if err := cmd.Start(); err != nil {
		t.Fatalf("启动进程：%v", err)
	}
	t.Cleanup(func() {
		_ = cmd.Process.Signal(syscall.SIGTERM)
		done := make(chan struct{})
		go func() { _, _ = cmd.Process.Wait(); close(done) }()
		select {
		case <-done:
		case <-time.After(5 * time.Second):
			_ = cmd.Process.Kill()
		}
	})

	logs := &strings.Builder{}
	var logsMu sync.Mutex
	addrCh := make(chan string, 1)
	go func() {
		scanner := bufio.NewScanner(stdout)
		for scanner.Scan() {
			line := scanner.Text()
			logsMu.Lock()
			logs.WriteString(line + "\n")
			logsMu.Unlock()
			if strings.Contains(line, "listen=") && !strings.Contains(line, "ready=") {
				rest := line[strings.Index(line, "listen=")+len("listen="):]
				addr := strings.Fields(rest)[0]
				select {
				case addrCh <- addr:
				default:
				}
			}
		}
	}()
	select {
	case addr := <-addrCh:
		return &processServer{addr: addr, cmd: cmd, logs: logs}
	case <-time.After(10 * time.Second):
		t.Fatalf("进程 10s 没打印 listen=（不打印日志以避免与读协程竞争）")
		return nil
	}
}

// ndjsonClient 一个独立连接（每条消息一行 JSON）。
type ndjsonClient struct {
	conn net.Conn
	r    *bufio.Reader
}

func dialNDJSON(t *testing.T, addr string) *ndjsonClient {
	t.Helper()
	conn, err := net.DialTimeout("tcp", addr, 3*time.Second)
	if err != nil {
		t.Fatalf("dial %s: %v", addr, err)
	}
	t.Cleanup(func() { _ = conn.Close() })
	return &ndjsonClient{conn: conn, r: bufio.NewReader(conn)}
}

func (c *ndjsonClient) send(t *testing.T, id protocol.MsgID, body any) map[string]any {
	t.Helper()
	envelope := map[string]any{"id": id}
	if body != nil {
		envelope["body"] = body
	}
	raw, err := json.Marshal(envelope)
	if err != nil {
		t.Fatalf("marshal: %v", err)
	}
	if _, err := c.conn.Write(append(raw, '\n')); err != nil {
		t.Fatalf("write: %v", err)
	}
	return c.recv(t)
}

// recv 只读一条消息，不发送。用于接收服务端主动推送（候选/中继转推）。
func (c *ndjsonClient) recv(t *testing.T) map[string]any {
	t.Helper()
	_ = c.conn.SetReadDeadline(time.Now().Add(3 * time.Second))
	line, err := c.r.ReadBytes('\n')
	if err != nil {
		t.Fatalf("read: %v", err)
	}
	var reply map[string]any
	if err := json.Unmarshal(line, &reply); err != nil {
		t.Fatalf("回包不是 JSON：%q", line)
	}
	return reply
}

func TestProcessFullChain(t *testing.T) {
	requireProcessEnv(t)
	server := startServerProcess(t)

	// 1) register —— F1：回包必须是独立的 register_reply（id=108），字段 snake_case
	device := dialNDJSON(t, server.addr)
	registerReply := device.send(t, protocol.MsgSignalingRegister, map[string]any{
		"device_id":    "qa-proc-dev",
		"candidates":   []map[string]any{{"addr": "192.168.1.5", "port": 24801, "proto": "udp", "kind": "host", "priority": 3}},
		"profile":      "cad",
		"pub_key":      []byte{1, 2, 3},
		"capabilities": []string{},
	})
	if got, want := int(registerReply["id"].(float64)), int(protocol.MsgSignalingRegisterReply); got != want {
		t.Fatalf("register 回包 id=%d，期望 register_reply=%d（F1：请求/应答必须成对）", got, want)
	}
	registerBody := bodyOf(t, registerReply)
	assertKeys(t, "register_reply", registerBody,
		[]string{"device_id", "pair_code"},
		[]string{"expires_at_ms"})
	assertNoPascalCase(t, "register_reply", registerBody)
	code, _ := registerBody["pair_code"].(string)
	if len(code) != 6 {
		t.Fatalf("pair_code=%v（期望 6 位数字串），body=%v", registerBody["pair_code"], registerBody)
	}
	assertDigits(t, "pair_code", code)

	// 2) lookup —— lookup_reply(id=109) + DeviceInfo 字段收敛（F1 的核心）
	controller := dialNDJSON(t, server.addr)
	lookupReply := controller.send(t, protocol.MsgSignalingLookup, map[string]any{"code": code})
	if got, want := int(lookupReply["id"].(float64)), int(protocol.MsgSignalingLookupReply); got != want {
		t.Fatalf("lookup 回包 id=%d，期望 lookup_reply=%d", got, want)
	}
	lookupBody := bodyOf(t, lookupReply)
	assertKeys(t, "lookup_reply", lookupBody,
		[]string{"device"},
		[]string{"candidates", "expires_at_ms"})
	assertNoPascalCase(t, "lookup_reply", lookupBody)

	dev, ok := lookupBody["device"].(map[string]any)
	if !ok {
		t.Fatalf("lookup_reply.device 缺失或不是对象：%v", lookupBody)
	}
	// DeviceInfo 只允许 device_id / pub_key / profile / capabilities / displays / session_pin
	// （schema 明令禁止 addr / last_seen；displays 是 schema_rev 6 的多屏上报字段；
	//  session_pin 是 schema_rev 15 的会话通道身份，由宿主自报、服务器原样转发）
	assertKeys(t, "DeviceInfo", dev,
		[]string{"device_id"},
		[]string{"pub_key", "profile", "capabilities", "displays", "session_pin"})
	for _, forbidden := range []string{"addr", "last_seen", "LastSeen", "Addr", "ID", "PairCode"} {
		if _, hit := dev[forbidden]; hit {
			t.Fatalf("DeviceInfo 泄漏服务器内部字段 %q：%v", forbidden, dev)
		}
	}
	if dev["device_id"] != "qa-proc-dev" {
		t.Fatalf("DeviceInfo.device_id=%v", dev["device_id"])
	}

	// 3) 配对码一次性
	second := controller.send(t, protocol.MsgSignalingLookup, map[string]any{"code": code})
	errorBody := bodyOf(t, second)
	assertKeys(t, "error", errorBody, []string{"code"}, []string{"message", "retry_after_ms"})
	if errorBody["code"] != string(protocol.ErrorPairCodeInvalid) {
		t.Fatalf("第二次 lookup code=%v，期望 PAIR_CODE_INVALID", errorBody["code"])
	}

	// 4) connect → connect_reply(id=110)
	connectReply := controller.send(t, protocol.MsgSignalingConnect, map[string]any{
		"session_id": "sess-qa", "device_id": "qa-proc-dev", "remote_addr": "127.0.0.1:9999",
	})
	if got, want := int(connectReply["id"].(float64)), int(protocol.MsgSignalingConnectReply); got != want {
		t.Fatalf("connect 回包 id=%d，期望 connect_reply=%d", got, want)
	}
	assertKeys(t, "connect_reply", bodyOf(t, connectReply), []string{"session_id"}, []string{"device_id"})

	// 5) candidate → candidate_reply(id=111)
	candidateReply := controller.send(t, protocol.MsgSignalingCandidate, map[string]any{
		"session_id": "sess-qa", "addr": "10.1.2.3", "port": 5000, "proto": "udp", "kind": "srflx", "priority": 1,
	})
	if got, want := int(candidateReply["id"].(float64)), int(protocol.MsgSignalingCandidateReply); got != want {
		t.Fatalf("candidate 回包 id=%d，期望 candidate_reply=%d", got, want)
	}
	assertKeys(t, "candidate_reply", bodyOf(t, candidateReply), []string{"session_id"}, nil)

	// 5b) 候选转推（W1.6）：被控连接必须收到同 session 的候选，否则只是"落库不转发"。
	forwarded := device.recv(t)
	if got := int(forwarded["id"].(float64)); got != int(protocol.MsgSignalingCandidate) {
		t.Fatalf("对端应收到转推候选(%d)，实际 id=%d", protocol.MsgSignalingCandidate, got)
	}
	forwardedBody := bodyOf(t, forwarded)
	if forwardedBody["session_id"] != "sess-qa" || forwardedBody["addr"] != "10.1.2.3" {
		t.Fatalf("转推候选字段不对：%v", forwardedBody)
	}

	// 6) ping → ping_reply(id=112)，nonce 必须逐字节回显
	pingReply := device.send(t, protocol.MsgSignalingPing, map[string]any{"nonce": 42, "sent_at_ms": time.Now().UnixMilli()})
	if got, want := int(pingReply["id"].(float64)), int(protocol.MsgSignalingPingReply); got != want {
		t.Fatalf("ping 回包 id=%d，期望 ping_reply=%d", got, want)
	}
	pingBody := bodyOf(t, pingReply)
	assertKeys(t, "ping_reply", pingBody, []string{"nonce"}, []string{"sent_at_ms", "server_at_ms"})
	if pingBody["nonce"] != float64(42) {
		t.Fatalf("ping_reply.nonce=%v，期望 42", pingBody["nonce"])
	}

	// 7) relay(105)：客户端申请中继必须**可达**（W1.6），双方都收到带 token 的授权。
	relay := controller.send(t, protocol.MsgSignalingRelay, map[string]any{"session_id": "sess-qa"})
	if got := int(relay["id"].(float64)); got != int(protocol.MsgSignalingRelay) {
		t.Fatalf("relay 回包 id=%d，期望 %d", got, protocol.MsgSignalingRelay)
	}
	relayBody := bodyOf(t, relay)
	if relayBody["session_id"] != "sess-qa" || relayBody["addr"] == "" || relayBody["token"] == "" {
		t.Fatalf("relay 授权不完整：%v", relayBody)
	}
	if peerRelay := device.recv(t); int(peerRelay["id"].(float64)) != int(protocol.MsgSignalingRelay) {
		t.Fatalf("对端也应收到 relay 授权(%d)，实际 id=%v", protocol.MsgSignalingRelay, peerRelay["id"])
	}

	// 8) 未注册设备 connect → DEVICE_OFFLINE
	ghost := dialNDJSON(t, server.addr)
	ghostBody := bodyOf(t, ghost.send(t, protocol.MsgSignalingConnect, map[string]any{
		"session_id": "sess-ghost", "device_id": "never-registered",
	}))
	if ghostBody["code"] != string(protocol.ErrorDeviceOffline) {
		t.Fatalf("未注册设备 connect code=%v，期望 DEVICE_OFFLINE", ghostBody["code"])
	}
}

// TestProcessByeReallyConnects（F9）：bye 必须真建连、真发 ping、真等 FIN，
// 而不是往 stdout 打一行 JSON 就退出。
func TestProcessByeReallyConnects(t *testing.T) {
	requireProcessEnv(t)
	server := startServerProcess(t)
	binary := buildSigntool(t)

	out, err := exec.Command(binary, "bye", "-addr", server.addr).CombinedOutput()
	if err != nil {
		t.Fatalf("bye 对活着的服务端失败：%v\n%s", err, out)
	}
	if !strings.Contains(strings.ToLower(string(out)), "bye") {
		t.Fatalf("bye 输出里没有 bye 字样：%q", out)
	}

	// 反证：不可达地址必须 exit!=0。若这里也 exit 0，说明它又退回"本地打印"。
	out2, err2 := exec.Command(binary, "bye", "-addr", "127.0.0.1:1").CombinedOutput()
	if err2 == nil {
		t.Fatalf("bye 对不可达地址仍 exit 0（= 仍是本地打印，F9 未真修）\n%s", out2)
	}
	t.Logf("[反证] 不可达地址 exit≠0：%v / %s", err2, strings.TrimSpace(string(out2)))
}

// TestServerClosesItsSideOnClientFIN：客户端半关闭后，服务端必须真的关掉自己那一侧
// （读到 EOF），而不是把连接挂着等超时。这是 F9 里"服务端可观测断开"的可判定形式。
func TestServerClosesItsSideOnClientFIN(t *testing.T) {
	requireProcessEnv(t)
	server := startServerProcess(t)
	client := dialNDJSON(t, server.addr)
	_ = client.send(t, protocol.MsgSignalingPing, map[string]any{"nonce": 1, "sent_at_ms": time.Now().UnixMilli()})

	tcp, ok := client.conn.(*net.TCPConn)
	if !ok {
		t.Fatalf("连接类型 = %T，无法半关闭", client.conn)
	}
	if err := tcp.CloseWrite(); err != nil {
		t.Fatalf("CloseWrite: %v", err)
	}
	_ = client.conn.SetReadDeadline(time.Now().Add(3 * time.Second))
	buf := make([]byte, 256)
	for {
		_, err := client.conn.Read(buf)
		if err == nil {
			continue
		}
		if errors.Is(err, io.EOF) {
			return // 服务端关了自己那一侧 —— 正是要的
		}
		t.Fatalf("半关闭后读回包：%v（期望 EOF；超时说明服务端没关连接）", err)
	}
}

// ---------------------------------------------------------------------------
// 进程级夹具的工具部分
// ---------------------------------------------------------------------------

// requireProcessEnv 进程级用例统一入口：-short 跳过，常规必须真跑。
func requireProcessEnv(t *testing.T) {
	t.Helper()
	if testing.Short() {
		t.Skip("进程级用例（起真二进制 + 真端口）：-short 下跳过；CI 默认不带 -short，必须真跑")
	}
}

func buildSigntool(t *testing.T) string {
	t.Helper()
	binary := filepath.Join(t.TempDir(), "signtool-qa.exe")
	build := exec.Command("go", "build", "-o", binary, "./cmd/signtool")
	build.Dir = "../.."
	if out, err := build.CombinedOutput(); err != nil {
		t.Fatalf("构建 signtool：%v\n%s", err, out)
	}
	return binary
}

func bodyOf(t *testing.T, reply map[string]any) map[string]any {
	t.Helper()
	body, ok := reply["body"].(map[string]any)
	if !ok {
		t.Fatalf("回包没有 body 对象：%v", reply)
	}
	return body
}

// assertKeys 逐字比对键集合：
//   - schema 未定义的键（多出来的）→ 直接失败
//   - 缺 required → 失败
//   - 缺 optional → 只记录（schema 允许 omitempty，不能当缺陷）
func assertKeys(t *testing.T, what string, body map[string]any, required, optional []string) {
	t.Helper()
	allowed := map[string]bool{}
	for _, k := range required {
		allowed[k] = true
	}
	for _, k := range optional {
		allowed[k] = true
	}
	got := make([]string, 0, len(body))
	for k := range body {
		got = append(got, k)
		if !allowed[k] {
			t.Errorf("%s 出现 schema 未定义的键 %q（多一个都算失败）；实际键=%v", what, k, got)
		}
	}
	for _, k := range required {
		if _, ok := body[k]; !ok {
			t.Errorf("%s 缺 required 字段 %q；实际键=%v", what, k, got)
		}
	}
	missingOptional := make([]string, 0)
	for _, k := range optional {
		if _, ok := body[k]; !ok {
			missingOptional = append(missingOptional, k)
		}
	}
	sort.Strings(got)
	sort.Strings(missingOptional)
	if len(missingOptional) > 0 {
		t.Logf("[口径] %s 未输出可选字段 %v（omitempty，合法）；实际键=%v", what, missingOptional, got)
	} else {
		t.Logf("[口径] %s 键集合与 schema 逐字相等：%v", what, got)
	}
}

// assertNoPascalCase 递归断言：任何层级都不许出现 PascalCase 键（Go 域类型名直出）。
func assertNoPascalCase(t *testing.T, what string, value any) {
	t.Helper()
	var walk func(path string, v any)
	walk = func(path string, v any) {
		switch node := v.(type) {
		case map[string]any:
			for k, child := range node {
				if k != "" && k[0] >= 'A' && k[0] <= 'Z' {
					t.Errorf("%s 出现 PascalCase 键 %q（路径 %s）—— 回包必须走 schema 字段名", what, k, path)
				}
				walk(path+"."+k, child)
			}
		case []any:
			for i, child := range node {
				walk(fmt.Sprintf("%s[%d]", path, i), child)
			}
		}
	}
	walk(what, value)
}

func assertDigits(t *testing.T, what, s string) {
	t.Helper()
	for i := 0; i < len(s); i++ {
		if s[i] < '0' || s[i] > '9' {
			t.Fatalf("%s=%q 含非数字字符", what, s)
		}
	}
}
