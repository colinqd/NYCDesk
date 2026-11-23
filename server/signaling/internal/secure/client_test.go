package secure

import (
	"crypto/tls"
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
