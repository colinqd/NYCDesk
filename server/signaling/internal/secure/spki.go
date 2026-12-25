package secure

import (
	"crypto/sha256"
	"crypto/x509"
	"encoding/base64"
	"encoding/hex"
	"errors"
	"fmt"
	"strings"
)

// SPKI（Subject Public Key Info）指纹。
//
// **固定的对象是公钥，不是整张证书**（P1-1 要点 1）：
//   - 证书续期只换签名与有效期，公钥不变 ⇒ 对 SPKI 做 pin 时全网不断线；
//   - 对整张证书 DER 做 hash 则每次续期都要把所有客户端重新配一遍 pin，
//     实际运维中一定会被改成「关了校验先上线」。
//
// 另一个容易踩的坑：`x509.Certificate.RawSubjectPublicKeyInfo` 是**已经 DER 编码好的**
// SubjectPublicKeyInfo，可以直接 hash；不要自己重新 Marshal，也不要 hash `RawSubjectPublicKeyInfo`
// 里的裸公钥位串（那会漏掉算法标识，不同曲线的同长度密钥可能撞成同一个指纹）。
const (
	// FingerprintSize SPKI SHA-256 摘要字节数。
	FingerprintSize = sha256.Size
	// FingerprintHexLength 指纹的十六进制长度（64）。
	FingerprintHexLength = 2 * FingerprintSize
	// shortPrefixBytes 日志/错误信息里只印前 4 字节（8 hex）：足够人工比对，不足以被离线爆破。
	shortPrefixBytes = 4
	// base64Prefix 让 base64 形式的 pin 与 hex 形式不可能混淆（hex 里没有 ':'）。
	base64Prefix    = "b64:"
	base64URLPrefix = "b64url:"
)

// Fingerprint 是一个 SPKI SHA-256 指纹。
//
// 用**别名**而不是 `type Fingerprint [32]byte`：P1-1 冻结签名写的是 `([32]byte, error)`，
// 别名让 `Fingerprint` 与 `[32]byte` 完全同型（可直接互传、可作 map 键），
// 又不必在每个调用点写魔数 32。定义新类型会让「照文档签名实现」出现一次无谓转换。
type Fingerprint = [32]byte

// FingerprintRawSPKI 对一段**已经 DER 编码的 SPKI**求 SHA-256。
//
// 单独导出是为了让调用方在已持有 `RawSubjectPublicKeyInfo` 时不必构造 x509.Certificate
// （测试夹具与证书生成工具需要这个入口）。
func FingerprintRawSPKI(spkiDER []byte) Fingerprint {
	return sha256.Sum256(spkiDER)
}

// FingerprintSPKI 对一张证书的 SPKI 求 SHA-256（入参是证书 DER）。
//
// 契约（P1-1 冻结签名）：`FingerprintSPKI(der []byte) ([32]byte, error)`。
// 返回匿名数组而不是命名类型，是为了让 `[32]byte` 与调用方的字面量互操作；
// Fingerprint 只是它的别名载体（同一底层类型，可直接赋值）。
// 生产路径用 FingerprintCertificate；本入口供测试与文档对照契约算法（三端注释引用此名）。
func FingerprintSPKI(certDER []byte) (Fingerprint, error) {
	if len(certDER) == 0 {
		return Fingerprint{}, errors.New("secure: 证书 DER 为空")
	}
	cert, err := x509.ParseCertificate(certDER)
	if err != nil {
		return Fingerprint{}, fmt.Errorf("secure: 解析证书 DER 失败：%w", err)
	}
	return FingerprintCertificate(cert)
}

// FingerprintCertificate 对已解析证书求 SPKI 指纹（客户端握手回调里用的是这条）。
func FingerprintCertificate(cert *x509.Certificate) (Fingerprint, error) {
	if cert == nil {
		return Fingerprint{}, errors.New("secure: 证书为 nil")
	}
	if len(cert.RawSubjectPublicKeyInfo) == 0 {
		return Fingerprint{}, errors.New("secure: 证书缺少 RawSubjectPublicKeyInfo")
	}
	return FingerprintRawSPKI(cert.RawSubjectPublicKeyInfo), nil
}

// FingerprintHex 输出小写 64 位 hex —— 日志、`--tls-pin`、报告里的**唯一**格式。
//
// 小写固定不用 %X/%x 混用：同一份 pin 在文档、脚本、日志里大小写不一致时，
// `grep` 会静默漏掉，而 pin 不匹配的故障现象是「连不上」，排查成本极高。
func FingerprintHex(f Fingerprint) string {
	return hex.EncodeToString(f[:])
}

// ShortFingerprint 前 8 个 hex 字符，用于日志行（`pin=1a2b3c4d`）。
func ShortFingerprint(f Fingerprint) string {
	return hex.EncodeToString(f[:shortPrefixBytes])
}

// ParseFingerprint 解析一条 pin：默认 hex（64 位，大小写不敏感），
// `b64:` / `b64url:` 前缀表示 base64（带不带补位都接受）。
//
// 为什么两种都收：hex 便于肉眼比对与 grep，base64 便于从浏览器/openssl 输出直接粘贴；
// 但两种格式必须**能区分**，否则 64 个字符的串到底是 hex 还是 base64 只能靠猜——
// 猜错的后果是 pin 不匹配，而错误信息会让人以为是证书问题。
func ParseFingerprint(text string) (Fingerprint, error) {
	trimmed := strings.TrimSpace(text)
	if trimmed == "" {
		return Fingerprint{}, errors.New("secure: pin 为空")
	}
	switch {
	case strings.HasPrefix(trimmed, base64Prefix):
		return parseBase64Fingerprint(trimmed[len(base64Prefix):], base64.StdEncoding, base64.RawStdEncoding)
	case strings.HasPrefix(trimmed, base64URLPrefix):
		return parseBase64Fingerprint(trimmed[len(base64URLPrefix):], base64.URLEncoding, base64.RawURLEncoding)
	}
	if len(trimmed) != FingerprintHexLength {
		return Fingerprint{}, fmt.Errorf("secure: pin 应为 %d 位 hex（或加 b64:/b64url: 前缀），实际长度 %d",
			FingerprintHexLength, len(trimmed))
	}
	raw, err := hex.DecodeString(strings.ToLower(trimmed))
	if err != nil {
		return Fingerprint{}, fmt.Errorf("secure: pin 不是合法 hex：%w", err)
	}
	return copyFingerprint(raw), nil
}

// parseBase64Fingerprint 依次尝试带补位与不带补位的 base64 编码。
func parseBase64Fingerprint(text string, padded, raw *base64.Encoding) (Fingerprint, error) {
	trimmed := strings.TrimSpace(text)
	decoded, err := padded.DecodeString(trimmed)
	if err != nil {
		decoded, err = raw.DecodeString(strings.TrimRight(trimmed, "="))
	}
	if err != nil {
		return Fingerprint{}, fmt.Errorf("secure: pin 不是合法 base64：%w", err)
	}
	if len(decoded) != FingerprintSize {
		return Fingerprint{}, fmt.Errorf("secure: pin 解码后应为 %d 字节，实际 %d", FingerprintSize, len(decoded))
	}
	return copyFingerprint(decoded), nil
}

// copyFingerprint 把切片拷进定长数组（避免 [0:32] 切片转换在长度不足时 panic）。
func copyFingerprint(raw []byte) Fingerprint {
	var out Fingerprint
	copy(out[:], raw)
	return out
}
