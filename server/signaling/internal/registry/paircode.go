package registry

import (
	"crypto/rand"
	"encoding/hex"
	"io"
	"strings"
)

// 配对码（schema_rev 19 起由**用户**在被控端设定）。
//
// 规则（Captain 2026-12-09 定稿，四端逐条一致：C++ / Go / Kotlin / Dart）：
//  1. 规范化只做两件事：删掉所有 U+0020（空格）与 U+002D（连字符）；ASCII a-z 转大写。
//     其它字符一律原样保留（不做 NFKC、不动全角、不删其它空白）。
//  2. 长度：规范化后 6–64 个 **Unicode 码点**。
//  3. 拒绝：除 U+0020 外的任何空白、任何控制字符、以及 `@`（连接串的分隔符）；
//     拒绝时文案里点名那一个字符。
//  4. 生成/展示：31 字符表、8 位、展示按 4 分组加 `-`（那个 `-` 会被规则 1 吃掉）。
//
// 取值向量放在 tests/fixtures/paircode_vectors.json，四个测试**直接读同一份文件**
// （Go / C++ / Kotlin / Dart）。三种语言各写一份实现是必然的，但「怎么规范化」只能有一个来源。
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
	// PairCodeMinLength 受理的最小长度（按 Unicode 码点）。
	PairCodeMinLength = 6
	// PairCodeMaxLength 受理的最大长度（按 Unicode 码点）：没有上限会让「码」变成一段任意文本，
	// 而它在 wire 上、在 SRP 口令里、在设置文件里各存一份。
	PairCodeMaxLength = 64
	// PairCodeAlphabet **生成/展示**用的字符集：31 个，去掉 0/O/1/I/L（手抄会互相认错）。
	// 只影响我们自己生成与文档示例，不影响受理。
	PairCodeAlphabet = "23456789ABCDEFGHJKMNPQRSTUVWXYZ"
)

// pairCodeFormatHint 错误文案里对格式的唯一说法。
//
// 抽成常量是因为它出现在两条错误（缺失 / 格式不合法）里：手抄两遍就会漂成两种说法，
// 而用户「照第一句改完还是连不上」是最贵的一类支持成本。
const pairCodeFormatHint = "6 到 64 位，字母、数字、特殊字符都可以（空格与连字符会被忽略，不能用 @）"

// PairCodeError 是「这个输入不能当码用」的带原因版本。
//
// 为什么不是只返回 bool：拒绝时必须点名那一个字符（`U+0009` / `@` / `U+00A0`），
// 否则用户只知道"不行"，不知道要删哪个键 —— 而这三个在输入框里都看不见。
type PairCodeError struct {
	Message string
}

func (e *PairCodeError) Error() string { return e.Message }

// isOtherWhitespace 是 Unicode White_Space 去掉 U+0020（它已在规范化里被删掉）。
func isOtherWhitespace(r rune) bool {
	switch r {
	case 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x85, 0xA0, 0x1680, 0x2028, 0x2029, 0x202F, 0x205F, 0x3000:
		return true
	}
	return r >= 0x2000 && r <= 0x200A
}

// isControl 是 C0 控制字符、DEL 与 C1 控制字符。
func isControl(r rune) bool {
	return r < 0x20 || (r >= 0x7F && r <= 0x9F)
}

// ParsePairCode 规范化并校验：合法返回规范形式与 nil，否则返回 ("", 带原因的错误)。
//
// 判定顺序固定：先长度、再逐字符 —— "太短"永远不会被报成"含非法字符"（用户改的方向相反）。
func ParsePairCode(raw string) (PairCode, error) {
	var builder strings.Builder
	builder.Grow(len(raw))
	for _, character := range raw {
		if character == ' ' || character == '-' {
			continue
		}
		if character >= 'a' && character <= 'z' {
			character -= 'a' - 'A'
		}
		builder.WriteRune(character)
	}
	text := builder.String()
	length := len([]rune(text))
	if length < PairCodeMinLength {
		return "", &PairCodeError{Message: "配对码至少 " + itoa(PairCodeMinLength) + " 位（当前 " + itoa(length) + " 位）"}
	}
	if length > PairCodeMaxLength {
		return "", &PairCodeError{Message: "配对码最多 " + itoa(PairCodeMaxLength) + " 位（当前 " + itoa(length) + " 位）"}
	}
	for _, character := range text {
		switch {
		case character == '@':
			return "", &PairCodeError{Message: "配对码不能包含 @（连接串用它分隔码与地址）"}
		case isOtherWhitespace(character):
			return "", &PairCodeError{Message: "配对码不能包含空白字符 " + codePointName(character)}
		case isControl(character):
			return "", &PairCodeError{Message: "配对码不能包含控制字符 " + codePointName(character)}
		}
	}
	return PairCode(text), nil
}

// NormalizePairCode 把用户输入变成存进码表的形式；不合法返回 ("", false)。
func NormalizePairCode(raw string) (PairCode, bool) {
	code, err := ParsePairCode(raw)
	if err != nil {
		return "", false
	}
	return code, true
}

func itoa(value int) string {
	if value == 0 {
		return "0"
	}
	digits := make([]byte, 0, 4)
	for value > 0 {
		digits = append([]byte{byte('0' + value%10)}, digits...)
		value /= 10
	}
	return string(digits)
}

func codePointName(r rune) string {
	const hex = "0123456789ABCDEF"
	buffer := []byte{'U', '+', '0', '0', '0', '0'}
	for index := 5; index >= 2; index-- {
		buffer[index] = hex[r&0xF]
		r >>= 4
	}
	return string(buffer)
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
