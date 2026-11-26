package pinmanifest

import (
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"strconv"
	"strings"
	"testing"
)

func p384Signer(t *testing.T) *ecdsa.PrivateKey {
	t.Helper()
	key, err := ecdsa.GenerateKey(elliptic.P384(), rand.Reader)
	if err != nil {
		t.Fatalf("生成 P-384 密钥失败：%v", err)
	}
	return key
}

func TestKeySetRejectsDuplicateID(t *testing.T) {
	signer := newTestSigner(t)
	key := newTestKey(t, keyIDNew, signer)
	if _, err := NewKeySet([]Key{key, key}, nil); err == nil {
		t.Fatalf("重复 key_id 应被拒绝")
	}
}

func TestKeySetLimitsToFourKeys(t *testing.T) {
	keys := make([]Key, 0, MaxKeys+1)
	for index := 0; index <= MaxKeys; index++ {
		keys = append(keys, newTestKey(t, keyIDNew+"-"+strconv.Itoa(index), newTestSigner(t)))
	}
	if _, err := NewKeySet(keys, nil); err == nil {
		t.Fatalf("%d 把公钥应被拒绝（上限 %d）", len(keys), MaxKeys)
	}
	if _, err := NewKeySet(keys[:MaxKeys], nil); err != nil {
		t.Fatalf("%d 把公钥应被接受：%v", MaxKeys, err)
	}
}

func TestKeySetRejectsBadID(t *testing.T) {
	signer := newTestSigner(t)
	publicKey := &signer.PublicKey
	for _, id := range []string{"", "NYCD-2026A", "-leading", "has space", strings.Repeat("a", 65), "emoji-😀"} {
		if _, err := NewKey(id, publicKey); err == nil {
			t.Fatalf("key_id %q 应被拒绝", id)
		}
	}
	for _, id := range []string{"a", "nycd-manifest-2026a", "k_1.2-3"} {
		if _, err := NewKey(id, publicKey); err != nil {
			t.Fatalf("key_id %q 应被接受：%v", id, err)
		}
	}
}

func TestKeySetRejectsNonP256(t *testing.T) {
	signer := p384Signer(t)
	if _, err := NewKey(keyIDNew, &signer.PublicKey); err == nil {
		t.Fatalf("P-384 公钥应被拒绝：契约只认 P-256")
	}
	if _, err := NewKey(keyIDNew, nil); err == nil {
		t.Fatalf("nil 公钥应被拒绝")
	}
}

func TestKeySetRejectsBadRevocationVersion(t *testing.T) {
	signer := newTestSigner(t)
	key := newTestKey(t, keyIDNew, signer)
	for _, version := range []int64{0, -1} {
		if _, err := NewKeySet([]Key{key}, map[string]int64{keyIDNew: version}); err == nil {
			t.Fatalf("作废版本 %d 应被拒绝", version)
		}
	}
	if _, err := NewKeySet([]Key{key}, map[string]int64{"not-a-key": 5}); err != nil {
		t.Fatalf("作废表指向表外 key 应被容忍（那是「先删公钥、留着作废线」的形态）：%v", err)
	}
}

func TestKeySetLookupIsExact(t *testing.T) {
	signer := newTestSigner(t)
	cluster := newTestKeySet(t, map[string]int64{keyIDOld: 20261201}, newTestKey(t, keyIDNew, signer))

	if cluster.Len() != 1 {
		t.Fatalf("Len = %d", cluster.Len())
	}
	if _, ok := cluster.Lookup(keyIDNew); !ok {
		t.Fatalf("精确 id 应命中")
	}
	for _, id := range []string{"NYCD-MANIFEST-2026A", keyIDNew + " ", "", keyIDOld} {
		if _, ok := cluster.Lookup(id); ok {
			t.Fatalf("id %q 不该命中（只做精确匹配，不做模糊/宽松匹配）", id)
		}
	}
	if version, ok := cluster.RevokedFrom(keyIDOld); !ok || version != 20261201 {
		t.Fatalf("RevokedFrom(%q) = %d, %v", keyIDOld, version, ok)
	}
	if _, ok := cluster.RevokedFrom(keyIDNew); ok {
		t.Fatalf("没有作废记录的 key 不该报作废")
	}
}
