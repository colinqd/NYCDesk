package app

// 白盒测试（package app，不是 app_test）：
// 这里只测**不依赖网络/夹具**的纯函数——normaliseTransport / unixMilli / deviceInfo。
// 用内部包是因为它们刻意不导出（外部不该知道回包是怎么拼的），而「回包字段的映射规则」
// 恰恰是 QA F1 的核心，必须被永久回归覆盖。
// 注意：本文件不能 import test/harness（harness 反过来 import app，会形成 import 环），
// 所以需要真连接的用例仍然留在 app_test（server_test.go）。

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"io"
	"log"
	"net"
	"strings"
	"testing"
	"time"

	"nycdesk/signaling/internal/protocol"
	"nycdesk/signaling/internal/registry"
)

// startServerForTest 起一个真 Run 并等到 Ready（package app 的白盒测试不能 import
// test/harness：harness 反过来 import app，会形成 import 环）。
// 返回地址与取消函数；t.Cleanup 负责兜底取消。
func startServerForTest(t *testing.T, cfg Config) (string, context.CancelFunc) {
	t.Helper()
	ctx, cancel := context.WithCancel(context.Background())
	ready := make(chan net.Addr, 1)
	cfg.Listen = "127.0.0.1:0"
	cfg.Logger = log.New(io.Discard, "", 0)
	cfg.Ready = func(addr net.Addr) { ready <- addr }
	go func() { _ = Run(ctx, cfg) }()
	select {
	case addr := <-ready:
		t.Cleanup(cancel)
		return addr.String(), cancel
	case <-time.After(3 * time.Second):
		cancel()
		t.Fatal("服务端未在 3s 内就绪")
		return "", cancel
	}
}

func TestNormaliseTransportAcceptsKnownNames(t *testing.T) {
	cases := map[string]string{
		"":       TransportNDJSON, // 零值必须是 ndjson（脚本/单测都按默认承载跑）
		"ndjson": TransportNDJSON,
		"ws":     TransportWS,
	}
	for input, want := range cases {
		got, err := normaliseTransport(input)
		if err != nil {
			t.Fatalf("%q 不该报错：%v", input, err)
		}
		if got != want {
			t.Fatalf("%q 归一成 %q，期望 %q", input, got, want)
		}
	}
}

func TestNormaliseTransportRejectsUnknownName(t *testing.T) {
	// 静默回落会让「以为开了 ws 其实是明文行」这种事故查不出来，所以必须报错。
	if _, err := normaliseTransport("smtp"); err == nil {
		t.Fatal("未知承载必须报错")
	} else if !strings.Contains(err.Error(), "smtp") {
		t.Fatalf("错误信息应包含输入的承载名，实际 %v", err)
	}
	// 拼错大小写也不放过（承载名是协议之外的操作面，大小写不敏感等于多一套等价类）。
	if _, err := normaliseTransport("WS"); err == nil {
		t.Fatal("大写 WS 也应报错（只接受小写 ws）")
	}
}

func TestRunRejectsUnknownTransport(t *testing.T) {
	// Run 的第一件事就是校验承载，错误必须在监听之前返回（不能先占端口再报错）。
	err := Run(context.Background(), Config{Transport: "carrier-pigeon", Logger: log.New(io.Discard, "", 0)})
	if err == nil {
		t.Fatal("未知承载时 Run 必须返回错误")
	}
}

func TestUnixMilliHandlesZeroAndNegative(t *testing.T) {
	if got := unixMilli(time.Time{}); got != 0 {
		t.Fatalf("零值时间应转成 0，实际 %d", got)
	}
	if got := unixMilli(time.Unix(-5, 0)); got != 0 {
		t.Fatalf("1970 之前的负数毫秒应夹到 0（协议字段是 u64），实际 %d", got)
	}
	moment := time.UnixMilli(1712345678901)
	if got := unixMilli(moment); got != 1712345678901 {
		t.Fatalf("毫秒时间戳应原样转换，实际 %d", got)
	}
}

func TestDeviceInfoDropsInternalState(t *testing.T) {
	// QA F1 的核心保证：registry.Device 里有 Addr / LastSeen（对端地址 + 心跳时间），
	// 但它们**不允许**出现在 wire 上。这里把映射后的结构体序列化一遍，逐键检查。
	device := registry.Device{
		ID:           "dev-secret",
		PubKey:       []byte{0xAA, 0xBB},
		Candidates:   []registry.Candidate{{Addr: "10.0.0.9", Port: 1}},
		Capabilities: []string{"h264"},
		Profile:      "cad",
		Addr:         "203.0.113.7",                 // ← 内部状态，不得外泄
		LastSeen:     time.UnixMilli(1712345678901), // ← 内部状态，不得外泄
	}
	raw, err := json.Marshal(deviceInfo(device))
	if err != nil {
		t.Fatalf("序列化失败：%v", err)
	}
	wire := string(raw)
	for _, forbidden := range []string{"addr", "last_seen", "LastSeen", "203.0.113.7", "10.0.0.9"} {
		if strings.Contains(wire, forbidden) {
			t.Fatalf("回包泄漏了内部字段 %q：%s", forbidden, wire)
		}
	}
	for _, required := range []string{`"device_id":"dev-secret"`, `"profile":"cad"`, `"capabilities":["h264"]`} {
		if !strings.Contains(wire, required) {
			t.Fatalf("回包缺少必需内容 %q：%s", required, wire)
		}
	}

	// 深拷贝：改 registry 侧的切片不能影响已经映射出来的回包。
	original := registry.Device{ID: "dev-copy", Capabilities: []string{"h264"}, PubKey: []byte{0x01}}
	mapped := deviceInfo(original)
	original.Capabilities[0] = "h265"
	original.PubKey[0] = 0xFF
	if mapped.Capabilities[0] != "h264" || mapped.PubKey[0] != 0x01 {
		t.Fatal("deviceInfo 必须深拷贝切片，否则回包会和 registry 内部状态共享内存")
	}
}

func TestDeviceInfoCarriesDisplays(t *testing.T) {
	// schema_rev 6：屏表是注册时上报的公开信息，deviceInfo 必须原样带出来。
	// 夹具刻意与 server_test.go 的端到端用例取不同值：本包不能 import test/harness
	// （harness 反过来 import app，会形成 import 环），共享夹具做不到，而同一个字面量
	// 抄两遍只会让两处一起漂移。这里只需要覆盖「映射 + 深拷贝」，跨层 wire 往返由
	// server_test.go 的 TestLookupReplyCarriesDisplays 负责。
	device := registry.Device{
		ID: "dev-display",
		Displays: []registry.Display{
			{ID: 7, X: -2560, Y: -360, Width: 3440, Height: 1440, Scale: 1.25},
			{ID: 9, X: 0, Y: 0, Width: 1080, Height: 1920, Scale: 2},
		},
	}
	mapped := deviceInfo(device)
	if len(mapped.Displays) != 2 {
		t.Fatalf("应带回 2 块屏，实际 %d", len(mapped.Displays))
	}
	if mapped.Displays[0].X != -2560 || mapped.Displays[0].Y != -360 {
		t.Fatalf("负坐标屏的位置丢失：%+v", mapped.Displays[0])
	}
	if mapped.Displays[1].Scale != 2 {
		t.Fatalf("scale 丢失：%v", mapped.Displays[1].Scale)
	}

	// 深拷贝：改 registry 侧的屏表不能影响已映射的回包。
	device.Displays[0].Width = 1
	if mapped.Displays[0].Width != 3440 {
		t.Fatal("deviceInfo 必须深拷贝屏表")
	}
}

func TestWireRepliesAreReplyMessages(t *testing.T) {
	// 协议层保证：每个请求都有**自己的** reply 消息（108..112），不是借用请求 id。
	pairs := map[protocol.MsgID]protocol.MsgID{
		protocol.MsgSignalingRegister:  protocol.MsgSignalingRegisterReply,
		protocol.MsgSignalingLookup:    protocol.MsgSignalingLookupReply,
		protocol.MsgSignalingConnect:   protocol.MsgSignalingConnectReply,
		protocol.MsgSignalingCandidate: protocol.MsgSignalingCandidateReply,
		protocol.MsgSignalingPing:      protocol.MsgSignalingPingReply,
	}
	for request, reply := range pairs {
		meta, ok := protocol.LookupMessage(reply)
		if !ok {
			t.Fatalf("reply id=%d 不在协议元数据表里", reply)
		}
		if meta.Direction != "server_to_client" {
			t.Fatalf("%s 的 direction 必须是 server_to_client，实际 %q", meta.Name, meta.Direction)
		}
		if request == reply {
			t.Fatalf("reply id=%d 不能与请求 id 相同", reply)
		}
	}
}

// relay 是唯一没有独立 reply 的请求：它是 both 方向的同 id 消息，授权本身是推送。
// 这条断言把「不另立 relay_reply」钉在协议元数据上，免得以后有人顺手补一个死消息。
func TestRelayDirectionIsBoth(t *testing.T) {
	meta, ok := protocol.LookupMessage(protocol.MsgSignalingRelay)
	if !ok {
		t.Fatalf("relay(105) 不在协议元数据表里")
	}
	if meta.Direction != "both" {
		t.Fatalf("relay 的 direction 必须是 both（客户端申请 + 服务器推送），实际 %q", meta.Direction)
	}
}

// failingConn 是一个「写永远失败」的 Conn：用来覆盖「写失败必须留痕」的分支（QA F3）。
// 不需要真 socket，所以放在白盒测试里；需要真握手的用例在 app_test / e2e 里。
type failingConn struct {
	writes int
}

func (c *failingConn) ReadMessage() ([]byte, error) { return nil, io.EOF }

func (c *failingConn) WriteMessage([]byte) error {
	c.writes++
	return errors.New("写失败（测试构造）")
}

func (c *failingConn) Close() error { return nil }

// deadlineRecordingConn 记录 SetWriteDeadline 的调用（S-05：写方向必须有超时）。
type deadlineRecordingConn struct {
	failingConn
	deadline time.Time
}

func (c *deadlineRecordingConn) SetWriteDeadline(at time.Time) error {
	c.deadline = at
	return nil
}

func TestSendSetsWriteDeadline(t *testing.T) {
	conn := &deadlineRecordingConn{}
	before := time.Now()
	send(conn, protocol.MsgSignalingError, 0, protocol.SignalingError{Code: string(protocol.ErrorInternal)},
		log.New(io.Discard, "", 0))
	if conn.deadline.IsZero() {
		t.Fatal("send 必须在写之前设置写 deadline（慢读对端不能卡死发送方）")
	}
	if conn.deadline.Before(before.Add(writeTimeout-time.Second)) || conn.deadline.After(time.Now().Add(writeTimeout+time.Second)) {
		t.Fatalf("写 deadline 不在预期窗口：%v", conn.deadline)
	}
}

func TestSendLogsWriteFailure(t *testing.T) {
	var logs bytes.Buffer
	conn := &failingConn{}
	send(conn, protocol.MsgSignalingError, 0, protocol.SignalingError{Code: string(protocol.ErrorInternal)},
		log.New(&logs, "", 0))

	if conn.writes != 1 {
		t.Fatalf("应尝试写 1 次，实际 %d", conn.writes)
	}
	if !strings.Contains(logs.String(), "send id=107 failed") {
		t.Fatalf("写失败必须留日志（第一版用 `_ =` 吞掉了），实际日志 %q", logs.String())
	}
}

func TestSendLogsEncodeFailure(t *testing.T) {
	// chan 无法被 json.Marshal：编码失败同样不能静默 return，否则排查时看不到任何线索。
	var logs bytes.Buffer
	conn := &failingConn{}
	send(conn, protocol.MsgSignalingError, 0, make(chan int), log.New(&logs, "", 0))

	if conn.writes != 0 {
		t.Fatalf("编码失败时不该写连接，实际写了 %d 次", conn.writes)
	}
	if !strings.Contains(logs.String(), "encode id=107 failed") {
		t.Fatalf("编码失败必须留日志，实际日志 %q", logs.String())
	}
}

// schema_rev 15：会话通道身份随 deviceInfo 回传给主控端。
//
// 为什么这条必须有：用户只输 6 位码时，会话 pin 是**每台被控端各自的证书**，内置默认不可能对。
// 服务器这一端唯一的职责是「宿主说什么就转什么」——不校验、不补造、不猜测。
func TestDeviceInfoCarriesSessionPin(t *testing.T) {
	pin := "b4dda2d562468a1ef4bace50bd49b6cc7d7bcafc5aa009c22d6512cd683d5d9f"
	device := registry.Device{ID: "dev-pin", SessionPin: pin}
	if got := deviceInfo(device).SessionPin; got != pin {
		t.Fatalf("session_pin 必须原样回传，实际 %q", got)
	}
	// 宿主没报（旧版本）时必须是空串，而不是服务器编一个值出来：
	// 「客户端拿到一个假的 pin」比「客户端没有 pin」危险得多（后者会手填或拒绝）。
	if got := deviceInfo(registry.Device{ID: "dev-nopin"}).SessionPin; got != "" {
		t.Fatalf("宿主未上报时 session_pin 必须为空，实际 %q", got)
	}
	// 内部状态泄漏的同一道闸：session_pin 不是 addr/last_seen，但要确认它没把这些带出去。
	raw, err := json.Marshal(deviceInfo(registry.Device{
		ID: "dev-pin2", SessionPin: pin, Addr: "203.0.113.9", LastSeen: time.UnixMilli(1712345678901),
	}))
	if err != nil {
		t.Fatalf("序列化失败：%v", err)
	}
	for _, forbidden := range []string{"203.0.113.9", "last_seen"} {
		if strings.Contains(string(raw), forbidden) {
			t.Fatalf("回包泄漏了内部字段 %q：%s", forbidden, raw)
		}
	}
}
