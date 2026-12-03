package registry

import (
	"crypto/rand"
	"encoding/hex"
	"io"
	"strings"
)

// 配对码（schema_rev 19 起由**用户**在被控端设定）。
//
// 受理：长度 6 或 8、字符取自 PairCodeAcceptedChars（A-Z0-9，36 个），忽略空格与连字符、转大写。
// 生成/展示：长度 8、字符取自 PairCodeAlphabet（31 个，去掉 0/O/1/I/L）。
// 两者之间差的那 5 个字符（0/O/1/I/L）只影响我们自己生成的码，不影响用户打进来的码。
//
// 规范化是三端同一套契约（Go / C++ 宿主与客户端 / 客户端 UI）。取值向量放在
// tests/fixtures/paircode_vectors.json，Go 与 C++ 的单测读**同一份**文件：
// 三种语言各写一份实现是必然的，但「怎么规范化」只能有一个来源 —— 大小写或连字符
// 差一位，用户看到的就是「码明明对，却配对失败」。
//
// 为什么新码是字母数字而不是更长的数字串：8 位十进制仍是同一类可猜空间的问题，
// 而 31 个易认字符取 8 位是 2^39.6，比 6 位十进制（10^6）高三个数量级，手输长度只多两位。
// 生成字符表去掉 0/O 与 1/I/L —— 它们在等宽与手写里互认，误读一次就是一次配对失败；
// 受理侧不设这条限制（见 PairCodeAcceptedChars 的说明）。两张表都以
// tests/fixtures/paircode_vectors.json 为准，两侧单测断言常量与它逐字节相等。
//
// 这个文件里没有「生成」函数：服务端生成随机码这条路已经整条删除 ——
// 只要留着它，就总有一条路径能让「屏幕上的码」不是用户设的那个。
const (
	// PairCodeLength 新码长度（生成与受理都按它判）。
	PairCodeLength = 8
	// PairCodeShortLength 短码长度（旧 6 位码沿用这个长度，迁移期继续受理）。
	PairCodeShortLength = 6
	// PairCodeAlphabet **生成/展示**用的字符集：31 个，去掉 0/O/1/I/L（手抄会互相认错）。
	// 只影响我们自己生成与文档示例，不影响受理。
	PairCodeAlphabet = "23456789ABCDEFGHJKMNPQRSTUVWXYZ"
	// PairCodeAcceptedChars **受理**用的字符集：A-Z 与 0-9 全部 36 个。
	//
	// 为什么受理比生成宽（Captain 2026-12-03 定的口径，与 Android ConnectCode 同一版）：
	// 码是「与另一端存的值逐字符相等」，不是靠字符集算概率；把「像 O 的 0」判成格式错误，
	// 只会让用户看到「我打的就是它，却连不上」。主机端是码的写入方，客户端允许手输，
	// 所以判定放在「长度 6 或 8」这一层，字符集只约束我们生成的码。
	PairCodeAcceptedChars = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"
)

// pairCodeFormatHint 错误文案里对格式的唯一说法。
//
// 抽成常量是因为它出现在两条错误（缺失 / 格式不合法）里：手抄两遍就会漂成两种说法，
// 而用户「照第一句改完还是连不上」是最贵的一类支持成本。
const pairCodeFormatHint = "6 或 8 位字母数字（A-Z、0-9），空格与连字符会被忽略"

// NormalizePairCode 把用户输入变成存进码表的形式：去掉所有空格与连字符、小写转大写，
// 然后判长度（6 或 8）与字符集（A-Z0-9，见 PairCodeAcceptedChars）。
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
	if len(text) != PairCodeShortLength && len(text) != PairCodeLength {
		return "", false
	}
	for index := 0; index < len(text); index++ {
		if !strings.ContainsRune(PairCodeAcceptedChars, rune(text[index])) {
			return "", false
		}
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
