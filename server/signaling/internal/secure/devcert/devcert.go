// Package devcert 生成**开发/测试专用**的自签证书链（CA + 服务端叶子证书）。
//
// 为什么需要它（而不是让脚本调 openssl）：
//   - 本机 CI 与冒烟脚本要能在任意平台一键出证书，openssl 的可用性与参数差异
//     （LibreSSL vs OpenSSL 3、-addext 支持与否）会让脚本在不同机器上行为不同；
//   - pin 的算法必须与 internal/secure 完全一致（SPKI SHA-256），
//     由一份 Go 代码算出来，测试才能拿 secure.FingerprintSPKI 做**交叉核对**。
//
// ⚠ 安全边界（必须与 README / 报告一起读）：
//   - 私钥只写到本地 `build/` 或 `reports/evidence/`（已 gitignore），**不得入库**；
//   - 本包生成的 CA 是自签的、有效期长、无 OCSP/AIA，只能用于开发与自动化测试；
//   - 生产证书由运维的 PKI 签发，本包不参与。
//
// 依赖纪律：本包**不 import internal/secure**。若 import，secure 的测试就会
// 通过 devcert 反向依赖 secure，形成测试期的 import cycle（Go 不允许）。
// 这里用 3 行 crypto/sha256 自算 SPKI 指纹，反而让 devcert 成为 secure 的
// 独立对照实现——两个包算出同一个 pin，才算真的验证了 pin 的定义。
package devcert

import (
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/sha256"
	"crypto/tls"
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/hex"
	"encoding/pem"
	"errors"
	"fmt"
	"math/big"
	"net"
	"os"
	"path/filepath"
	"time"
)

// 文件名约定（脚本按这三个名字取文件，不要各脚本自己拼）。
const (
	CAFileName     = "ca.pem"
	CertFileName   = "server.pem"
	KeyFileName    = "server.key"
	PinFileName    = "server.pin"
	keyPerm        = 0o600
	filePerm       = 0o644
	caValidity     = 10 * 365 * 24 * time.Hour
	leafValidity   = 825 * 24 * time.Hour // 与主流浏览器对叶子证书的最长有效期上限一致
	clockSkewSlack = time.Hour            // NotBefore 往前留一小时，避免测试机时钟微偏
)

// Bundle 一套开发证书：CA（作为根）+ 服务端叶子证书 + 与之对应的 pin。
type Bundle struct {
	CAPEM []byte
	// CertPEM 叶子 + CA 的 PEM 链（顺序即服务端要发送的顺序）。
	// 只写叶子会让「钉中间 CA」的客户端报 ErrChainIncomplete —— 这正是需要的失败，
	// 所以这里必须带链：开发/自动化链路的形态要和生产一致，否则测不到真问题。
	CertPEM []byte
	KeyPEM  []byte
	// Pin **签发 CA** 的 SPKI SHA-256 —— 客户端该钉的值（D-053）。
	Pin [32]byte
	// PinHex 小写 64 位 hex（`--tls-pin` 直接用这个值）。
	PinHex string
	// LeafPin 叶子证书自己的 SPKI SHA-256。
	// 只给兼容性测试用：它代表「切换前那一版客户端钉的值」，
	// 用来证明旧客户端连新服务端仍然能通（叶子还在链首）。
	LeafPin [32]byte
	// LeafPinHex 叶子 pin 的十六进制（旧客户端口径）。
	LeafPinHex string
	// Hosts 证书覆盖的 SAN 列表（IP 或 DNS）。
	Hosts []string
}

// Generate 生成一套自签证书。hosts 支持 IP 与 DNS 名混排（例如 127.0.0.1, localhost）。
//
// 曲线固定 ECDSA P-256：握手快、密钥短、Go 标准库原生支持，
// 且不需要 RSA 那种 2048 位以上的随机素数量级开销（测试里会反复生成）。
func Generate(hosts []string) (*Bundle, error) {
	if len(hosts) == 0 {
		hosts = []string{"127.0.0.1", "localhost"}
	}
	now := time.Now()
	caCert, caKey, caDER, err := newCA(now)
	if err != nil {
		return nil, err
	}
	leafCert, leafKey, leafDER, err := newLeaf(now, caCert, caKey, hosts)
	if err != nil {
		return nil, err
	}
	caPEM := pem.EncodeToMemory(&pem.Block{Type: "CERTIFICATE", Bytes: caDER})
	leafPEM := pem.EncodeToMemory(&pem.Block{Type: "CERTIFICATE", Bytes: leafDER})
	chainPEM := make([]byte, 0, len(leafPEM)+len(caPEM))
	chainPEM = append(chainPEM, leafPEM...)
	chainPEM = append(chainPEM, caPEM...)
	bundle := &Bundle{
		CAPEM:   caPEM,
		CertPEM: chainPEM,
		KeyPEM:  encodeECKey(leafKey),
		Hosts:   append([]string(nil), hosts...),
	}
	// pin 的对象是**签发 CA**（D-053）：叶子每 90 天换新私钥，钉叶子等于每次续期
	// 都要给每台客户端推配置；钉 CA 之后续期对客户端零动作。
	issuerDigest := sha256.Sum256(caCert.RawSubjectPublicKeyInfo)
	bundle.Pin = issuerDigest
	bundle.PinHex = hex.EncodeToString(issuerDigest[:])
	// 叶子 pin 只在兼容性测试里用（代表"切换前那一版客户端"）。
	leafDigest := sha256.Sum256(leafCert.RawSubjectPublicKeyInfo)
	bundle.LeafPin = leafDigest
	bundle.LeafPinHex = hex.EncodeToString(leafDigest[:])
	return bundle, nil
}

// newCA 生成自签 CA。
//
// 为什么 CA 必须带 IsCA=true / KeyUsageCertSign：Go 的 x509 校验在把一张证书当作
// 根时会走 CheckSignatureFrom，非 CA 的证书作根会直接失败。开发证书链必须显式声明，
// 否则「自签 + 正确 pin」这一条验收会变成「x509: invalid signature: parent is not a CA」。
func newCA(now time.Time) (*x509.Certificate, *ecdsa.PrivateKey, []byte, error) {
	key, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		return nil, nil, nil, fmt.Errorf("devcert: 生成 CA 私钥失败：%w", err)
	}
	serial, err := randomSerial()
	if err != nil {
		return nil, nil, nil, err
	}
	template := &x509.Certificate{
		SerialNumber:          serial,
		Subject:               pkix.Name{CommonName: "NYCDesk Dev CA", Organization: []string{"NYCDesk Dev"}},
		NotBefore:             now.Add(-clockSkewSlack),
		NotAfter:              now.Add(caValidity),
		KeyUsage:              x509.KeyUsageCertSign | x509.KeyUsageCRLSign | x509.KeyUsageDigitalSignature,
		BasicConstraintsValid: true,
		IsCA:                  true,
		MaxPathLenZero:        true,
	}
	der, err := x509.CreateCertificate(rand.Reader, template, template, &key.PublicKey, key)
	if err != nil {
		return nil, nil, nil, fmt.Errorf("devcert: 自签 CA 失败：%w", err)
	}
	cert, err := x509.ParseCertificate(der)
	if err != nil {
		return nil, nil, nil, fmt.Errorf("devcert: 回读 CA 失败：%w", err)
	}
	return cert, key, der, nil
}

// newLeaf 生成由 CA 签名的服务端证书（SAN 覆盖 hosts）。
func newLeaf(now time.Time, caCert *x509.Certificate, caKey *ecdsa.PrivateKey, hosts []string) (*x509.Certificate, *ecdsa.PrivateKey, []byte, error) {
	key, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		return nil, nil, nil, fmt.Errorf("devcert: 生成叶子私钥失败：%w", err)
	}
	serial, err := randomSerial()
	if err != nil {
		return nil, nil, nil, err
	}
	template := &x509.Certificate{
		SerialNumber:          serial,
		Subject:               pkix.Name{CommonName: firstHost(hosts), Organization: []string{"NYCDesk Dev"}},
		NotBefore:             now.Add(-clockSkewSlack),
		NotAfter:              now.Add(leafValidity),
		KeyUsage:              x509.KeyUsageDigitalSignature | x509.KeyUsageKeyEncipherment,
		ExtKeyUsage:           []x509.ExtKeyUsage{x509.ExtKeyUsageServerAuth},
		BasicConstraintsValid: true,
		IsCA:                  false,
	}
	for _, host := range hosts {
		if ip := net.ParseIP(host); ip != nil {
			template.IPAddresses = append(template.IPAddresses, ip)
			continue
		}
		template.DNSNames = append(template.DNSNames, host)
	}
	der, err := x509.CreateCertificate(rand.Reader, template, caCert, &key.PublicKey, caKey)
	if err != nil {
		return nil, nil, nil, fmt.Errorf("devcert: 签发叶子证书失败：%w", err)
	}
	cert, err := x509.ParseCertificate(der)
	if err != nil {
		return nil, nil, nil, fmt.Errorf("devcert: 回读叶子证书失败：%w", err)
	}
	return cert, key, der, nil
}

// firstHost 取第一个 host 作为 CN（现代校验只看 SAN，CN 仅供人读）。
func firstHost(hosts []string) string {
	if len(hosts) == 0 {
		return "127.0.0.1"
	}
	return hosts[0]
}

// randomSerial 128 位随机序列号（RFC 5280 要求正数且唯一）。
func randomSerial() (*big.Int, error) {
	limit := new(big.Int).Lsh(big.NewInt(1), 128)
	serial, err := rand.Int(rand.Reader, limit)
	if err != nil {
		return nil, fmt.Errorf("devcert: 生成序列号失败：%w", err)
	}
	return serial, nil
}

// encodeECKey 把 ECDSA 私钥编成 PKCS#8 PEM（`tls.LoadX509KeyPair` 直接可读）。
func encodeECKey(key *ecdsa.PrivateKey) []byte {
	der, err := x509.MarshalPKCS8PrivateKey(key)
	if err != nil {
		// P-256 私钥不可能序列化失败；走到这里说明标准库契约变了。
		return nil
	}
	return pem.EncodeToMemory(&pem.Block{Type: "PRIVATE KEY", Bytes: der})
}

// Write 把证书与私钥落到 dir（自动建目录），返回三个文件路径。
//
// 私钥权限 0600：即使目录被误提交，权限位也能提醒这是个秘密文件。
func Write(dir string, bundle *Bundle) (caPath, certPath, keyPath string, err error) {
	if bundle == nil {
		return "", "", "", errors.New("devcert: bundle 为 nil")
	}
	if err := os.MkdirAll(dir, 0o755); err != nil {
		return "", "", "", fmt.Errorf("devcert: 创建目录 %s 失败：%w", dir, err)
	}
	caPath = filepath.Join(dir, CAFileName)
	certPath = filepath.Join(dir, CertFileName)
	keyPath = filepath.Join(dir, KeyFileName)
	if err := os.WriteFile(caPath, bundle.CAPEM, filePerm); err != nil {
		return "", "", "", fmt.Errorf("devcert: 写 CA 失败：%w", err)
	}
	if err := os.WriteFile(certPath, bundle.CertPEM, filePerm); err != nil {
		return "", "", "", fmt.Errorf("devcert: 写证书失败：%w", err)
	}
	if err := os.WriteFile(keyPath, bundle.KeyPEM, keyPerm); err != nil {
		return "", "", "", fmt.Errorf("devcert: 写私钥失败：%w", err)
	}
	// pin 单独落一份文件：脚本可以直接 `cat`，不必再跑一次解析。
	if pinErr := os.WriteFile(filepath.Join(dir, PinFileName), []byte(bundle.PinHex+"\n"), filePerm); pinErr != nil {
		return "", "", "", fmt.Errorf("devcert: 写 pin 失败：%w", pinErr)
	}
	return caPath, certPath, keyPath, nil
}

// Certificate 进程内构造 tls.Certificate（测试起 TLS 服务端时免落盘）。
func (b *Bundle) Certificate() (tls.Certificate, error) {
	if b == nil {
		return tls.Certificate{}, errors.New("devcert: bundle 为 nil")
	}
	pair, err := tls.X509KeyPair(b.CertPEM, b.KeyPEM)
	if err != nil {
		return tls.Certificate{}, fmt.Errorf("devcert: 构造证书对失败：%w", err)
	}
	return pair, nil
}

// RootPool 用本 bundle 的 CA 构造根池（客户端信任它）。
func (b *Bundle) RootPool() (*x509.CertPool, error) {
	if b == nil {
		return nil, errors.New("devcert: bundle 为 nil")
	}
	pool := x509.NewCertPool()
	if !pool.AppendCertsFromPEM(b.CAPEM) {
		return nil, errors.New("devcert: CA PEM 无法加入根池")
	}
	return pool, nil
}
