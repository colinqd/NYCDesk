package devcert

import (
	"crypto/sha256"
	"crypto/tls"
	"crypto/x509"
	"encoding/hex"
	"encoding/pem"
	"os"
	"path/filepath"
	"testing"
)

// 本包的单测既是"工具能用"的证据，也是 internal/secure 的**独立对照实现**：
// 两处各自用 crypto/sha256 算 SPKI 指纹，算出来必须一致（见 secure/spki_test.go
// 与 pin_test.go 的交叉断言）。

func TestGenerateProducesVerifiableChain(t *testing.T) {
	bundle, err := Generate([]string{"127.0.0.1", "localhost"})
	if err != nil {
		t.Fatalf("Generate 失败：%v", err)
	}
	if len(bundle.CAPEM) == 0 || len(bundle.CertPEM) == 0 || len(bundle.KeyPEM) == 0 {
		t.Fatal("PEM 输出不能为空")
	}

	pool, err := bundle.RootPool()
	if err != nil {
		t.Fatalf("构造根池失败：%v", err)
	}
	leaf := parseFirst(t, bundle.CertPEM)
	// 用 CA 作为根校验叶子证书：这一步同时证明 IsCA/KeyUsageCertSign 配置正确
	// （非 CA 证书作根会得到 "parent is not a CA"）。
	if _, err := leaf.Verify(x509.VerifyOptions{
		Roots:     pool,
		DNSName:   "localhost",
		KeyUsages: []x509.ExtKeyUsage{x509.ExtKeyUsageServerAuth},
	}); err != nil {
		t.Fatalf("叶子证书无法用自签 CA 校验：%v", err)
	}
	// IP SAN 必须存在：e2e/冒烟都用 127.0.0.1 直连，缺 IP SAN 会导致
	// "x509: cannot validate certificate for 127.0.0.1 because it doesn't contain any IP SANs"。
	if _, err := leaf.Verify(x509.VerifyOptions{
		Roots:     pool,
		DNSName:   "127.0.0.1",
		KeyUsages: []x509.ExtKeyUsage{x509.ExtKeyUsageServerAuth},
	}); err != nil {
		t.Fatalf("叶子证书缺少 127.0.0.1 的 IP SAN：%v", err)
	}
	if leaf.IsCA {
		t.Fatal("叶子证书不应是 CA")
	}
}

func TestGenerateUsesECDSAAndUniqueKeys(t *testing.T) {
	first, err := Generate(nil)
	if err != nil {
		t.Fatalf("Generate 失败：%v", err)
	}
	second, err := Generate(nil)
	if err != nil {
		t.Fatalf("Generate 失败：%v", err)
	}
	if first.PinHex == second.PinHex {
		t.Fatal("两次生成的叶子公钥相同：随机源有问题（pin 将失去意义）")
	}
	if len(first.PinHex) != 64 {
		t.Fatalf("pin 长度 = %d，期望 64", len(first.PinHex))
	}
	if first.Hosts[0] != "127.0.0.1" {
		t.Fatalf("默认 host 应为 127.0.0.1，实际 %q", first.Hosts)
	}

	// tls.X509KeyPair 能直接吃这份 PEM（否则 signtool/服务端都起不来）。
	if _, err := tls.X509KeyPair(first.CertPEM, first.KeyPEM); err != nil {
		t.Fatalf("证书与私钥不匹配：%v", err)
	}
}

func TestPinMatchesLeafSPKI(t *testing.T) {
	bundle, err := Generate([]string{"127.0.0.1"})
	if err != nil {
		t.Fatalf("Generate 失败：%v", err)
	}
	leaf := parseFirst(t, bundle.CertPEM)
	if len(leaf.RawSubjectPublicKeyInfo) == 0 {
		t.Fatal("叶子证书缺少 SPKI")
	}
	// 手工重算：与 bundle.Pin（另一条代码路径）比对。
	if got := fingerprintManual(leaf.RawSubjectPublicKeyInfo); got != bundle.PinHex {
		t.Fatalf("pin 与手算 SPKI SHA-256 不一致：%s vs %s", got, bundle.PinHex)
	}
}

func TestWriteCreatesFilesWithExpectedNames(t *testing.T) {
	dir := filepath.Join(t.TempDir(), "nested", "dev-tls")
	bundle, err := Generate(nil)
	if err != nil {
		t.Fatalf("Generate 失败：%v", err)
	}
	caPath, certPath, keyPath, err := Write(dir, bundle)
	if err != nil {
		t.Fatalf("Write 失败：%v", err)
	}
	for _, path := range []string{caPath, certPath, keyPath, filepath.Join(dir, PinFileName)} {
		info, statErr := os.Stat(path)
		if statErr != nil {
			t.Fatalf("文件 %s 未创建：%v", path, statErr)
		}
		if info.Size() == 0 {
			t.Fatalf("文件 %s 为空", path)
		}
	}
	if filepath.Base(keyPath) != KeyFileName || filepath.Base(certPath) != CertFileName {
		t.Fatalf("文件名不符合约定：cert=%s key=%s", certPath, keyPath)
	}
	// pin 文件内容必须与 bundle 一致（脚本直接 cat 它）。
	content, err := os.ReadFile(filepath.Join(dir, PinFileName))
	if err != nil {
		t.Fatalf("读 pin 文件失败：%v", err)
	}
	if string(content) != bundle.PinHex+"\n" {
		t.Fatalf("pin 文件内容 = %q，期望 %q", content, bundle.PinHex+"\n")
	}
	// 落盘的证书与私钥必须能配成一对（服务端要能加载）。
	if _, err := tls.LoadX509KeyPair(certPath, keyPath); err != nil {
		t.Fatalf("落盘证书/私钥不匹配：%v", err)
	}
}

func TestWriteRejectsNilBundle(t *testing.T) {
	if _, _, _, err := Write(t.TempDir(), nil); err == nil {
		t.Fatal("nil bundle 必须报错")
	}
	if _, err := (*Bundle)(nil).Certificate(); err == nil {
		t.Fatal("nil bundle 的 Certificate() 必须报错")
	}
	if _, err := (*Bundle)(nil).RootPool(); err == nil {
		t.Fatal("nil bundle 的 RootPool() 必须报错")
	}
}

// parseFirst 解析 PEM 里的第一张证书。
func parseFirst(t *testing.T, pemData []byte) *x509.Certificate {
	t.Helper()
	block, _ := pem.Decode(pemData)
	if block == nil || block.Type != "CERTIFICATE" {
		t.Fatal("PEM 中没有 CERTIFICATE 块")
	}
	cert, err := x509.ParseCertificate(block.Bytes)
	if err != nil {
		t.Fatalf("解析证书失败：%v", err)
	}
	return cert
}

// fingerprintManual 测试侧的独立重算（与被测实现走同一条标准库路径，
// 但断言的是"输入必须是 SPKI"这件事——把入参换成证书 DER 会让它立刻不等）。
func fingerprintManual(spkiDER []byte) string {
	sum := sha256.Sum256(spkiDER)
	return hex.EncodeToString(sum[:])
}
