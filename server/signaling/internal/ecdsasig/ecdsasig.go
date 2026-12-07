// Package ecdsasig 是 P-256 ECDSA 签名的**唯一**实现：DER 编码 + 低 S 归一化。
//
// 为什么单独成包：pin manifest 与升级 manifest 是两类文档（各用自己的域分隔前缀），
// 但它们的数学部分必须完全一样。各写一份的直接后果是「签发端归一了 S、验签端忘了」
// 这类只在半数签名上出现的故障 —— 同一份内容时而能验、时而不能，最难查。
//
// 本包**不**做自研密码学：只用 crypto/ecdsa、crypto/sha256、encoding/asn1、encoding/hex。
package ecdsasig

import (
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"encoding/asn1"
	"encoding/hex"
	"errors"
	"fmt"
	"math/big"
)

// signature ASN.1 DER 的 ECDSA-Sig-Value，与 JCA / CNG / Go 的原生输出一致。
type signature struct {
	R, S *big.Int
}

var (
	// ErrNotHex 签名字段不是十六进制。
	ErrNotHex = errors.New("签名不是 hex")
	// ErrDer 不是合法的 DER ECDSA-Sig-Value。
	ErrDer = errors.New("签名不是合法的 DER ECDSA-Sig-Value")
	// ErrScalar 标量越界或用了高 S（同一签名的第二种编码）。
	ErrScalar = errors.New("签名标量越界或非低 S")
	// ErrMismatch ECDSA 校验不通过。
	ErrMismatch = errors.New("ECDSA 校验不通过")
)

// Sign 用 P-256 私钥对 digest（调用方已做的 SHA-256）签名，返回 DER 签名的 hex。
//
// 低 S 归一化放在签发端：验签端一律拒绝高 S，若签发端不归一，同一份内容的签名会随机
// 有一半被自己拒掉。
func Sign(key *ecdsa.PrivateKey, digest []byte) (string, error) {
	if key == nil {
		return "", fmt.Errorf("签名失败：没有私钥")
	}
	if key.Curve != elliptic.P256() {
		return "", fmt.Errorf("签名失败：密钥不是 P-256")
	}
	r, s, err := ecdsa.Sign(rand.Reader, key, digest)
	if err != nil {
		return "", fmt.Errorf("签名失败：%w", err)
	}
	order := key.Curve.Params().N
	if half := new(big.Int).Rsh(new(big.Int).Set(order), 1); s.Cmp(half) > 0 {
		s = new(big.Int).Sub(order, s)
	}
	der, err := asn1.Marshal(signature{R: r, S: s})
	if err != nil {
		return "", fmt.Errorf("签名编码失败：%w", err)
	}
	return hex.EncodeToString(der), nil
}

// Verify 校验一段 hex DER 签名。错误带上面的哨兵错误，调用方用 errors.Is 分类后再拼自己的文案。
func Verify(public *ecdsa.PublicKey, digest []byte, signatureHex string) error {
	raw, err := hex.DecodeString(signatureHex)
	if err != nil {
		return fmt.Errorf("%w: %v", ErrNotHex, err)
	}
	var parsed signature
	rest, err := asn1.Unmarshal(raw, &parsed)
	if err != nil || len(rest) > 0 || parsed.R == nil || parsed.S == nil {
		return ErrDer
	}
	if public == nil {
		return fmt.Errorf("%w: 公钥为空", ErrMismatch)
	}
	order := public.Curve.Params().N
	half := new(big.Int).Rsh(new(big.Int).Set(order), 1)
	if parsed.R.Sign() <= 0 || parsed.R.Cmp(order) >= 0 ||
		parsed.S.Sign() <= 0 || parsed.S.Cmp(half) > 0 {
		// 高 S 不是"另一段坏签名"，而是同一签名的第二种合法编码：放行它就等于允许
		// 同一份内容有两种字节表示。
		return ErrScalar
	}
	if !ecdsa.Verify(public, digest, parsed.R, parsed.S) {
		return ErrMismatch
	}
	return nil
}
