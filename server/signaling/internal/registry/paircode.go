package registry

import (
	"crypto/rand"
	"encoding/hex"
	"io"
)

// 配对码：6 位十进制数字，由**用户**在被控端设定（schema_rev 19）。
//
// 为什么是 6 位数字：用户要在被控端上自己输、在主控端手输。字母会引入
// 0/O、1/l 的误读，纯数字最短可读长度就是 6。
//
// 这个文件里不再有"生成"函数：服务端生成随机码这条路已经整条删除 ——
// 只要留着它，就总有一条路径能让"屏幕上的码"不是用户设的那个。
const (
	// PairCodeDigits 配对码位数（见 protocol/schema/protocol.toml 里 register.pair_code 的说明）。
	PairCodeDigits = 6
)

// ValidPairCode 报告格式是否合法（6 位纯数字）。不判断是否存在/是否过期。
func ValidPairCode(code PairCode) bool {
	text := string(code)
	if len(text) != PairCodeDigits {
		return false
	}
	for index := 0; index < len(text); index++ {
		if text[index] < '0' || text[index] > '9' {
			return false
		}
	}
	return true
}

// relayToken 生成 16 字节随机令牌（十六进制 32 字符）。
func relayToken(reader io.Reader) (string, error) {
	if reader == nil {
		reader = rand.Reader
	}
	var raw [16]byte
	if _, err := io.ReadFull(reader, raw[:]); err != nil {
		return "", err
	}
	return hex.EncodeToString(raw[:]), nil
}
