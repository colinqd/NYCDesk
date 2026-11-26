package secure

import (
	"crypto/sha256"
	"crypto/x509"
	"encoding/base64"
	"encoding/pem"
	"strings"
	"testing"

	"nycdesk/signaling/internal/secure/devcert"
)

// fixtureCert 返回同一张证书的 DER 与已解析形式（两个入口都要能算出同样的指纹）。
func fixtureCert(t *testing.T) ([]byte, *x509.Certificate) {
	t.Helper()
	cert := mustLeaf(t)
	return cert.Raw, cert
}

// TestFingerprintMatchesIndependentSHA256 用**手算**的 SHA-256 交叉验证实现。
//
// 为什么值得写：pin 的错误实现（例如对整张证书 DER 做 hash）在功能测试里
// 完全看不出来——它能算出一个能对上的值，只是"对上的是另一件东西"。
// 这里把「对 SPKI 做 hash」这条定义钉死在测试里：任何把入参改成证书 DER、
// 或改成裸公钥位串的改动，都会让本用例立刻红。
func TestFingerprintMatchesIndependentSHA256(t *testing.T) {
	der, cert := fixtureCert(t)

	got, err := FingerprintSPKI(der)
	if err != nil {
		t.Fatalf("FingerprintSPKI 失败：%v", err)
	}
	want := sha256.Sum256(cert.RawSubjectPublicKeyInfo)
	if got != want {
		t.Fatalf("指纹与 SHA-256(RawSubjectPublicKeyInfo) 不一致")
	}
	if got == sha256.Sum256(cert.Raw) {
		t.Fatal("指纹等于 SHA-256(整张证书)：pin 的对象必须是公钥，不能是证书")
	}
	if certFingerprint, certErr := FingerprintCertificate(cert); certErr != nil || certFingerprint != got {
		t.Fatalf("FingerprintCertificate 与 FingerprintSPKI 结果不一致：%v", certErr)
	}
}

// TestFingerprintAgreesWithDevcertPin 交叉核对两条独立实现（本包 vs devcert 包）。
//
// 两个包各自算一次 SPKI SHA-256（devcert 刻意不 import secure，见其包注释），
// 结果必须逐字节相同；否则"证书生成工具打印的 pin"与"客户端实际校验的 pin"
// 会永远对不上，而现象是"pin 明明抄对了却连不上"。
func TestFingerprintAgreesWithDevcertPin(t *testing.T) {
	bundle, err := devcert.Generate([]string{"127.0.0.1"})
	if err != nil {
		t.Fatalf("生成证书失败：%v", err)
	}
	// pin 的对象是签发 CA（D-053），所以两侧比的都必须是 ca.pem 那张证书。
	block, _ := pem.Decode(bundle.CAPEM)
	if block == nil {
		t.Fatal("开发 CA 不是合法 PEM")
	}
	fingerprint, err := FingerprintSPKI(block.Bytes)
	if err != nil {
		t.Fatalf("FingerprintSPKI 失败：%v", err)
	}
	if got := FingerprintHex(fingerprint); got != bundle.PinHex {
		t.Fatalf("secure 与 devcert 的 pin 不一致：%s vs %s", got, bundle.PinHex)
	}
	leafBlock, _ := pem.Decode(bundle.CertPEM)
	if leafBlock == nil {
		t.Fatal("开发证书不是合法 PEM")
	}
	leafFingerprint, err := FingerprintSPKI(leafBlock.Bytes)
	if err != nil {
		t.Fatalf("FingerprintSPKI 失败：%v", err)
	}
	if got := FingerprintHex(leafFingerprint); got != bundle.LeafPinHex {
		t.Fatalf("叶子 pin 两侧不一致：%s vs %s", got, bundle.LeafPinHex)
	}
}

func TestFingerprintHexIsLowercaseAndFixedLength(t *testing.T) {
	der, _ := fixtureCert(t)
	fingerprint, err := FingerprintSPKI(der)
	if err != nil {
		t.Fatalf("FingerprintSPKI 失败：%v", err)
	}
	text := FingerprintHex(fingerprint)
	if len(text) != FingerprintHexLength {
		t.Fatalf("hex 长度 = %d，期望 %d", len(text), FingerprintHexLength)
	}
	if text != strings.ToLower(text) {
		t.Fatalf("hex 必须全小写，实际 %q", text)
	}
	if short := ShortFingerprint(fingerprint); len(short) != 8 || !strings.HasPrefix(text, short) {
		t.Fatalf("短指纹 = %q，应为长指纹的前 8 位", short)
	}
}

func TestFingerprintSPKIRejectsBadInput(t *testing.T) {
	if _, err := FingerprintSPKI(nil); err == nil {
		t.Fatal("空 DER 必须报错")
	}
	if _, err := FingerprintSPKI([]byte("not a certificate")); err == nil {
		t.Fatal("非证书 DER 必须报错（不能返回一个看起来合理的 hash）")
	}
	if _, err := FingerprintCertificate(nil); err == nil {
		t.Fatal("nil 证书必须报错")
	}
	// 结构体为空（没有 SPKI）也必须报错：这条路径在反序列化残缺证书时会出现。
	if _, err := FingerprintCertificate(&x509.Certificate{}); err == nil {
		t.Fatal("缺少 RawSubjectPublicKeyInfo 必须报错")
	}
}

func TestParseFingerprintAcceptsHexBase64AndBase64URL(t *testing.T) {
	der, _ := fixtureCert(t)
	fingerprint, err := FingerprintSPKI(der)
	if err != nil {
		t.Fatalf("FingerprintSPKI 失败：%v", err)
	}
	hexForm := FingerprintHex(fingerprint)
	stdBase64 := base64.StdEncoding.EncodeToString(fingerprint[:])
	urlBase64 := base64.URLEncoding.EncodeToString(fingerprint[:])

	cases := []struct {
		name string
		text string
	}{
		{name: "hex 小写", text: hexForm},
		{name: "hex 大写", text: strings.ToUpper(hexForm)},
		{name: "hex 带空格", text: "  " + hexForm + "\t"},
		{name: "b64 带补位", text: "b64:" + stdBase64},
		{name: "b64 去补位", text: "b64:" + strings.TrimRight(stdBase64, "=")},
		{name: "b64url", text: "b64url:" + urlBase64},
	}
	for _, tc := range cases {
		tc := tc
		t.Run(tc.name, func(t *testing.T) {
			parsed, parseErr := ParseFingerprint(tc.text)
			if parseErr != nil {
				t.Fatalf("解析 %q 失败：%v", tc.text, parseErr)
			}
			if parsed != fingerprint {
				t.Fatal("解析结果与原始指纹不一致")
			}
		})
	}
}

func TestParseFingerprintRejectsAmbiguousOrTruncatedInput(t *testing.T) {
	short := strings.Repeat("ab", 8) // 16 位 hex：长度不对
	if _, err := ParseFingerprint(short); err == nil {
		t.Fatal("长度不足的 hex 必须报错（否则会静默补零成一个固定的错误 pin）")
	}
	if _, err := ParseFingerprint(""); err == nil {
		t.Fatal("空 pin 必须报错")
	}
	if _, err := ParseFingerprint(strings.Repeat("zz", 32)); err == nil {
		t.Fatal("非 hex 字符必须报错")
	}
	if _, err := ParseFingerprint("b64:AAAA"); err == nil {
		t.Fatal("长度不足的 base64 必须报错")
	}
	if _, err := ParseFingerprint("b64:!!!!"); err == nil {
		t.Fatal("非法 base64 必须报错")
	}
}
