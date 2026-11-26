package secure

import (
	"crypto/tls"
	"crypto/x509"
	"encoding/pem"
	"errors"
	"net"
	"testing"
	"time"

	"nycdesk/signaling/internal/secure/devcert"
)

// handshakeOverPipe 在内存管道上跑一次完整 TLS 握手（无端口、无 OS 套接字）。
//
// 为什么用 net.Pipe 而不是真监听：握手逻辑本身与"端口"无关，
// 用内存管道能让用例在 10ms 量级跑完，且不会因为 CI 上没有可用端口而失败。
// 服务端 goroutine 的错误通过 channel 回传，避免 goroutine 泄漏。
func handshakeOverPipe(serverConfig, clientConfig *tls.Config) error {
	clientSide, serverSide := net.Pipe()
	serverDone := make(chan error, 1)
	go func() {
		serverConn := tls.Server(serverSide, serverConfig)
		handshakeErr := serverConn.Handshake()
		_ = serverConn.Close()
		serverDone <- handshakeErr
	}()

	clientConn := tls.Client(clientSide, clientConfig)
	handshakeErr := clientConn.Handshake()
	_ = clientConn.Close()
	_ = serverSide.Close()

	select {
	case <-serverDone:
	case <-time.After(5 * time.Second):
		return errors.New("服务端握手 goroutine 未在 5s 内结束（可能死锁）")
	}
	return handshakeErr
}

func TestNewClientConfigRequiresPins(t *testing.T) {
	if _, err := NewClientConfig(ClientConfig{}); !errors.Is(err, ErrNoPin) {
		t.Fatalf("没有 pin 时必须报 ErrNoPin，实际 %v", err)
	}
	// 只有 CA 没有 pin 同样不行：那等于"任何被该 CA 签发的证书都信"，
	// 而自签 CA 的私钥就在运维手里/开发目录里。
	if _, err := NewClientConfig(ClientConfig{RootCAPEM: []byte("x")}); !errors.Is(err, ErrNoPin) {
		t.Fatalf("只给 CA 不给 pin 必须报 ErrNoPin，实际 %v", err)
	}
}

func TestNewClientConfigRefusesOlderTLS(t *testing.T) {
	pins, err := NewPinSet([FingerprintSize]byte{1})
	if err != nil {
		t.Fatalf("构造 PinSet 失败：%v", err)
	}
	if _, err := NewClientConfig(ClientConfig{Pins: pins, MinVersion: tls.VersionTLS12}); err == nil {
		t.Fatal("MinVersion=1.2 必须被拒绝（不得降级）")
	}
	cfg, err := NewClientConfig(ClientConfig{Pins: pins})
	if err != nil {
		t.Fatalf("默认配置应成功：%v", err)
	}
	if cfg.MinVersion != tls.VersionTLS13 {
		t.Fatalf("默认 MinVersion = 0x%04x，期望 TLS 1.3", cfg.MinVersion)
	}
	if cfg.InsecureSkipVerify {
		t.Fatal("InsecureSkipVerify 必须为 false（它会让 pin 校验变成唯一的防线）")
	}
	if cfg.VerifyConnection == nil {
		t.Fatal("必须安装 VerifyConnection 做 pin 校验")
	}
}

func TestLoadRootCAsRejectsGarbage(t *testing.T) {
	if _, err := LoadRootCAs(nil); err == nil {
		t.Fatal("空 PEM 必须报错")
	}
	if _, err := LoadRootCAs([]byte("-----BEGIN CERTIFICATE-----\nzzz\n-----END CERTIFICATE-----\n")); err == nil {
		t.Fatal("非法 PEM 必须报错")
	}
}

// TestPinnedHandshakeAcceptsCorrectPin 是"自签证书 + 正确 pin 通过"的最小证据。
func TestPinnedHandshakeAcceptsCorrectPin(t *testing.T) {
	bundle, err := devcert.Generate([]string{"127.0.0.1"})
	if err != nil {
		t.Fatalf("生成证书失败：%v", err)
	}
	serverConfig := serverConfigFor(t, bundle)
	pins, err := NewPinSet(bundle.Pin)
	if err != nil {
		t.Fatalf("构造 PinSet 失败：%v", err)
	}
	clientConfig, err := NewClientConfig(ClientConfig{Pins: pins, RootCAPEM: bundle.CAPEM, ServerName: "127.0.0.1"})
	if err != nil {
		t.Fatalf("构造客户端配置失败：%v", err)
	}
	if err := handshakeOverPipe(serverConfig, clientConfig); err != nil {
		t.Fatalf("自签证书 + 正确 pin 的握手必须成功，实际 %v", err)
	}
}

// TestPinnedHandshakeRequiresTrustedChain 证明 pin **不能替代**链校验：
// pin 完全正确但 CA 不是这张证书的签发者时，握手仍然必须失败
// （否则"pin 对了就行"会退化成 TOFU，而 TOFU 首连是零防护的）。
func TestPinnedHandshakeRequiresTrustedChain(t *testing.T) {
	serverBundle, err := devcert.Generate([]string{"127.0.0.1"})
	if err != nil {
		t.Fatalf("生成服务端证书失败：%v", err)
	}
	otherBundle, err := devcert.Generate([]string{"127.0.0.1"})
	if err != nil {
		t.Fatalf("生成另一张证书失败：%v", err)
	}
	pins, err := NewPinSet(serverBundle.Pin) // pin 是对的
	if err != nil {
		t.Fatalf("构造 PinSet 失败：%v", err)
	}
	clientConfig, err := NewClientConfig(ClientConfig{Pins: pins, RootCAPEM: otherBundle.CAPEM, ServerName: "127.0.0.1"}) // CA 是错的
	if err != nil {
		t.Fatalf("构造客户端配置失败：%v", err)
	}
	handshakeErr := handshakeOverPipe(serverConfigFor(t, serverBundle), clientConfig)
	if handshakeErr == nil {
		t.Fatal("CA 不匹配时握手必须失败（pin 不是链校验的替代品）")
	}
	if errors.Is(handshakeErr, ErrPinMismatch) {
		t.Fatalf("失败原因应是链校验（未知签发者），不是 pin：%v", handshakeErr)
	}
}

// serverConfigFor 用一套开发证书构造 TLS 1.3 服务端配置。
func serverConfigFor(t *testing.T, bundle *devcert.Bundle) *tls.Config {
	t.Helper()
	pair, err := bundle.Certificate()
	if err != nil {
		t.Fatalf("构造服务端证书失败：%v", err)
	}
	return &tls.Config{Certificates: []tls.Certificate{pair}, MinVersion: tls.VersionTLS13}
}

// ---------------------------------------------------------------------------
// 兼容矩阵（D-053：pin 的对象从叶子切到中间 CA）
//
// 三行必须都有用例，缺哪一行都会让「一半客户端钉叶子、一半钉中间 CA」的
// 混用状态活下来——那种状态两边日志都写"pin 通过"，是最难查的假绿。
// ---------------------------------------------------------------------------

// TestCompatOldLeafClientStillConnectsToChainServer 矩阵第 1 行：
// 旧客户端（钉叶子）+ 新服务端（发链）→ **仍然能连**。
//
// 成立的原因是叶子还在链首（PeerCertificates[0]），旧代码恰好比的就是它。
// 这条不是"设计上应该能"，而是必须被实测锁住：将来若有人把服务端改成
// "先发中间再发叶子"，所有未升级的客户端会在同一秒掉线。
func TestCompatOldLeafClientStillConnectsToChainServer(t *testing.T) {
	bundle, err := devcert.Generate([]string{"127.0.0.1"})
	if err != nil {
		t.Fatalf("生成证书失败：%v", err)
	}
	serverConfig := serverConfigFor(t, bundle)
	pins, err := ParsePins(bundle.LeafPinHex)
	if err != nil {
		t.Fatalf("解析叶子 pin 失败：%v", err)
	}
	// 照抄切换前的实现：链校验 + 对链上第 0 张做 pin 校验。
	clientConfig := &tls.Config{
		MinVersion: tls.VersionTLS13,
		ServerName: "127.0.0.1",
		VerifyConnection: func(state tls.ConnectionState) error {
			if len(state.PeerCertificates) == 0 {
				return ErrPinMismatch
			}
			_, err := pins.Verify(state.PeerCertificates[0])
			return err
		},
	}
	clientConfig.RootCAs, err = LoadRootCAs(bundle.CAPEM)
	if err != nil {
		t.Fatalf("构造根池失败：%v", err)
	}
	if err := handshakeOverPipe(serverConfig, clientConfig); err != nil {
		t.Fatalf("旧客户端（钉叶子）连新服务端必须成功，实际 %v", err)
	}
}

// TestCompatNewClientRejectsLeafOnlyServer 矩阵第 2 行：
// 新客户端（钉中间 CA）+ 旧服务端（只发叶子）→ **必须是 ErrChainIncomplete**。
//
// 这条用例真正拦的是"静默退回校验叶子"：那种退化会让这台服务端看起来一切正常，
// 直到某次续期换了叶子私钥，钉中间 CA 的意义才在事故里被发现。
// 注意本用例的链校验**会通过**（CA 就在客户端的根池里），所以能过来说明
// 拦住它的正是"对端没发中间证书"这一条，而不是别的副作用。
func TestCompatNewClientRejectsLeafOnlyServer(t *testing.T) {
	bundle, err := devcert.Generate([]string{"127.0.0.1"})
	if err != nil {
		t.Fatalf("生成证书失败：%v", err)
	}
	pins, err := NewPinSet(bundle.Pin) // pin 是对的（钉 CA），错误只在"服务端没发链"
	if err != nil {
		t.Fatalf("构造 PinSet 失败：%v", err)
	}
	clientConfig, err := NewClientConfig(ClientConfig{Pins: pins, RootCAPEM: bundle.CAPEM, ServerName: "127.0.0.1"})
	if err != nil {
		t.Fatalf("构造客户端配置失败：%v", err)
	}
	handshakeErr := handshakeOverPipe(leafOnlyServerConfig(t, bundle), clientConfig)
	if handshakeErr == nil {
		t.Fatal("服务端只发叶子时新客户端必须失败（不得退回校验叶子）")
	}
	if !errors.Is(handshakeErr, ErrChainIncomplete) {
		t.Fatalf("失败原因必须是 ErrChainIncomplete（不是 pin 不匹配），实际 %v", handshakeErr)
	}
	if errors.Is(handshakeErr, ErrPinMismatch) {
		t.Fatalf("链不完整不能被报成 pin 不匹配（处置动作完全不同）：%v", handshakeErr)
	}
}

// TestCompatNewClientRejectsWrongCAPin 矩阵补充：链完整但中间 CA 不是配置的那个 → ErrPinMismatch。
func TestCompatNewClientRejectsWrongCAPin(t *testing.T) {
	serverBundle, err := devcert.Generate([]string{"127.0.0.1"})
	if err != nil {
		t.Fatalf("生成服务端证书失败：%v", err)
	}
	otherBundle, err := devcert.Generate([]string{"127.0.0.1"})
	if err != nil {
		t.Fatalf("生成另一张证书失败：%v", err)
	}
	pins, err := NewPinSet(otherBundle.Pin) // 另一套 PKI 的 CA pin
	if err != nil {
		t.Fatalf("构造 PinSet 失败：%v", err)
	}
	// 根池用**服务端那一套**的 CA：链校验通过，只有 pin 这一层能拦住。
	clientConfig, err := NewClientConfig(ClientConfig{Pins: pins, RootCAPEM: serverBundle.CAPEM, ServerName: "127.0.0.1"})
	if err != nil {
		t.Fatalf("构造客户端配置失败：%v", err)
	}
	handshakeErr := handshakeOverPipe(serverConfigFor(t, serverBundle), clientConfig)
	if !errors.Is(handshakeErr, ErrPinMismatch) {
		t.Fatalf("中间 CA 与配置 pin 不符必须报 ErrPinMismatch，实际 %v", handshakeErr)
	}
}

// TestIssuingCARefusesUnrelatedChain 覆盖「发了不止一张证书，但没一张签叶子」的情形。
// 真实故障形态：服务端把 cert.pem 拼错（贴了另一套 PKI 的中间证书），链校验先挂；
// 但若根池同时信任两套，这里就是唯一会报错的地方。
func TestIssuingCARefusesUnrelatedChain(t *testing.T) {
	serverBundle, err := devcert.Generate([]string{"127.0.0.1"})
	if err != nil {
		t.Fatalf("生成证书失败：%v", err)
	}
	otherBundle, err := devcert.Generate([]string{"127.0.0.1"})
	if err != nil {
		t.Fatalf("生成另一套证书失败：%v", err)
	}
	chain, err := pemCertificates(serverBundle.CertPEM)
	if err != nil {
		t.Fatalf("解析服务端链失败：%v", err)
	}
	foreign, err := pemCertificates(otherBundle.CAPEM)
	if err != nil {
		t.Fatalf("解析另一套 CA 失败：%v", err)
	}
	if _, err := IssuingCA(append(chain[:1], foreign...)); !errors.Is(err, ErrChainIncomplete) {
		t.Fatalf("链上没有签发者时必须报 ErrChainIncomplete，实际 %v", err)
	}
}

// leafOnlyServerConfig 构造一个**只发叶子**的服务端（切换前的部署形态）。
func leafOnlyServerConfig(t *testing.T, bundle *devcert.Bundle) *tls.Config {
	t.Helper()
	block, _ := pem.Decode(bundle.CertPEM)
	if block == nil {
		t.Fatal("CertPEM 不是合法 PEM")
	}
	pair, err := tls.X509KeyPair(pem.EncodeToMemory(block), bundle.KeyPEM)
	if err != nil {
		t.Fatalf("构造叶子证书对失败：%v", err)
	}
	if len(pair.Certificate) != 1 {
		t.Fatalf("只发叶子的服务端应只有 1 张证书，实际 %d", len(pair.Certificate))
	}
	return &tls.Config{Certificates: []tls.Certificate{pair}, MinVersion: tls.VersionTLS13}
}

// pemCertificates 按顺序解析 PEM 里的全部证书。
func pemCertificates(raw []byte) ([]*x509.Certificate, error) {
	var chain []*x509.Certificate
	rest := raw
	for {
		var block *pem.Block
		block, rest = pem.Decode(rest)
		if block == nil {
			return chain, nil
		}
		if block.Type != "CERTIFICATE" {
			continue
		}
		cert, err := x509.ParseCertificate(block.Bytes)
		if err != nil {
			return nil, err
		}
		chain = append(chain, cert)
	}
}
