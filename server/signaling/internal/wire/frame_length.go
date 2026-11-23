package wire

import (
	"encoding/binary"
	"fmt"
	"io"
)

// 帧长编码/解码的唯一实现。
//
// 为什么单独抽一个文件（而不是让 ws.go 和测试夹具各写一遍）：
// 「126/127 扩展长度」这段位运算在服务端组帧、服务端解帧、测试客户端组帧、测试客户端解帧
// 四处都需要，各写一遍就是四份可能悄悄分歧的实现——而这种分歧的表现是「偶发解析错位」，
// 极难定位。§3.5 的复制门禁也正是抓这类结构级复制。
//
// 名字导出（Encode/DecodeFrameLength）是因为 server/signaling/test/harness 的 WS 测试客户端
// 需要复用它们；导出比复制安全。

// lengthMarker16 / lengthMarker64 是 RFC6455 §5.2 的两个扩展长度标记。
const (
	lengthMarker16 byte = 126
	lengthMarker64 byte = 127
)

// EncodeFrameLength 把载荷长度编码成帧头里的长度字段（1 / 3 / 9 字节）。
//
// 注意：返回的字节不含掩码位——掩码位由调用方按角色设置（服务端→客户端不掩码，
// 客户端→服务端必须掩码）。
func EncodeFrameLength(length int) []byte {
	switch {
	case length < int(lengthMarker16):
		return []byte{byte(length)}
	case length <= 0xFFFF:
		return []byte{lengthMarker16, byte(length >> 8), byte(length)}
	default:
		out := make([]byte, 9)
		out[0] = lengthMarker64
		binary.BigEndian.PutUint64(out[1:], uint64(length))
		return out
	}
}

// DecodeFrameLength 读取扩展长度并返回真实载荷长度。
//
// marker 是帧头第二字节的 7 位长度字段；只有 126 / 127 才需要继续读扩展字节。
func DecodeFrameLength(r io.Reader, marker byte) (uint64, error) {
	switch uint64(marker) {
	case 126:
		var extended [2]byte
		if _, err := io.ReadFull(r, extended[:]); err != nil {
			return 0, fmt.Errorf("%w: 16 位扩展长度读取失败：%v", ErrBadFrame, err)
		}
		return uint64(binary.BigEndian.Uint16(extended[:])), nil
	case 127:
		var extended [8]byte
		if _, err := io.ReadFull(r, extended[:]); err != nil {
			return 0, fmt.Errorf("%w: 64 位扩展长度读取失败：%v", ErrBadFrame, err)
		}
		return binary.BigEndian.Uint64(extended[:]), nil
	default:
		return uint64(marker), nil
	}
}
