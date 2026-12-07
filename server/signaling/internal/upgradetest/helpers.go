// Package upgradetest 是升级清单两组测试共用的夹具：测试专用，不参与任何生产路径。
//
// 为什么单独成包：清单测试（契约/签名）与检查测试（判定/退出码）都要"生成一把钥匙、
// 造一张公钥表、给文档补上 signature"。各写一份的后果不是代码难看，而是门禁里
// 每批新测试都复制一遍开头几十行，dup 余量被逐批吃掉（2026-12-01 定的规矩）。
package upgradetest

import (
	"crypto/ecdsa"
	"encoding/json"
	"testing"

	"nycdesk/signaling/internal/pinmanifest"
	"nycdesk/signaling/internal/testkey"
)

// Key 生成一把 P-256 私钥（每次调用都是新的，测试之间不共享）。
// 实现收在 testkey：pinmanifest 与 manifesttrust 的测试同样需要它，而它们不能 import 本包
// （本包 import pinmanifest，反向引用就是 import cycle）。
func Key(t *testing.T) *ecdsa.PrivateKey {
	t.Helper()
	return testkey.Key(t)
}

// KeySet 造一张只含一把公钥的表；revokedFrom>0 时同时写一条作废线。
func KeySet(t *testing.T, id string, key *ecdsa.PrivateKey, revokedFrom int64) *pinmanifest.KeySet {
	t.Helper()
	built, err := pinmanifest.NewKey(id, &key.PublicKey)
	if err != nil {
		t.Fatalf("构造公钥失败：%v", err)
	}
	revoked := map[string]int64{}
	if revokedFrom > 0 {
		revoked[id] = revokedFrom
	}
	set, err := pinmanifest.NewKeySet([]pinmanifest.Key{built}, revoked)
	if err != nil {
		t.Fatalf("构造公钥表失败：%v", err)
	}
	return set
}

// Signed 给一份未签名的清单补上 signature 字段并返回签名后的字节。
//
// sign 由调用方传入（而不是让本包 import upgrademanifest）：契约包的测试就在
// upgrademanifest 包内，反向 import 会成环。
func Signed(t *testing.T, key *ecdsa.PrivateKey, body []byte, sign func(*ecdsa.PrivateKey, []byte) (string, error)) []byte {
	t.Helper()
	signature, err := sign(key, body)
	if err != nil {
		t.Fatalf("签名失败：%v", err)
	}
	var doc map[string]any
	if err := json.Unmarshal(body, &doc); err != nil {
		t.Fatalf("测试文档不是合法 JSON：%v", err)
	}
	doc["signature"] = signature
	encoded, err := json.Marshal(doc)
	if err != nil {
		t.Fatalf("回写签名失败：%v", err)
	}
	return encoded
}
