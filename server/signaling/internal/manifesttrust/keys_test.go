// 生产内置公钥表与仓库 pki/ 产物必须自洽。
//
// 为什么需要这条：`productionKeys()` 一旦与 `pki/manifest-pub.pem` 分叉，
// 客户端会「验签永远失败」，而界面只会说"没有可信身份"——症状像网络问题，
// 根因却是一个 hex 字节。这条用例把「表里的公钥能验签仓库里那份 manifest」钉死。
package manifesttrust

import (
	"bytes"
	"errors"
	"os"
	"path/filepath"
	"testing"
	"time"

	"nycdesk/signaling/internal/pinmanifest"
)

func TestBuiltinKeysVerifyPublishedManifest(t *testing.T) {
	keys, err := BuiltinKeys()
	if err != nil {
		t.Fatalf("BuiltinKeys(): %v", err)
	}
	if keys.Len() != 1 {
		t.Fatalf("内置公钥应恰好一把（多一把就多一条信任路径），实际 %d", keys.Len())
	}
	if _, ok := keys.Lookup("nycd-prod-2026b"); !ok {
		t.Fatalf("内置表里没有 nycd-prod-2026b")
	}
	if _, ok := keys.Lookup("nycd-prod-2026a"); ok {
		t.Fatalf("nycd-prod-2026a 的私钥已丢失、不能再签，不应留在表里")
	}

	docPath := filepath.Join("..", "..", "..", "..", "pki", "manifest.json")
	doc, err := os.ReadFile(docPath)
	if err != nil {
		t.Fatalf("读取 %s：%v", docPath, err)
	}
	now := time.Date(2026, 12, 19, 0, 0, 0, 0, time.UTC)
	verified, err := pinmanifest.Verify(doc, keys, now)
	if err != nil {
		t.Fatalf("pki/manifest.json 验签失败（内置公钥与产物分叉）：%v", err)
	}
	if verified.KeyID != "nycd-prod-2026b" {
		t.Fatalf("manifest 的 signing_key_id=%q，期望 nycd-prod-2026b", verified.KeyID)
	}
	if verified.Config.Version != 20261219 {
		t.Fatalf("manifest version=%d，期望 20261219", verified.Config.Version)
	}
	if got := verified.Config.Endpoints[0].Host; got != "100.27.204.28" {
		t.Fatalf("manifest host=%q", got)
	}

	// 反例：改一个签名字节必须被判成「签名不对」，而不是"结构坏了"或"通过"。
	tampered := bytes.Replace(doc, []byte(*verified.Config.Signature), []byte(flipLastHex(*verified.Config.Signature)), 1)
	if _, err := pinmanifest.Verify(tampered, keys, now); !errors.Is(err, pinmanifest.ErrBadSignature) {
		t.Fatalf("篡改签名后应报 ErrBadSignature，实际 %v", err)
	}
}

func flipLastHex(text string) string {
	if text[len(text)-1] == '0' {
		return text[:len(text)-1] + "1"
	}
	return text[:len(text)-1] + "0"
}
