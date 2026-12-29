// Package harness 是信令测试共用的夹具：真 TCP 服务端启停 + NDJSON 客户端。
//
// 为什么单独成包：`internal/app` 的集成测试与 `test/e2e` 的端到端测试需要完全相同的
// 「起服务、连上去、发一条、收一条、解析 body」这套代码。之前两处各写了一份，
// 复制门禁（§3.5，40 token 窗口 >3% 失败）直接把它们判成重复块——这是对的，
// 因为两份夹具一旦漂移，两个层面的测试就会给出不一致的结论。抽到这里只有一份。
//
// 纪律：本包只被 _test.go 引用，生产二进制不会链接它（`go build ./...` 也不会把它塞进 cmd）。
package harness

import (
	"context"
	"encoding/json"
	"fmt"
	"hash/fnv"
	"io"
	"log"
	"net"
	"reflect"
	"sort"
	"strings"
	"testing"
	"time"

	"nycdesk/signaling/internal/app"
	"nycdesk/signaling/internal/protocol"
	"nycdesk/signaling/internal/wire"
)

// Client 一条已连上的信令客户端（NDJSON 承载）。
type Client struct {
	t       *testing.T
	NetConn net.Conn
	Conn    wire.Conn
}

// StartServer 在 127.0.0.1:0 上起一个真 server，返回实际地址与取消函数。
// mutate 用于覆盖 Config（心跳超时、限流阈值、Sweep 周期等），可为 nil。
func StartServer(t *testing.T, mutate func(*app.Config)) (string, context.CancelFunc) {
	t.Helper()
	addr, _, cancel := startServer(t, mutate)
	return addr, cancel
}

// StartServerDone 与 StartServer 相同，但把 Run 的返回值通道也交出来 ——
// 「ctx 取消后 Run 必须等完在飞连接再返回」这类用例要自己触发 cancel 并读 done。
func StartServerDone(t *testing.T, mutate func(*app.Config)) (string, <-chan error, context.CancelFunc) {
	t.Helper()
	return startServer(t, mutate)
}

func startServer(t *testing.T, mutate func(*app.Config)) (string, <-chan error, context.CancelFunc) {
	t.Helper()
	ctx, cancel := context.WithCancel(context.Background())
	ready := make(chan string, 1)
	done := make(chan error, 1)

	cfg := app.Config{
		Listen:        "127.0.0.1:0",
		SweepInterval: 20 * time.Millisecond,
		Logger:        log.New(io.Discard, "", 0),
		Ready:         func(addr net.Addr) { ready <- addr.String() },
	}
	if mutate != nil {
		mutate(&cfg)
	}

	go func() { done <- app.Run(ctx, cfg) }()

	select {
	case addr := <-ready:
		t.Cleanup(cancel)
		return addr, done, cancel
	case <-time.After(3 * time.Second):
		cancel()
		t.Fatal("服务端 3s 内没有就绪")
		return "", done, cancel
	}
}

// dialTCP 建立一条测试用 TCP 连接（NDJSON 与 WS 两种承载共用）。
func dialTCP(t *testing.T, addr string) net.Conn {
	t.Helper()
	conn, err := net.Dial("tcp", addr)
	if err != nil {
		t.Fatalf("连接 %s 失败：%v", addr, err)
	}
	return conn
}

// newClientWithConn 把一条已连上的底层连接包成 Client，并登记 t.Cleanup 关闭。
func newClientWithConn(t *testing.T, netConn net.Conn, conn wire.Conn) *Client {
	t.Helper()
	client := &Client{t: t, NetConn: netConn, Conn: conn}
	t.Cleanup(func() { _ = client.Conn.Close() })
	return client
}

// Dial 连上 addr 并返回客户端（t.Cleanup 负责关闭）。
func Dial(t *testing.T, addr string) *Client {
	t.Helper()
	conn := dialTCP(t, addr)
	return newClientWithConn(t, conn, wire.NewNDJSON(conn))
}

// AssertConnClosed 断言 conn 在 deadline 内被对端关闭（读到 EOF/错误，而不是读超时）。
//
// 为什么抽到 harness：空闲连接回收（internal/app）与半截 WS 握手超时（harness 自己）
// 验的是同一条「服务端主动关连接」的判据；把读超时当成关闭是这条断言要区分的假绿。
func AssertConnClosed(t *testing.T, conn net.Conn, deadline time.Duration, what string) {
	t.Helper()
	_ = conn.SetReadDeadline(time.Now().Add(deadline))
	if _, err := conn.Read(make([]byte, 1)); err == nil {
		t.Fatalf("%s：连接未被关闭", what)
	} else if netErr, ok := err.(net.Error); ok && netErr.Timeout() {
		t.Fatalf("%s：%s 内没有被关闭（读超时而不是 EOF）", what, deadline)
	}
}

// Send 打包一条请求并发送。
func (c *Client) Send(id protocol.MsgID, value any) {
	c.t.Helper()
	envelope, err := app.NewEnvelope(id, value)
	if err != nil {
		c.t.Fatalf("打包失败：%v", err)
	}
	raw, err := json.Marshal(envelope)
	if err != nil {
		c.t.Fatalf("序列化失败：%v", err)
	}
	if err := c.Conn.WriteMessage(raw); err != nil {
		c.t.Fatalf("发送失败：%v", err)
	}
}

// SendRaw 发送一段原始文本（用于构造非法封装）。
func (c *Client) SendRaw(raw string) {
	c.t.Helper()
	if err := c.Conn.WriteMessage([]byte(raw)); err != nil {
		c.t.Fatalf("发送失败：%v", err)
	}
}

// Recv 收一条回包（3s 读超时）。
func (c *Client) Recv() app.Envelope {
	c.t.Helper()
	_ = c.NetConn.SetReadDeadline(time.Now().Add(3 * time.Second))
	raw, err := c.Conn.ReadMessage()
	if err != nil {
		c.t.Fatalf("接收失败：%v", err)
	}
	var envelope app.Envelope
	if err := json.Unmarshal(raw, &envelope); err != nil {
		c.t.Fatalf("回包不是合法 JSON：%q", raw)
	}
	return envelope
}

// Close 主动断开（用例里需要「换一条连接」时用；t.Cleanup 会兜底）。
func (c *Client) Close() {
	c.t.Helper()
	_ = c.Conn.Close()
}

// halfCloser 支持"只关写方向"的连接。`*net.TCPConn`（明文）与 `*tls.Conn`（TLS）
// 都实现了它，因此 TLS 与明文可以用同一份 bye 断言。
type halfCloser interface {
	CloseWrite() error
}

// HalfClose 只关写方向（发 TCP FIN / TLS close_notify），用来验证「客户端断开后
// 服务端会主动收尾」。直接 Close 会把读方向一起关掉，就观察不到服务端是否回关了
// （F9 的 `signtool bye` 同理）。
func (c *Client) HalfClose() {
	c.t.Helper()
	half, ok := c.NetConn.(halfCloser)
	if !ok {
		c.t.Fatalf("HalfClose 需要支持半关闭的连接（*net.TCPConn / *tls.Conn），实际 %T", c.NetConn)
	}
	if err := half.CloseWrite(); err != nil {
		c.t.Fatalf("CloseWrite 失败：%v", err)
	}
}

// WriteControlFrame 直接写一个 WebSocket 控制帧（只有 ws 承载可用）。
//
// 为什么需要它：违规控制帧（200 字节 ping / FIN=0 的 ping）用 Send 表达不出来——
// Send 只会写「格式正确」的二进制帧。要复现 QA 的用例，必须能自己造帧。
func (c *Client) WriteControlFrame(opcode byte, payload []byte) {
	c.t.Helper()
	writer, ok := c.Conn.(wire.FrameWriter)
	if !ok {
		c.t.Fatalf("WriteControlFrame 只在 ws 承载下可用（当前 %T）", c.Conn)
	}
	if err := writer.WriteFrame(opcode, payload); err != nil {
		c.t.Fatalf("写控制帧失败：%v", err)
	}
}

// 回包里**绝不允许**出现的键：服务器内部状态（QA F1）。
// last_seen 是心跳时间戳，addr 是对端观测地址——两者都只在服务器进程内使用。
var forbiddenWireKeys = map[string]bool{
	"last_seen": true,
	"lastseen":  true,
	"addr":      true,
}

// AssertWireKeys 断言回包 body 的键集合与生成物结构体严格一致，并返回解析后的键值表。
//
// 三条判据缺一不可（第一版回包三条全违反，QA 一眼就抓到了）：
//  1. 实际出现的每个键都必须能在结构体的 json tag 里找到 —— 多一个键 = schema 之外还有字段；
//  2. 没有 omitempty 的字段必须都出现 —— 少一个键 = app 的映射漏了字段；
//  3. 键名不得是 PascalCase、不得是 last_seen/addr —— 内部结构体直接序列化的指纹。
//
// sample 传生成类型的零值指针，例如 &protocol.SignalingRegisterReply{}：
// 结构体本身由 protocol.toml 生成，contract_check 又逐字段核对过结构体与 TOML 一致，
// 所以「结构体的 json tag == schema 字段名」这条链是闭合的。
func AssertWireKeys(t *testing.T, envelope app.Envelope, sample any) map[string]json.RawMessage {
	t.Helper()
	typeOf := reflect.TypeOf(sample)
	if typeOf.Kind() == reflect.Ptr {
		typeOf = typeOf.Elem()
	}
	if typeOf.Kind() != reflect.Struct {
		t.Fatalf("AssertWireKeys 需要结构体指针，实际 %s", typeOf.String())
	}
	allowed := make(map[string]bool, typeOf.NumField())
	required := make(map[string]bool, typeOf.NumField())
	for index := 0; index < typeOf.NumField(); index++ {
		tag := typeOf.Field(index).Tag.Get("json")
		if tag == "" || tag == "-" {
			t.Fatalf("%s.%s 缺少 json tag（生成物必须显式声明 wire 字段名）", typeOf.Name(), typeOf.Field(index).Name)
		}
		parts := strings.Split(tag, ",")
		allowed[parts[0]] = true
		if len(parts) == 1 {
			required[parts[0]] = true
		}
	}

	var body map[string]json.RawMessage
	if err := json.Unmarshal(envelope.Body, &body); err != nil {
		t.Fatalf("%s 回包不是合法 JSON 对象：%v（%q）", typeOf.Name(), err, envelope.Body)
	}
	for key := range body {
		if forbiddenWireKeys[key] || forbiddenWireKeys[strings.ToLower(key)] {
			t.Fatalf("%s 回包泄漏服务器内部字段 %q（只允许 %v）", typeOf.Name(), key, sortedKeys(allowed))
		}
		if key != "" && key[0] >= 'A' && key[0] <= 'Z' {
			t.Fatalf("%s 回包出现 PascalCase 键 %q（wire 上必须 snake_case）", typeOf.Name(), key)
		}
		if !allowed[key] {
			t.Fatalf("%s 回包出现 schema 之外的键 %q（只允许 %v）", typeOf.Name(), key, sortedKeys(allowed))
		}
	}
	for key := range required {
		if _, ok := body[key]; !ok {
			t.Fatalf("%s 回包缺少必填键 %q（实际 %v）", typeOf.Name(), key, sortedKeys(body))
		}
	}
	return body
}

// sortedKeys 稳定输出键名列表（失败信息要可 diff，不能依赖 map 遍历顺序）。
func sortedKeys[V any](table map[string]V) []string {
	names := make([]string, 0, len(table))
	for key := range table {
		names = append(names, key)
	}
	sort.Strings(names)
	return names
}

// Decode 把回包 body 解成 T（失败即终止用例）。
func Decode[T any](t *testing.T, envelope app.Envelope) T {
	t.Helper()
	var value T
	if err := json.Unmarshal(envelope.Body, &value); err != nil {
		t.Fatalf("body 解析失败：%v（%q）", err, envelope.Body)
	}
	return value
}

// RegisterRequest 一个字段齐全的注册请求（含 1 个候选与自设配对码），供各层测试复用。
//
// 配对码（schema_rev 19）已变成必填，而且服务端不再回传它 —— 所以测试只能自己记着
// 发出去的那个码。用 PairCodeFor(deviceID) 派生，同一台设备每次得到同一个码，
// 用例里重连/重复注册的场景不用另外记账。
func RegisterRequest(deviceID string) protocol.SignalingRegister {
	return protocol.SignalingRegister{
		DeviceID:     deviceID,
		PubKey:       []byte{0xAA, 0xBB},
		Candidates:   []protocol.Candidate{{Addr: "192.168.1.20", Port: 24801, Proto: "udp", Kind: "host", Priority: 5}},
		Capabilities: []string{"h264"},
		Profile:      "office",
		PairCode:     PairCodeFor(deviceID),
	}
}

// PairCodeFor 由设备标识派生一个稳定的 6 位配对码（测试用）。
//
// 不用递增计数器：同一设备在同一个用例里多次注册时必须拿到同一个码
// （重连不该被当成"换码"），按 id 派生天然满足。
func PairCodeFor(deviceID string) string {
	hash := fnv.New32a()
	_, _ = hash.Write([]byte(deviceID))
	return fmt.Sprintf("%06d", hash.Sum32()%1000000)
}
