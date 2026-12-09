package registry

import (
	"crypto/rand"
	"encoding/hex"
	"io"
	"strings"
)

// 配对码（schema_rev 19 起由**用户**在被控端设定）。
//
// 受理：规范化后长度 ≥ 6、**字符不限**（字母/数字/特殊字符都收），忽略空格与连字符、转大写。
// 生成/展示：长度 8、字符取自 PairCodeAlphabet（31 个，去掉 0/O/1/I/L）。
//
// 用户 2026-12-09 定：两个模式（直连 / 信令）的要求必须一致，而且「6 位以上就行、字母数字与
// 特殊字符都收、额外的要求不要」。改前这里是「长度必须 6 或 8、只收 A-Z0-9」，桌面设置页又是
// `^[0-9]{6}$` —— 用户设的码能不能用取决于从哪条路设的。
//
// 规范化是三端同一套契约（Go / C++ 宿主与客户端 / 客户端 UI）。取值向量放在
// tests/fixtures/paircode_vectors.json，Go 与 C++ 的单测读**同一份**文件：
// 三种语言各写一份实现是必然的，但「怎么规范化」只能有一个来源 —— 大小写或连字符
// 差一位，用户看到的就是「码明明对，却配对失败」。
//
// 为什么新码是字母数字而不是更长的数字串：8 位十进制仍是同一类可猜空间的问题，
// 而 31 个易认字符取 8 位是 2^39.6，比 6 位十进制（10^6）高三个数量级，手输长度只多两位。
// 生成字符表去掉 0/O 与 1/I/L —— 它们在等宽与手写里互认，误读一次就是一次配对失败；
// 受理侧连字符集都不设（见 NormalizePairCode）。生成表与受理下限都以
// tests/fixtures/paircode_vectors.json 为准，两侧单测断言常量与它逐字节相等。
//
// 这个文件里没有「生成」函数：服务端生成随机码这条路已经整条删除 ——
// 只要留着它，就总有一条路径能让「屏幕上的码」不是用户设的那个。
const (
	// PairCodeLength 新码长度（**只约束生成/展示**；受理按 PairCodeMinLength 判下限）。
	PairCodeLength = 8
	// PairCodeMinLength 受理的最小长度（用户 2026-12-09 定：6 位以上即可，没有上限）。
	PairCodeMinLength = 6
	// PairCodeAlphabet **生成/展示**用的字符集：31 个，去掉 0/O/1/I/L（手抄会互相认错）。
	// 只影响我们自己生成与文档示例，不影响受理。
	PairCodeAlphabet = "23456789ABCDEFGHJKMNPQRSTUVWXYZ"
)

// pairCodeFormatHint 错误文案里对格式的唯一说法。
//
// 抽成常量是因为它出现在两条错误（缺失 / 格式不合法）里：手抄两遍就会漂成两种说法，
// 而用户「照第一句改完还是连不上」是最贵的一类支持成本。
const pairCodeFormatHint = "6 位以上，字母、数字、特殊字符都可以（空格与连字符会被忽略）"

// NormalizePairCode 把用户输入变成存进码表的形式：去掉所有空格与连字符、小写转大写，
// 然后判长度（≥ PairCodeMinLength）。字符不再受限 —— 空格与连字符仍然不计入（抄写容错），
// 其余字符（含特殊字符与 `@`）原样保留。
//
// 合法返回 (规范形式, true)；不合法返回 ("", false)。空串不是「一个空的码」，而是
// 「这个输入不能当码用」—— 两者在调用方那里的处置不同（PAIR_CODE_REQUIRED vs
// PAIR_CODE_INVALID），所以用一个显式的 bool 表达，而不是让调用方去比空串。
func NormalizePairCode(raw string) (PairCode, bool) {
	var builder strings.Builder
	builder.Grow(len(raw))
	for index := 0; index < len(raw); index++ {
		character := raw[index]
		switch {
		case character == ' ' || character == '-':
			continue
		case character >= 'a' && character <= 'z':
			character -= 'a' - 'A'
		}
		builder.WriteByte(character)
	}
	text := builder.String()
	if len(text) < PairCodeMinLength {
		return "", false
	}
	return PairCode(text), true
}

// ValidPairCode 报告 code 是否**已经是**规范形式且合法。
//
// 判据是「规范化之后还是它自己」：码表与 wire 上只认规范形式，带连字符或小写的输入
// 必须在**进入系统的那一步**被 NormalizePairCode 转掉。写成宽松版（内部规范化后判合法）
// 会让一张带连字符的键悄悄进码表，而查询侧按规范形式去查 —— 表现是「注册成功、查不到」。
func ValidPairCode(code PairCode) bool {
	normalized, ok := NormalizePairCode(string(code))
	return ok && normalized == code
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
