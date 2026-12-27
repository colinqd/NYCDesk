// 随包签发 CA 与签名 manifest 的钉值必须自洽（NYCD-431 增量 / 432 复核要求）。
//
// 与 apps/desktop_ui/test/bundled_manifest_test.dart 同口径：仓库里的部署物料互为印证，
// 谁先被换掉而另一边没跟上，必须在这里红，而不是在用户的 1809 机器上变成
// 「降级命中随包 CA 但 pin 不符」或 ChainIncomplete。
//
// 换 CA 的正确动作是两件一起做：重签 pki/manifest.json（pin 换新）+ 换
// pki/deploy/signaling-ca.pem。这个测试防的就是「只换一边」。
//
// 判据自带的反例：把证书 DER 改一个字节，必须**不再命中** pin 集合（解析失败也算
// 不命中）——如果被改过的证书也算"匹配"，这个检查就没在检查东西。

package secure

import (
	"bytes"
	"crypto/x509"
	"encoding/json"
	"encoding/pem"
	"os"
	"path/filepath"
	"testing"
)

// 仓库根的 pki/（go test 的工作目录是本包目录，上溯 4 级）。
const bundledCaPkiDir = "../../../../pki"

func TestBundledSignalingCaMatchesManifestPin(t *testing.T) {
	raw, err := os.ReadFile(filepath.Join(bundledCaPkiDir, "deploy", "signaling-ca.pem"))
	if err != nil {
		t.Fatalf("读随包签发 CA: %v", err)
	}
	block, _ := pem.Decode(raw)
	if block == nil {
		t.Fatal("signaling-ca.pem 里没有 PEM 块")
	}
	cert, err := x509.ParseCertificate(block.Bytes)
	if err != nil {
		t.Fatalf("signaling-ca.pem 解析失败: %v", err)
	}
	fingerprint, err := FingerprintSPKI(block.Bytes)
	if err != nil {
		t.Fatalf("signaling-ca.pem 解析失败: %v", err)
	}
	got := FingerprintHex(fingerprint)

	manifest, err := os.ReadFile(filepath.Join(bundledCaPkiDir, "manifest.json"))
	if err != nil {
		t.Fatalf("读 pki/manifest.json: %v", err)
	}
	var doc struct {
		Endpoints []struct {
			Pins []string `json:"pins"`
		} `json:"endpoints"`
	}
	if err := json.Unmarshal(manifest, &doc); err != nil {
		t.Fatalf("pki/manifest.json 不是合法 JSON: %v", err)
	}
	pins := make([]string, 0, 4)
	for _, endpoint := range doc.Endpoints {
		pins = append(pins, endpoint.Pins...)
	}
	if len(pins) == 0 {
		t.Fatal("pki/manifest.json 里没有任何 pin")
	}

	matched := false
	for _, pin := range pins {
		if got == pin {
			matched = true
			break
		}
	}
	if !matched {
		t.Fatalf("随包签发 CA 的 SPKI(%s) 不在 pki/manifest.json 的 pin 集合 %v 里：换 CA 时两件必须一起换", got, pins)
	}

	// 反例：改**SPKI 范围内**的一个字节（pin 只盖 SPKI——改签名区的字节指纹不变，
	// 那不是"另一把钥匙"）。改后必须不命中：要么解析被拒，要么指纹不同。
	tampered := append([]byte(nil), block.Bytes...)
	spkiAt := bytes.Index(tampered, cert.RawSubjectPublicKeyInfo)
	if spkiAt < 0 {
		t.Fatal("证书 DER 里找不到 SPKI 段，反例构造失败")
	}
	tampered[spkiAt+len(cert.RawSubjectPublicKeyInfo)/2] ^= 0x01
	tamperedFingerprint, tamperedErr := FingerprintSPKI(tampered)
	if tamperedErr == nil {
		tamperedHex := FingerprintHex(tamperedFingerprint)
		if tamperedHex == got {
			t.Fatal("反例指纹与原值相同：FingerprintSPKI 没有在区分输入，检查失效")
		}
		for _, pin := range pins {
			if tamperedHex == pin {
				t.Fatalf("被篡改的证书指纹(%s)意外命中 pin 集合，判据失效", tamperedHex)
			}
		}
	}
}
