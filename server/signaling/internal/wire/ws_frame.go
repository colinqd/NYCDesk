package wire

import (
	"io"
	"sync"
)

// 两个角色（服务端 / 客户端）共用的帧组装与写出。
//
// 为什么单独抽出来：RFC6455 的帧头组装（FIN 位 + 长度字段 + 可选的 4 字节掩码 + 载荷）
// 在服务端和客户端里是逐字节相同的一段代码，唯一的差别是**要不要掩码**——
// 而这正好是一个参数能表达的东西。复制门禁（§3.5）会把两份同构实现判成重复块，
// 更重要的是：两份各自演进，迟早出现「一边改了长度编码、另一边没改」的错位。
//
// 读方向没法这样统一：掩码校验的**方向相反**（服务端必须掩码、客户端不得掩码），
// 所以 readFrame 仍是两个实现，但两者都调用 EncodeFrameLength / DecodeFrameLength
// 这同一份长度编解码（见 frame_length.go）。

// appendFrame 组一整帧（FIN=1 的单帧）。mask 为 nil 表示不掩码（服务端→客户端）；
// 非 nil 时按 RFC6455 §5.1 对载荷逐字节异或（客户端→服务端必须掩码）。
func appendFrame(opcode byte, payload []byte, mask *[4]byte) []byte {
	frame := make([]byte, 0, 10+4+len(payload))
	frame = append(frame, 0x80|opcode) // FIN=1
	lengthField := EncodeFrameLength(len(payload))
	if mask != nil {
		lengthField[0] |= 0x80
	}
	frame = append(frame, lengthField...)
	if mask != nil {
		frame = append(frame, mask[:]...)
		for index, value := range payload {
			frame = append(frame, value^mask[index%4])
		}
		return frame
	}
	return append(frame, payload...)
}

// frameWriter 保证「同一条连接上的帧不会交织」，并让「过闸门 + 写帧」成为**一个原子动作**。
//
// 两个角色都只需要「上锁 → 整帧一次写出」这一个动作；锁与错误包装放这里，
// 各自的 writeFrame 就只剩「决定掩不掩码、要不要过关闭闸门」这两件业务判断。
type frameWriter struct {
	writeMu sync.Mutex
}

// write 组帧并写出；gate 非 nil 时在**锁内**先过闸门（关闭态检查）。
//
// 闸门为什么必须在锁内（QA 复验提出的 TOCTOU，实测可复现的协议违规）：
// 第一版是 writeFrame 里先 `beginWrite()`（锁外）再进 write() 拿锁，两步之间有一道缝：
//
//	WriteMessage: beginWrite() 通过（此刻未关闭）           ← 已「越过闸门」
//	Close:        markClosed() → 拿锁 → 写 close(1000) → 放锁 → rwc.Close()
//	WriteMessage: 现在才拿到锁 → 写出 data 帧
//
// 结果就是「close 帧之后还有 data 帧」——RFC6455 §5.5.1 明令禁止，而且这类帧序错误
// 在抓包时表现为「对端莫名断链」，极难归因。把闸门挪进锁内之后，
// 「检查」与「写入」之间不再有可以插入 Close 的位置：
// Close 先在锁外关闸（markClosed），之后任何写者拿到锁时看到的一定是已关闭。
//
// 顺带把 appendFrame 也挪进锁内：大载荷（1MiB）时组帧拷贝是微秒级，
// 放在锁外会把这个窗口放大若干个数量级。
func (w *frameWriter) write(dst io.Writer, gate func() error, opcode byte, payload []byte, mask *[4]byte) error {
	w.writeMu.Lock()
	defer w.writeMu.Unlock()
	if gate != nil {
		if err := gate(); err != nil {
			return err
		}
	}
	return writeFully(dst, appendFrame(opcode, payload, mask), "ws")
}
