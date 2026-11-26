package secure

import (
	"crypto/x509"
	"errors"
	"fmt"
	"strings"
)

// MaxPins 一个 PinSet 最多容纳的固定值（P1-1 冻结签名：`pins [4][32]byte`）。
//
// 为什么是 4：轮换需要「旧 + 新」同时有效，留 4 条可以容纳一次连续的两次轮换
// （例如证书 A→B→C 的过渡期），再多就会让「哪些还被信任」变得难以审计。
const MaxPins = 4

// ErrPinMismatch 客户端握手时对端 SPKI 不在固定集合内。
//
// 用哨兵错误而不是字符串：signtool / 冒烟脚本 / e2e 都要把它映射成
// `TLS_PIN_MISMATCH` 并区分于「连不上」「证书过期」「TLS 版本不对」三种失败——
// 这四种在运维眼里都是"连不上"，但处置动作完全不同。
var ErrPinMismatch = errors.New("secure: TLS SPKI pin 不匹配")

// ErrNoPin ErrPinMismatch 的姊妹：配置层面没给任何 pin（属于编码/配置错误，
// 不是攻击面）。拆开是为了让「忘记配 pin」在启动时立刻失败，而不是握手时才失败。
var ErrNoPin = errors.New("secure: 没有配置任何 pin（拒绝在无对端校验的情况下握手）")

// ErrChainIncomplete 对端握手时只发了叶子证书，没有把签发它的 CA 一起发出来。
//
// 单独一个错误而不是复用 ErrPinMismatch：这两件事的处置动作相反。
// pin 不匹配说明「连到的那台不是我们配的那台」；链不完整说明「那台是我们要的，
// 但它的部署方式属于切换前的旧形态（cert.pem 只有叶子）」。
// 静默退回校验叶子是绝对不能做的——那会让一半客户端钉叶子、一半钉中间 CA，
// 而两边日志都写「pin 通过」，正是最难查的假绿。
var ErrChainIncomplete = errors.New("secure: 证书链不完整（对端没有随叶子一起发签发它的 CA）")

// PinSet 一组被信任的 SPKI 指纹（不可变值类型）。
type PinSet struct {
	pins [MaxPins][FingerprintSize]byte
	n    int
}

// Len 已配置的 pin 条数。
func (p PinSet) Len() int { return p.n }

// Empty 报告是否没有任何 pin。
func (p PinSet) Empty() bool { return p.n == 0 }

// ParsePins 解析 `--tls-pin=ab12…,cd34…` 形式的逗号分隔列表（支持轮换）。
//
// 规则：
//   - 逗号分隔，允许空格与尾随逗号（脚本里拼接容易多一个）；
//   - 每条走 ParseFingerprint（hex / b64: / b64url:）；
//   - 空串 → 返回空 PinSet 且**不报错**：调用方（app/launch）用 Empty() 决定
//     「没配 pin」是不是致命错误，这里报错会让「不使用 TLS 的明文模式」无法复用同一份解析。
//   - 超过 MaxPins 条 → 报错（静默丢弃会让「我明明加了新 pin」变成无从解释的握手失败）。
func ParsePins(csv string) (PinSet, error) {
	var set PinSet
	trimmed := strings.TrimSpace(csv)
	if trimmed == "" {
		return set, nil
	}
	for index, item := range strings.Split(trimmed, ",") {
		if strings.TrimSpace(item) == "" {
			continue // 尾随/连续逗号：跳过，不当作错误
		}
		fingerprint, err := ParseFingerprint(item)
		if err != nil {
			return PinSet{}, fmt.Errorf("secure: 第 %d 条 pin 非法：%w", index+1, err)
		}
		if set.n >= MaxPins {
			return PinSet{}, fmt.Errorf("secure: pin 最多 %d 条，实际超过（轮换请先下线旧值）", MaxPins)
		}
		set.pins[set.n] = fingerprint
		set.n++
	}
	return set, nil
}

// NewPinSet 用已解析的指纹构造 PinSet（测试与代码内固定值用）。
func NewPinSet(fingerprints ...Fingerprint) (PinSet, error) {
	var set PinSet
	if len(fingerprints) > MaxPins {
		return PinSet{}, fmt.Errorf("secure: pin 最多 %d 条，实际 %d 条", MaxPins, len(fingerprints))
	}
	for _, fingerprint := range fingerprints {
		set.pins[set.n] = fingerprint
		set.n++
	}
	return set, nil
}

// Verify 检查**签发 CA** 的 SPKI 是否在固定集合内，返回命中的那条指纹（日志用）。
//
// 固定的对象是「签发叶子的 CA」而不是叶子本身（P1-1 之后的口径调整）：
//   - 叶子每 90 天换一把新私钥，钉叶子意味着每次续期都要给每台客户端推新的 endpoint.json；
//   - 叶子私钥泄露时，钉叶子会让持有该私钥的攻击者直接通过校验，钉中间 CA 则需要
//     中间 CA 私钥才能签出一张能过的叶子。
//
// 具体挑哪张证书由调用方（客户端握手回调）负责，本函数只做「一张证书 vs 一组 pin」。
//
// 常量时间纪律：**遍历全部 pin、不提前 break**。若命中第一条就返回，
// 攻击者可以用「响应快 = 命中了第一条」反推我们信任哪些证书的顺序；
// 这里每一条都比较一次，成功与否用累加变量记录（与 pin.go 的注释一起构成证据）。
//
// 错误信息只印对端指纹的前 8 个 hex，不印期望值全集：
// 日志会被收集/上报，把完整 pin 打进日志等于给攻击者一份「该伪造哪个公钥」的清单。
func (p PinSet) Verify(ca *x509.Certificate) (Fingerprint, error) {
	if ca == nil {
		return Fingerprint{}, fmt.Errorf("%w: 对端没有提供证书", ErrPinMismatch)
	}
	if p.n == 0 {
		return Fingerprint{}, ErrNoPin
	}
	actual, err := FingerprintCertificate(ca)
	if err != nil {
		return Fingerprint{}, fmt.Errorf("%w: %v", ErrPinMismatch, err)
	}
	matched := 0
	var hit Fingerprint
	for index := 0; index < p.n; index++ {
		if ConstantTimeEqualBytes(actual[:], p.pins[index][:]) {
			matched++
			hit = p.pins[index]
		}
	}
	if matched == 0 {
		return Fingerprint{}, fmt.Errorf("%w: 对端签发 CA 的 spki=%s…（已固定 %d 条，均不匹配）",
			ErrPinMismatch, ShortFingerprint(actual), p.n)
	}
	return hit, nil
}

// VerifyCertificateDER 便捷入口：直接喂证书 DER（测试与脚本用）。
func (p PinSet) VerifyCertificateDER(certDER []byte) error {
	cert, err := x509.ParseCertificate(certDER)
	if err != nil {
		return fmt.Errorf("%w: 解析对端证书失败：%v", ErrPinMismatch, err)
	}
	_, err = p.Verify(cert)
	return err
}

// ShortList 返回每条 pin 的前 8 个 hex（日志用）。
func (p PinSet) ShortList() []string {
	out := make([]string, 0, p.n)
	for index := 0; index < p.n; index++ {
		out = append(out, ShortFingerprint(p.pins[index]))
	}
	return out
}
