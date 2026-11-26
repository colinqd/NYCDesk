package manifesttrust

import (
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/tls"
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/pem"
	"errors"
	"math/big"
	"net"
	"path/filepath"
	"testing"
	"time"

	"nycdesk/signaling/internal/pinmanifest"
	"nycdesk/signaling/internal/secure"
)

// TestManifestPinsDriveRealHandshake 是 Go 端「manifest → 握手」的端到端证据：
//
//	签名 manifest（pins = 中间 CA 的 SPKI）→ Resolve → secure.NewClientConfig
//	→ 与出示「叶子 + 中间 CA」的服务端跑一次完整 TLS 1.3 握手。
//
// PKI 形状与 tools/pki 一致（离线根 → 中间 CA → 叶子），钉的对象是**中间 CA**（D-053）。
// 另一条用例把 manifest 里的 pin 换成别的值，证明握手确实被它拦住——
// 否则「连上了」这件事可能只是"服务端证书恰好被系统根信任"的假绿。
func TestManifestPinsDriveRealHandshake(t *testing.T) {
	pki := newTestPKI(t)
	keys, key := newTestKeySet(t, "nycd-e2e", nil)
	manifest := signManifestForHost(t, key, "nycd-e2e", pki.IntermediatePin, pki.LeafHost)
	path := writeTemp(t, "endpoint.json", manifest)

	result, err := Resolve(time.Now(), Options{
		ManifestPath: path,
		StorePath:    filepath.Join(t.TempDir(), LastGoodFileName),
		Keys:         keys,
	})
	if err != nil {
		t.Fatalf("签名 manifest 必须可用：%v", err)
	}
	t.Logf("key_id=%s pin_source=%s pins=%d", result.KeyID, result.Source,
		len(result.Config.Endpoints[0].Pins))

	if err := handshakeWithManifest(t, pki, result.Config.Endpoints[0].Pins); err != nil {
		t.Fatalf("manifest 的 pin 必须能通过握手，实际 %v", err)
	}

	// 反向：manifest 里给错 pin（另一张 CA），握手必须失败且分类为 pin 不符。
	other := newTestPKI(t)
	if err := handshakeWithManifest(t, pki, []string{other.IntermediatePin}); err == nil {
		t.Fatal("manifest 里 pin 不对时必须握手失败")
	} else if !errors.Is(err, secure.ErrPinMismatch) {
		t.Fatalf("失败原因应是 pin 不符，实际 %v", err)
	}
}

// handshakeWithManifest 用 manifest 给的那一组 pin 做一次真实握手（内存管道，TLS 1.3）。
func handshakeWithManifest(t *testing.T, pki *testPKI, pins []string) error {
	t.Helper()
	pinSet, err := secure.NewPinSet(parseFingerprints(t, pins)...)
	if err != nil {
		t.Fatalf("构造 PinSet 失败：%v", err)
	}
	clientConfig, err := secure.NewClientConfig(secure.ClientConfig{
		Pins:       pinSet,
		RootCAPEM:  pki.RootPEM,
		ServerName: pki.LeafHost,
	})
	if err != nil {
		t.Fatalf("构造客户端配置失败：%v", err)
	}
	serverConfig := &tls.Config{
		MinVersion:   tls.VersionTLS13,
		Certificates: []tls.Certificate{pki.ServerCertificate(t)},
	}
	return handshakeOverPipe(serverConfig, clientConfig)
}

func parseFingerprints(t *testing.T, pins []string) []secure.Fingerprint {
	t.Helper()
	out := make([]secure.Fingerprint, 0, len(pins))
	for _, pin := range pins {
		fingerprint, err := secure.ParseFingerprint(pin)
		if err != nil {
			t.Fatalf("pin %s 非法：%v", pin, err)
		}
		out = append(out, fingerprint)
	}
	return out
}

// handshakeOverPipe 与 secure 包里的同名助手同一形态：握手与"端口"无关，
// 用内存管道跑完就没有端口占用/CI 抖动这两类假失败。
func handshakeOverPipe(serverConfig, clientConfig *tls.Config) error {
	clientSide, serverSide := net.Pipe()
	serverDone := make(chan error, 1)
	go func() {
		// 不在 goroutine 里 Close：tls.Conn.Close 会为 close_notify 做一次写，
		// 在对端已关掉的管道上这一步会一直等到超时，把一次 1ms 的握手拖成 5s。
		serverDone <- tls.Server(serverSide, serverConfig).Handshake()
	}()
	clientConn := tls.Client(clientSide, clientConfig)
	handshakeErr := clientConn.Handshake()
	// 直接关底层管道而不是 clientConn.Close()：TLS 的优雅关闭会为 close_notify 等满 5s，
	// 一次 1ms 的握手会因此变成 5s 的用例。
	_ = clientSide.Close()
	_ = serverSide.Close()
	select {
	case <-serverDone:
	case <-time.After(5 * time.Second):
		return errors.New("服务端握手 goroutine 未在 5s 内结束（可能死锁）")
	}
	return handshakeErr
}

// testPKI 生产形状的三层 PKI：根 → 中间 CA → 叶子（与 tools/pki 的脚本同形）。
// 私钥只在本进程内存里生成，不落盘、不入库。
type testPKI struct {
	RootPEM         []byte
	IntermediatePin string
	LeafHost        string

	rootCert   *x509.Certificate
	rootKey    *ecdsa.PrivateKey
	interCert  *x509.Certificate
	interKey   *ecdsa.PrivateKey
	leaf       *x509.Certificate
	leafKey    *ecdsa.PrivateKey
	leafHostNA string
}

func newTestPKI(t *testing.T) *testPKI {
	t.Helper()
	now := time.Now()
	rootKey, rootCert := newCA(t, "NYCDesk Test Root", nil, nil, now, 24*time.Hour)
	interKey, interCert := newCA(t, "NYCDesk Test Intermediate", rootCert, rootKey, now, 12*time.Hour)
	leafKey := newKey(t)
	leafCert := newLeaf(t, interCert, interKey, leafKey, now)
	pin := spkiPinHex(t, interCert)
	return &testPKI{
		RootPEM:         pem.EncodeToMemory(&pem.Block{Type: "CERTIFICATE", Bytes: rootCert.Raw}),
		IntermediatePin: pin,
		LeafHost:        "127.0.0.1",
		rootCert:        rootCert,
		rootKey:         rootKey,
		interCert:       interCert,
		interKey:        interKey,
		leaf:            leafCert,
		leafKey:         leafKey,
	}
}

// ServerCertificate 服务端出示「叶子 + 中间 CA」——钉中间 CA 要求服务端发链。只发叶子会
// 得到 TLS_CHAIN_INCOMPLETE，那是另一条失败形态。
func (p *testPKI) ServerCertificate(t *testing.T) tls.Certificate {
	t.Helper()
	return tls.Certificate{Certificate: [][]byte{p.leaf.Raw, p.interCert.Raw}, PrivateKey: p.leafKey}
}

func newKey(t *testing.T) *ecdsa.PrivateKey {
	t.Helper()
	key, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatalf("生成密钥失败：%v", err)
	}
	return key
}

func newCA(t *testing.T, name string, parent *x509.Certificate, parentKey *ecdsa.PrivateKey,
	now time.Time, ttl time.Duration) (*ecdsa.PrivateKey, *x509.Certificate) {
	t.Helper()
	key := newKey(t)
	serial, err := rand.Int(rand.Reader, new(big.Int).Lsh(big.NewInt(1), 120))
	if err != nil {
		t.Fatalf("生成序列号失败：%v", err)
	}
	template := &x509.Certificate{
		SerialNumber:          serial,
		Subject:               pkix.Name{CommonName: name},
		NotBefore:             now.Add(-time.Hour),
		NotAfter:              now.Add(ttl),
		IsCA:                  true,
		BasicConstraintsValid: true,
		KeyUsage:              x509.KeyUsageCertSign | x509.KeyUsageCRLSign,
	}
	if parent == nil {
		template.MaxPathLen = 1
	}
	signerCert, signerKey := template, key
	if parent != nil {
		signerCert, signerKey = parent, parentKey
	}
	der, err := x509.CreateCertificate(rand.Reader, template, signerCert, &key.PublicKey, signerKey)
	if err != nil {
		t.Fatalf("签发 CA 失败：%v", err)
	}
	cert, err := x509.ParseCertificate(der)
	if err != nil {
		t.Fatalf("解析 CA 失败：%v", err)
	}
	return key, cert
}

func newLeaf(t *testing.T, ca *x509.Certificate, caKey *ecdsa.PrivateKey, key *ecdsa.PrivateKey,
	now time.Time) *x509.Certificate {
	t.Helper()
	serial, err := rand.Int(rand.Reader, new(big.Int).Lsh(big.NewInt(1), 120))
	if err != nil {
		t.Fatalf("生成序列号失败：%v", err)
	}
	template := &x509.Certificate{
		SerialNumber: serial,
		Subject:      pkix.Name{CommonName: "signal.test.local"},
		NotBefore:    now.Add(-time.Hour),
		NotAfter:     now.Add(90 * 24 * time.Hour),
		KeyUsage:     x509.KeyUsageDigitalSignature,
		ExtKeyUsage:  []x509.ExtKeyUsage{x509.ExtKeyUsageServerAuth},
		IPAddresses:  []net.IP{net.ParseIP("127.0.0.1")},
		DNSNames:     []string{"localhost", "signal.test.local"},
	}
	der, err := x509.CreateCertificate(rand.Reader, template, ca, &key.PublicKey, caKey)
	if err != nil {
		t.Fatalf("签发叶子失败：%v", err)
	}
	cert, err := x509.ParseCertificate(der)
	if err != nil {
		t.Fatalf("解析叶子失败：%v", err)
	}
	return cert
}

func spkiPinHex(t *testing.T, cert *x509.Certificate) string {
	t.Helper()
	return secure.FingerprintHex(secure.FingerprintRawSPKI(cert.RawSubjectPublicKeyInfo))
}

// signManifestForHost 构造一份 host 指向测试服务端的签名 manifest。
func signManifestForHost(t *testing.T, key *ecdsa.PrivateKey, keyID, pin, host string) []byte {
	t.Helper()
	doc := `{"schema":1,"version":20261201,"endpoints":[{"host":"` + host +
		`","port":3000,"pins":["` + pin + `"]}],` +
		`"valid_until":"2099-01-01T00:00:00Z","signing_key_id":"` + keyID + `"}`
	signature, err := pinmanifest.Sign(key, []byte(doc))
	if err != nil {
		t.Fatalf("签名失败：%v", err)
	}
	return []byte(`{"schema":1,"version":20261201,"endpoints":[{"host":"` + host +
		`","port":3000,"pins":["` + pin + `"]}],` +
		`"valid_until":"2099-01-01T00:00:00Z","signature":"` + signature + `","signing_key_id":"` + keyID + `"}`)
}
