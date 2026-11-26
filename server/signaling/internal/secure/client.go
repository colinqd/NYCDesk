package secure

import (
	"crypto/tls"
	"crypto/x509"
	"errors"
	"fmt"
)

// 客户端 TLS 配置的唯一构造点（signtool 与 test/harness 共用，禁止各写一份）。
//
// 三条硬约束（P1-1）：
//  1. **禁止 InsecureSkipVerify**。它的语义是「跳过证书链与主机名校验，只跑
//     VerifyPeerCertificate」；一旦有人后来把我们的回调删掉，配置就变成"谁都能连"。
//     因此这里的做法是「标准链校验照做（RootCAs）+ 在 VerifyConnection 里追加 pin 校验」，
//     两道约束叠加，删掉任何一道都会立刻被现有测试抓到。
//  2. **pin 必填**。没有 pin 的客户端等于「信任任意能出示自签证书的对端」，
//     中间人可以现生成一张证书直接接管。Empty PinSet 在构造期就报错，
//     而不是等握手时才失败（后者会被误判成网络问题）。
//  3. **只允许 TLS 1.3**。MinVersion 小于 1.3 直接报错，不做「自动降级」。
//
// 关于 pin 与链校验的关系（写进报告，避免下一阶段误读）：
// pin 是**附加**约束，不是链校验的替代品。自签开发证书必须把 CA 通过
// `RootCAPEM`（signtool 的 `--tls-ca`）显式交给客户端；生产环境可以不给
// RootCAPEM（用系统根），但 pin 仍然强制。
//
// 固定的对象是**签发叶子的 CA（中间 CA）**，不是叶子（D-053）：
// 叶子 90 天换一次私钥，钉叶子让「续期」变成「给每台客户端推配置」的高频动作，
// 迟早会有人为了赶发布窗口先把校验关掉；钉中间 CA 之后续期对客户端零动作。
// 代价是要求服务端**把中间 CA 随叶子一起发出来**（cert.pem 里叶子 + 中间），
// 没发就用 ErrChainIncomplete 明确失败，不静默退回校验叶子。
const (
	// ClientMinTLSVersion 客户端允许的最低 TLS 版本。
	ClientMinTLSVersion uint16 = tls.VersionTLS13
)

// ClientConfig 客户端 TLS 参数。
type ClientConfig struct {
	// Pins 被信任的服务端 SPKI 指纹（必填，最多 MaxPins 条，支持轮换）。
	Pins PinSet
	// RootCAPEM 额外信任的 PEM 证书（自签/私有 CA 场景）。为空则用系统根。
	RootCAPEM []byte
	// ServerName 校验用的主机名/SAN。为空则由 tls 包从 dial 地址推导
	// （IP 直连时校验 IP SAN，因此开发证书必须带 127.0.0.1 的 IP SAN）。
	ServerName string
	// MinVersion 最低 TLS 版本，0 = TLS 1.3；小于 1.3 一律拒绝。
	MinVersion uint16
}

// NewClientConfig 构造客户端 *tls.Config。
func NewClientConfig(cfg ClientConfig) (*tls.Config, error) {
	if cfg.Pins.Empty() {
		return nil, fmt.Errorf("%w：客户端必须至少给一条 --tls-pin", ErrNoPin)
	}
	minVersion := cfg.MinVersion
	if minVersion == 0 {
		minVersion = ClientMinTLSVersion
	}
	if minVersion < ClientMinTLSVersion {
		return nil, fmt.Errorf("secure: 客户端只允许 TLS 1.3，拒绝 MinVersion=0x%04x", minVersion)
	}
	out := &tls.Config{
		MinVersion: minVersion,
		// 显式写 false：这是「没有人把它改成 true」的可见证据（见上方约束 1）。
		InsecureSkipVerify: false,
		ServerName:         cfg.ServerName,
	}
	if len(cfg.RootCAPEM) > 0 {
		pool, err := LoadRootCAs(cfg.RootCAPEM)
		if err != nil {
			return nil, err
		}
		out.RootCAs = pool
	}
	pins := cfg.Pins
	// VerifyConnection 在**标准校验通过之后**执行（Go 文档明确保证），
	// 因此这里只需要追加 pin 这一层；链/主机名/有效期已经由 tls 包校验过。
	out.VerifyConnection = func(state tls.ConnectionState) error {
		if len(state.PeerCertificates) == 0 {
			return fmt.Errorf("%w: 对端没有提供任何证书", ErrChainIncomplete)
		}
		issuer, err := IssuingCA(state.PeerCertificates)
		if err != nil {
			return err
		}
		_, err = pins.Verify(issuer)
		return err
	}
	return out, nil
}

// IssuingCA 从对端**实际发来**的证书链里找出签发叶子的那张 CA —— 也就是 pin 的对象。
//
// 只认对端发来的证书，不去本地根库补全：
//   - 生产链是「离线根 → 中间 CA → 叶子」，客户端钉中间 CA，根只在签发机上；
//   - 服务端如果没把中间 CA 放进 cert.pem，Go 的链校验可能仍能从系统根库补出整条链
//     （中间 CA 恰好也在系统信任库时），那样 pin 会"碰巧对"，
//     而同一份代码在另一台机器上又失败——这种依赖本机根库的通过是假绿。
//     所以「对端的链不足两张」必须是一个稳定的、与机器环境无关的失败。
func IssuingCA(chain []*x509.Certificate) (*x509.Certificate, error) {
	if len(chain) == 0 {
		return nil, fmt.Errorf("%w: 对端没有提供任何证书", ErrChainIncomplete)
	}
	if len(chain) == 1 {
		return nil, fmt.Errorf("%w: 对端只发了叶子证书（%s），钉中间 CA 需要它随链一起发出来",
			ErrChainIncomplete, chain[0].Subject.CommonName)
	}
	leaf := chain[0]
	for _, candidate := range chain[1:] {
		// CheckSignatureFrom 同时校验 IsCA 与 keyUsage=keyCertSign，
		// 因此「链上还有一张非 CA 证书」不会被误当成签发者。
		if candidate.IsCA && leaf.CheckSignatureFrom(candidate) == nil {
			return candidate, nil
		}
	}
	return nil, fmt.Errorf("%w: 链上 %d 张证书没有一张签发 %s",
		ErrChainIncomplete, len(chain), leaf.Subject.CommonName)
}

// LoadRootCAs 把 PEM 证书集追加成独立的 *x509.CertPool（不污染系统池）。
func LoadRootCAs(pemData []byte) (*x509.CertPool, error) {
	if len(pemData) == 0 {
		return nil, errors.New("secure: 根证书 PEM 为空")
	}
	pool := x509.NewCertPool()
	if !pool.AppendCertsFromPEM(pemData) {
		return nil, errors.New("secure: PEM 里没有可用证书（检查是否为 CERTIFICATE 块）")
	}
	return pool, nil
}
