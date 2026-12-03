package registry

import (
	"crypto/rand"
	"encoding/hex"
	"io"
	"strings"
)

// 配对码（schema_rev 19 起由**用户**在被控端设定）。
//
// 新码 8 位、字符取自 PairCodeAlphabet；旧码（6 位纯十进制）在迁移期继续受理 ——
// 用户手里可能还有一张写着 6 位数字的便签，一次格式变更不该让那些设备连不上。
//
// 规范化是三端同一套契约（Go / C++ 宿主与客户端 / 客户端 UI）。取值向量放在
// tests/fixtures/paircode_vectors.json，Go 与 C++ 的单测读**同一份**文件：
// 三种语言各写一份实现是必然的，但「怎么规范化」只能有一个来源 —— 大小写或连字符
// 差一位，用户看到的就是「码明明对，却配对失败」。
//
// 为什么新码是字母数字而不是更长的数字串：8 位十进制仍是同一类可猜空间的问题，
// 而 32 个易认字符取 8 位是 2^40，比 6 位十进制（10^6）高四个数量级，手输长度只多两位。
// 字符表刻意去掉 0/O 与 I/L —— 它们在等宽与手写里互认，误读一次就是一次配对失败。
// 唯一例外是 '1'：方案文档的展示样例 A1B2-C3D4 与共享向量 ABCD-1234 都含它，
// 所以受理集合 = 方案 §3 的 31 字符表 ∪ {'1'}（32 个）。字符表以
// tests/fixtures/paircode_vectors.json 的 alphabet 为准。
//
// 这个文件里没有「生成」函数：服务端生成随机码这条路已经整条删除 ——
// 只要留着它，就总有一条路径能让「屏幕上的码」不是用户设的那个。
const (
	// PairCodeLength 新码规范化后的长度。
	PairCodeLength = 8
	// LegacyPairCodeDigits 旧码长度（纯十进制，迁移期继续受理）。
	LegacyPairCodeDigits = 6
	// PairCodeAlphabet 新码字符集（'1'-'9' + A-Z 去掉 I/L/O，共 32 个）。
	PairCodeAlphabet = "123456789ABCDEFGHJKMNPQRSTUVWXYZ"
)

// pairCodeFormatHint 错误文案里对格式的唯一说法。
//
// 抽成常量是因为它出现在两条错误（缺失 / 格式不合法）里：手抄两遍就会漂成两种说法，
// 而用户「照第一句改完还是连不上」是最贵的一类支持成本。
const pairCodeFormatHint = "8 位字母数字，或 6 位数字（旧码）"

// NormalizePairCode 把用户输入变成存进码表的形式：去掉所有空格与连字符、小写转大写，
// 然后判断长度与字符集。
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
	if len(text) == LegacyPairCodeDigits {
		for index := 0; index < len(text); index++ {
			if text[index] < '0' || text[index] > '9' {
				return "", false
			}
		}
		return PairCode(text), true
	}
	if len(text) == PairCodeLength {
		for index := 0; index < len(text); index++ {
			if !strings.ContainsRune(PairCodeAlphabet, rune(text[index])) {
				return "", false
			}
		}
		return PairCode(text), true
	}
	return "", false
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
