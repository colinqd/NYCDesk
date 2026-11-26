package pinmanifest

import (
	"crypto/ecdsa"
	"errors"
	"time"

	"nycdesk/signaling/internal/endpointconfig"
)

// 本轮契约见 docs/pin-manifest.md。哨兵错误的名字就是契约里的分类（§7）：
// 调用方（客户端 UI、运维脚本）必须能区分「签名不对」「过期」「没有可用配置」，
// 三者在用户眼里都是"连不上"，处置动作却完全不同。
var (
	ErrMalformed          = errors.New("pinmanifest: manifest 结构非法")
	ErrUnsigned           = errors.New("pinmanifest: manifest 没有签名")
	ErrUnknownKey         = errors.New("pinmanifest: signing_key_id 不在内置公钥表里")
	ErrKeyRevoked         = errors.New("pinmanifest: signing_key_id 已作废")
	ErrBadSignature       = errors.New("pinmanifest: 签名校验失败")
	ErrWindow             = errors.New("pinmanifest: manifest 不在有效时间窗口内")
	ErrRollback           = errors.New("pinmanifest: manifest 版本低于已接受的最低版本")
	ErrNoVerifiedManifest = errors.New("pinmanifest: 没有任何一份通过验签的 manifest")
)

// Verified 一次成功验签的结果。
type Verified struct {
	Config *endpointconfig.Config
	// KeyID 签发这份 manifest 的 key_id（已通过表内匹配）。
	KeyID string
	// KeyFingerprint 公钥 SPKI SHA-256 的 hex；日志只打前 16 位（§1.1）。
	KeyFingerprint string
}

// Canonical 返回规范化后的 JSON（不含域分隔前缀）。
func Canonical(doc []byte) ([]byte, error) { return nil, ErrMalformed }

// SigningScope 返回真正被签名的字节：域前缀 + canonical JSON（§2）。
func SigningScope(doc []byte) ([]byte, error) { return nil, ErrMalformed }

// Sign 用 P-256 私钥对 manifest 签名，返回 DER 签名的 hex（低 S，§1.2）。
func Sign(key *ecdsa.PrivateKey, doc []byte) (string, error) { return "", ErrUnsigned }

// Verify 验签并按 §6 的顺序判定，返回已校验的配置。
func Verify(doc []byte, keys *KeySet, now time.Time) (Verified, error) {
	return Verified{}, ErrBadSignature
}
