package wire

import (
	"bufio"
	"encoding/binary"
	"errors"
	"io"
	"strings"
	"testing"
)

// 测试用收发布料。
//
// 为什么要有这些 helper：NDJSON 与两个 WebSocket 角色（服务端/客户端）的测试里，
// 「关闭语义」「协议错误必须带可定位的信息」「跳握手 + 读一帧」这三段是逐行相同的骨架，
// 而 §3.5 的复制门禁按 40 token 窗口扫，这种 40+ token 的样板会被判成重复块（>3% 直接失败）。
// 收成 helper 之后，每个用例只剩「写什么 / 期望什么」——这是真的消除复制，不是调阈值。

// writeAll 写入一段原始字节，失败即终止用例。
func writeAll(t *testing.T, w io.Writer, data []byte) {
	t.Helper()
	if _, err := w.Write(data); err != nil {
		t.Fatalf("写入失败：%v", err)
	}
}

// readMsg 读一条消息，失败即终止用例。
func readMsg(t *testing.T, conn Conn) []byte {
	t.Helper()
	msg, err := conn.ReadMessage()
	if err != nil {
		t.Fatalf("ReadMessage 失败：%v", err)
	}
	return msg
}

// assertCloseIsIdempotent 三个实现（NDJSON / WS 服务端 / WS 客户端）共用的关闭语义断言。
//
// 三条判据就是 F3 的验收：重复关不报错、关了就写不进去、写不进去要能被调用方看见。
func assertCloseIsIdempotent(t *testing.T, conn Conn) {
	t.Helper()
	if err := conn.Close(); err != nil {
		t.Fatalf("首次 Close 失败：%v", err)
	}
	if err := conn.Close(); err != nil {
		t.Fatalf("重复 Close 应返回同一结果（成功时为 nil），实际 %v", err)
	}
	if err := conn.WriteMessage([]byte("after-close")); !errors.Is(err, ErrClosed) {
		t.Fatalf("Close 之后写消息必须返回 ErrClosed，实际 %v", err)
	}
}

// assertNormalCloseFrame 断言读到的是「正常关闭」帧：opcode 0x8 + 2 字节状态码 1000。
//
// F3 的验收就是这一条：对端必须能读到 close 帧，而不是只能靠 TCP RST/EOF 猜。
// 服务端与客户端两侧共用（方向相反、格式相同）。
func assertNormalCloseFrame(t *testing.T, opcode byte, payload []byte) {
	t.Helper()
	if opcode != opClose {
		t.Fatalf("期望 close(0x8)，实际 0x%X", opcode)
	}
	if len(payload) != 2 {
		t.Fatalf("close 载荷应为 2 字节状态码，实际 %d 字节", len(payload))
	}
	if code := binary.BigEndian.Uint16(payload); code != closeNormal {
		t.Fatalf("期望状态码 %d，实际 %d", closeNormal, code)
	}
}

// assertBadFrameMentions 断言确实是协议错误，且错误信息能定位问题（不是光秃秃的 ErrBadFrame）。
//
// 为什么要查文案：wire 是唯一能说清「对端哪里违规」的地方；上层只会打日志，
// 信息丢了之后线上就只能看到「连接断了」，这正是 F2/F3 修复前的状态。
func assertBadFrameMentions(t *testing.T, err error, hint string) {
	t.Helper()
	if !errors.Is(err, ErrBadFrame) {
		t.Fatalf("必须判协议错误（ErrBadFrame），实际 %v", err)
	}
	if !strings.Contains(err.Error(), hint) {
		t.Fatalf("错误信息应提到 %q，实际 %v", hint, err)
	}
}

// skipHandshakeRequest 吃掉客户端写在流里的握手请求（读到空行为止）。
//
// 客户端的握手请求与业务帧走同一条流；用例要读「客户端发出的帧」就必须先跳过它。
func skipHandshakeRequest(t *testing.T, reader *bufio.Reader) {
	t.Helper()
	for {
		line, err := reader.ReadString('\n')
		if err != nil {
			t.Fatalf("读握手请求失败：%v", err)
		}
		if line == "\r\n" {
			return
		}
	}
}

// decodeTestFrameLength 测试侧**独立实现**的载荷长度解析（126/127 扩展长度）。
//
// 为什么不直接用 wire.DecodeFrameLength：那是被测对象本身，测试再调它就成了自证
// （编码与解码错得一样对称，两边都发现不了）。这里按 RFC6455 §5.2 的字面语义自己算一遍。
func decodeTestFrameLength(reader *bufio.Reader, marker byte) (uint64, error) {
	switch marker {
	case 126:
		var extended [2]byte
		if _, err := io.ReadFull(reader, extended[:]); err != nil {
			return 0, err
		}
		return uint64(binary.BigEndian.Uint16(extended[:])), nil
	case 127:
		var extended [8]byte
		if _, err := io.ReadFull(reader, extended[:]); err != nil {
			return 0, err
		}
		return binary.BigEndian.Uint64(extended[:]), nil
	default:
		return uint64(marker), nil
	}
}

// requireTestFrameLength 同上的「失败即终止用例」版本（客户端帧读取用）。
func requireTestFrameLength(t *testing.T, reader *bufio.Reader, marker byte) uint64 {
	t.Helper()
	length, err := decodeTestFrameLength(reader, marker)
	if err != nil {
		t.Fatalf("读扩展长度失败：%v", err)
	}
	return length
}

// readClientFrame 跳过握手请求后读一帧客户端写出的帧，并解掩码。
//
// 顺手把「客户端帧必须掩码」变成结构断言：掩码位没置上就是失败，
// 不需要每个用例自己再查一遍 header（那正是复制块的来源）。
func readClientFrame(t *testing.T, source io.Reader) (byte, []byte) {
	t.Helper()
	reader := bufio.NewReader(source)
	skipHandshakeRequest(t, reader)

	var header [2]byte
	if _, err := io.ReadFull(reader, header[:]); err != nil {
		t.Fatalf("读客户端帧头失败：%v", err)
	}
	if header[1]&0x80 == 0 {
		t.Fatal("客户端帧必须掩码：第二字节的 0x80 位没置上")
	}
	length := requireTestFrameLength(t, reader, header[1]&0x7F)
	var mask [4]byte
	if _, err := io.ReadFull(reader, mask[:]); err != nil {
		t.Fatalf("读掩码失败：%v", err)
	}
	// 金丝雀：掩码 key 全 0 协议上合法，但等于「没掩码」（按 key 判定的中间盒会失效）。
	// 客户端用 crypto/rand 生成，全 0 概率 2^-32；真出现说明随机源退化了，必须当故障。
	// 服务端侧的镜像断言是 TestWebSocketRejectsUnmaskedClientFrame（未掩码帧一律拒绝）。
	if mask == ([4]byte{}) {
		t.Fatal("客户端掩码 key 全 0：等于未掩码，随机源可能已退化")
	}
	payload := make([]byte, length)
	if length > 0 {
		if _, err := io.ReadFull(reader, payload); err != nil {
			t.Fatalf("读载荷失败：%v", err)
		}
		for index := range payload {
			payload[index] ^= mask[index%4]
		}
	}
	return header[0] & 0x0F, payload
}
