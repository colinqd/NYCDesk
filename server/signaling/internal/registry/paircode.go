package registry

import (
	"crypto/rand"
	"encoding/binary"
	"encoding/hex"
	"fmt"
	"io"
)

// 配对码：6 位十进制数字，一次性，默认 10 分钟过期。
//
// 为什么是 6 位数字：用户要在被控端屏幕上读出、在主控端手输。字母会引入
// 0/O、1/l 的误读，纯数字最短可读长度就是 6。
const (
	// PairCodeDigits 配对码位数（见 protocol/schema/protocol.toml 里 lookup.code 的说明）。
	PairCodeDigits = 6
	// pairCodeSpace 配对码取值空间 = 10^6。
	pairCodeSpace = 1000000
)

// GeneratePairCode 用给定随机源生成 6 位配对码。
//
// 均匀性：读 8 字节取模 10^6。2^64 mod 10^6 的偏差量级 < 1e-14，
// 远小于「6 位数字本身可暴力枚举」带来的风险，因此不做拒绝采样。
func GeneratePairCode(reader io.Reader) (PairCode, error) {
	if reader == nil {
		return "", fmt.Errorf("registry: 缺少随机源")
	}
	var raw [8]byte
	if _, err := io.ReadFull(reader, raw[:]); err != nil {
		return "", fmt.Errorf("registry: 读取随机源失败：%w", err)
	}
	value := binary.BigEndian.Uint64(raw[:]) % pairCodeSpace
	return PairCode(fmt.Sprintf("%0*d", PairCodeDigits, value)), nil
}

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
