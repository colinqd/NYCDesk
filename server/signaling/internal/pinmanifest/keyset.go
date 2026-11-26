package pinmanifest

import (
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/sha256"
	"crypto/x509"
	"encoding/hex"
	"fmt"
	"regexp"
)

// MaxKeys 客户端内置验签公钥的上限。与 secure.MaxPins 同一思路：轮换要新老并存，
// 4 把能容纳 A→B→C 的过渡期，再多就看不清「哪些还被信任」。
const MaxKeys = 4

// keyIDPattern key_id 的形式（契约 §1.1）：小写 ASCII，便于日志与 runbook 直接引用。
var keyIDPattern = regexp.MustCompile(`^[a-z0-9][a-z0-9._-]{0,63}$`)

// Key 一把内置的验签公钥。
type Key struct {
	ID     string
	Public *ecdsa.PublicKey
}

// NewKey 校验并构造一把内置公钥。
func NewKey(id string, public *ecdsa.PublicKey) (Key, error) {
	if !keyIDPattern.MatchString(id) {
		return Key{}, fmt.Errorf("%w: key_id %q 不合法（只允许小写 ASCII：a-z 0-9 . _ -，1..64 字符）", ErrMalformed, id)
	}
	if public == nil {
		return Key{}, fmt.Errorf("%w: key_id %s 没有公钥", ErrMalformed, id)
	}
	if public.Curve != elliptic.P256() {
		// 曲线在契约里写死：允许第二种曲线等于允许两套参数、两套测试、两套编码规则。
		return Key{}, fmt.Errorf("%w: key_id %s 的曲线不是 P-256", ErrMalformed, id)
	}
	return Key{ID: id, Public: public}, nil
}

// Fingerprint 公钥 SPKI DER 的 SHA-256（hex）。只用于日志，**不参与匹配**（契约 §1.1）：
// 匹配靠运维指定的 ID，指纹只回答「日志里这把到底是哪把钥匙」。
func (k Key) Fingerprint() string {
	der, err := x509.MarshalPKIXPublicKey(k.Public)
	if err != nil {
		// P-256 公钥一定能编码；走到这里说明 Key 是绕过 NewKey 构造的，按空指纹处理，
		// 不让日志路径把一个已通过验签的会话打断。
		return ""
	}
	digest := sha256.Sum256(der)
	return hex.EncodeToString(digest[:])
}

// LogFingerprint 日志里能打的内容：指纹前 8 字节（16 hex）。
func (k Key) LogFingerprint() string {
	fingerprint := k.Fingerprint()
	if len(fingerprint) > 16 {
		return fingerprint[:16]
	}
	return fingerprint
}

// KeySet 内置公钥表 + 作废表（契约 §3、§4）。
type KeySet struct {
	keys        []Key
	revokedFrom map[string]int64
}

// NewKeySet 校验并构造公钥表。
//
// revokedFrom 的语义是「该 key 在 version >= 该值时作废」；允许指向表外的 key
// （运维先删公钥、留着作废线是合法形态），也允许版本号大于任何已发布版本（提前埋线）。
func NewKeySet(keys []Key, revokedFrom map[string]int64) (*KeySet, error) {
	if len(keys) > MaxKeys {
		return nil, fmt.Errorf("%w: 内置公钥最多 %d 把，实际 %d 把", ErrMalformed, MaxKeys, len(keys))
	}
	set := &KeySet{
		keys:        append([]Key(nil), keys...),
		revokedFrom: make(map[string]int64, len(revokedFrom)),
	}
	seen := make(map[string]struct{}, len(keys))
	for _, key := range keys {
		validated, err := NewKey(key.ID, key.Public)
		if err != nil {
			return nil, err
		}
		if _, duplicate := seen[validated.ID]; duplicate {
			return nil, fmt.Errorf("%w: key_id %q 重复（重复的表项让「到底是哪把钥匙」说不清）", ErrMalformed, validated.ID)
		}
		seen[validated.ID] = struct{}{}
	}
	for id, version := range revokedFrom {
		if version < 1 {
			return nil, fmt.Errorf("%w: 作废表 %s 的版本 %d 必须 >= 1", ErrMalformed, id, version)
		}
		set.revokedFrom[id] = version
	}
	return set, nil
}

// Lookup 按 key_id 精确匹配（不做大小写折叠、不做前缀匹配：宽松匹配是伪造的入口）。
func (s *KeySet) Lookup(id string) (Key, bool) {
	for _, key := range s.keys {
		if key.ID == id {
			return key, true
		}
	}
	return Key{}, false
}

// RevokedFrom 返回该 key 的作废版本线（含义：version >= 该值即拒绝）。
func (s *KeySet) RevokedFrom(id string) (int64, bool) {
	if s == nil {
		return 0, false
	}
	version, ok := s.revokedFrom[id]
	return version, ok
}

// Len 表内公钥把数。
func (s *KeySet) Len() int {
	if s == nil {
		return 0
	}
	return len(s.keys)
}
