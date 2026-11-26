package pinmanifest

import "crypto/ecdsa"

// MaxKeys 客户端内置验签公钥的上限。与 secure.MaxPins 同一思路：轮换要新老并存，
// 4 把能容纳 A→B→C 的过渡期，再多就看不清「哪些还被信任」。
const MaxKeys = 4

// Key 一把内置的验签公钥。
type Key struct {
	ID     string
	Public *ecdsa.PublicKey
}

// NewKey 校验并构造一把内置公钥。
func NewKey(id string, public *ecdsa.PublicKey) (Key, error) { return Key{}, ErrMalformed }

// Fingerprint 公钥 SPKI DER 的 SHA-256（hex）。只用于日志，不参与匹配（§1.1）。
func (k Key) Fingerprint() string { return "" }

// KeySet 内置公钥表 + 作废表（§3、§4）。
type KeySet struct {
	keys []Key
}

// NewKeySet 校验并构造公钥表。
func NewKeySet(keys []Key, revokedFrom map[string]int64) (*KeySet, error) { return nil, ErrMalformed }

// Lookup 按 key_id 精确匹配。
func (s *KeySet) Lookup(id string) (Key, bool) { return Key{}, false }

// RevokedFrom 返回该 key 的作废版本线（含义：version >= 该值即拒绝）。
func (s *KeySet) RevokedFrom(id string) (int64, bool) { return 0, false }

// Len 表内公钥把数。
func (s *KeySet) Len() int { return 0 }
