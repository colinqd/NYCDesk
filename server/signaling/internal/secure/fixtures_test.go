package secure

import (
	"crypto/x509"
	"encoding/pem"
	"testing"

	"nycdesk/signaling/internal/secure/devcert"
)

// 本包测试共用的证书夹具。
//
// 为什么集中一份：spki_test / pin_test 都要"一张真证书"。各自写一份 PEM 解码
// 不只重复（复制门禁会点出来），更要紧的是两份夹具一旦用了不同的 SAN/曲线，
// 「同一个 pin 在两个用例里表现不同」这种假故障会浪费半天。

// mustLeaf 生成一张开发证书并返回已解析的叶子证书。
func mustLeaf(t *testing.T) *x509.Certificate {
	t.Helper()
	bundle, err := devcert.Generate([]string{"127.0.0.1", "localhost"})
	if err != nil {
		t.Fatalf("生成证书失败：%v", err)
	}
	block, _ := pem.Decode(bundle.CertPEM)
	if block == nil {
		t.Fatal("开发证书不是合法 PEM")
	}
	cert, err := x509.ParseCertificate(block.Bytes)
	if err != nil {
		t.Fatalf("解析证书失败：%v", err)
	}
	return cert
}

// mustBundle 生成一套开发证书（需要 CA/pin 时用）。
func mustBundle(t *testing.T) *devcert.Bundle {
	t.Helper()
	bundle, err := devcert.Generate([]string{"127.0.0.1", "localhost"})
	if err != nil {
		t.Fatalf("生成证书失败：%v", err)
	}
	return bundle
}
