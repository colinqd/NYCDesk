// TLS 夹具：一套开发证书 + 服务端/客户端两侧的配置构造。
//
// 为什么放在 harness（而不是各自 _test.go 里现造）：
//
//	app 的集成测试与 test/e2e 都要「起一个 TLS 服务端、用正确/错误的 pin 连上去」。
//	证书生成若各写一份，两处必然漂移（一份用 1.3、一份忘了配 CA，结论就不一致）；
//	而且 devcert.Generate 每次都要生成 RSA/ECDSA 密钥，重复代码还会放大测试耗时。
//
// 纪律：本包只被 _test.go 引用。这里的 `LegacyClientTLSConfig12` 是**反证/回退测试专用**
// （默认 1.3 服务端拒绝它；显式 `--tls-min 1.2` 的 1809 回退服务端接受它），
// 生产客户端只走 internal/secure.NewClientConfig。
package harness

import (
	"bytes"
	"crypto/tls"
	"crypto/x509"
	"net"
	"strings"
	"sync"
	"testing"
	"time"

	"nycdesk/signaling/internal/app"
	"nycdesk/signaling/internal/secure"
	"nycdesk/signaling/internal/secure/devcert"
	"nycdesk/signaling/internal/wire"
)

// TLSFixture 一套落盘的开发证书 + 与叶子证书对应的 SPKI pin。
type TLSFixture struct {
	Bundle   *devcert.Bundle
	CertFile string
	KeyFile  string
	CAFile   string
	Pin      secure.Fingerprint
}

// NewTLSFixture 生成证书并写到 t.TempDir()（用例结束自动删除，不会进仓库）。
func NewTLSFixture(t *testing.T) *TLSFixture {
	t.Helper()
	bundle, err := devcert.Generate([]string{"127.0.0.1", "localhost"})
	if err != nil {
		t.Fatalf("生成开发证书失败：%v", err)
	}
	caPath, certPath, keyPath, err := devcert.Write(t.TempDir(), bundle)
	if err != nil {
		t.Fatalf("写开发证书失败：%v", err)
	}
	return &TLSFixture{
		Bundle:   bundle,
		CertFile: certPath,
		KeyFile:  keyPath,
		CAFile:   caPath,
		Pin:      bundle.Pin,
	}
}

// PinHex 签发 CA 的 SPKI 十六进制表示（`--tls-pin` 的值，也是客户端的固定对象）。
func (f *TLSFixture) PinHex() string { return secure.FingerprintHex(f.Pin) }

// LeafPinHex 叶子证书自己的 SPKI 十六进制 —— 只用于**兼容性**用例：
// 它代表切换前那一版客户端钉的值（叶子还在链首，所以旧客户端仍应能连）。
func (f *TLSFixture) LeafPinHex() string { return f.Bundle.LeafPinHex }

// ServerTLSConfig 服务端 TLS 参数（默认 TLS 1.3、5s 握手超时）。
func (f *TLSFixture) ServerTLSConfig() *wire.TLSConfig {
	return &wire.TLSConfig{CertFile: f.CertFile, KeyFile: f.KeyFile}
}

// ClientTLSConfig 正确的客户端配置（CA 链校验 + 正确 pin）。
func (f *TLSFixture) ClientTLSConfig(t *testing.T) *tls.Config {
	t.Helper()
	return f.ClientTLSConfigWithPin(t, f.PinHex())
}

// ClientTLSConfigWithPin 指定 pin 的客户端配置（错误 pin 用。
// **故意走 secure.NewClientConfig**：这样"pin 不匹配"是被测实现的判定，
// 而不是夹具自己先拦下来的——否则测的是夹具而不是产品代码）。
func (f *TLSFixture) ClientTLSConfigWithPin(t *testing.T, pinCSV string) *tls.Config {
	t.Helper()
	pins, err := secure.ParsePins(pinCSV)
	if err != nil {
		t.Fatalf("解析 pin %q 失败：%v", pinCSV, err)
	}
	cfg, err := secure.NewClientConfig(secure.ClientConfig{Pins: pins, RootCAPEM: f.Bundle.CAPEM})
	if err != nil {
		t.Fatalf("构造客户端 TLS 配置失败：%v", err)
	}
	return cfg
}

// LegacyClientTLSConfig12 只支持到 TLS 1.2 的客户端配置（**反证/回退测试专用**）。
//
// 它绕过 secure.NewClientConfig（后者拒绝 MinVersion<1.3），因为这里要复现的正是
// 「一个老客户端」：默认配置下它必须被拒（证明 1.3 强制有效），
// 显式 `--tls-min 1.2` 下它必须能握手（证明 1809 回退路径可用，D-026）。
func (f *TLSFixture) LegacyClientTLSConfig12(t *testing.T) *tls.Config {
	t.Helper()
	pool, err := f.Bundle.RootPool()
	if err != nil {
		t.Fatalf("构造根池失败：%v", err)
	}
	pins, err := secure.ParsePins(f.PinHex())
	if err != nil {
		t.Fatalf("解析 pin 失败：%v", err)
	}
	return &tls.Config{
		MinVersion: tls.VersionTLS12,
		MaxVersion: tls.VersionTLS12, // 关键：把版本上限压到 1.2
		RootCAs:    pool,
		VerifyConnection: func(state tls.ConnectionState) error {
			if len(state.PeerCertificates) == 0 {
				return secure.ErrChainIncomplete
			}
			issuer, err := secure.IssuingCA(state.PeerCertificates)
			if err != nil {
				return err
			}
			_, err = pins.Verify(issuer)
			return err
		},
	}
}

// OldLeafClientTLSConfig 复现**切换前**的客户端：链校验 + 对 state.PeerCertificates[0]
// （即叶子）做 pin 校验。compat 用例用它证明「旧客户端 + 新服务端（发链）」仍然能连。
//
// 故意照抄旧实现的判定（不是"用新实现换个参数"）：要证明的是旧二进制能连，
// 夹具必须和旧二进制想的一样，否则测的是夹具的假设。
func (f *TLSFixture) OldLeafClientTLSConfig(t *testing.T, pinCSV string) *tls.Config {
	t.Helper()
	pins, err := secure.ParsePins(pinCSV)
	if err != nil {
		t.Fatalf("解析 pin %q 失败：%v", pinCSV, err)
	}
	return &tls.Config{
		MinVersion: tls.VersionTLS13,
		RootCAs:    f.RootPool(t),
		VerifyConnection: func(state tls.ConnectionState) error {
			if len(state.PeerCertificates) == 0 {
				return secure.ErrPinMismatch
			}
			_, err := pins.Verify(state.PeerCertificates[0])
			return err
		},
	}
}

// RootPool 便于断言证书链（测试用）。
func (f *TLSFixture) RootPool(t *testing.T) *x509.CertPool {
	t.Helper()
	pool, err := f.Bundle.RootPool()
	if err != nil {
		t.Fatalf("构造根池失败：%v", err)
	}
	return pool
}

// DialTLSClient 用给定 tls.Config 连上 addr 并完成 NDJSON/WS 无关的握手，
// 返回与 harness.Dial 完全同构的 Client（NetConn 是 *tls.Conn）。
func DialTLSClient(t *testing.T, addr string, clientTLS *tls.Config) *Client {
	t.Helper()
	conn, err := wire.DialTLS(addr, clientTLS, 5*time.Second)
	if err != nil {
		t.Fatalf("TLS 连接 %s 失败：%v", addr, err)
	}
	client := &Client{t: t, NetConn: conn, Conn: wire.NewNDJSON(conn)}
	t.Cleanup(func() { _ = client.Conn.Close() })
	return client
}

// StartServerTLS 起一个**只开 TLS** 的信令服务端，返回地址 + 夹具。
//
// mutate 用于覆盖 app.Config（承载、心跳、限流参数…），可为 nil。
func StartServerTLS(t *testing.T, mutate func(*app.Config)) (string, *TLSFixture) {
	t.Helper()
	fixture := NewTLSFixture(t)
	addr, _ := StartServer(t, func(cfg *app.Config) {
		cfg.TLS = fixture.ServerTLSConfig()
		if mutate != nil {
			mutate(cfg)
		}
	})
	return addr, fixture
}

// AssertPlaintextRejected 用**明文**向 addr 发一条 NDJSON，断言服务端把它关掉并返回读取错误。
//
// 三层测试（internal/app、internal/wire、test/e2e）都要这条断言，所以只有一份实现：
// 三份拷贝一旦漂移，就会出现"某一层以为明文被拒了、其实只是读到超时"的情况。
// 返回的错误供调用方再断言分类（例如 TLS_PLAINTEXT_REJECTED）。
func AssertPlaintextRejected(t *testing.T, addr, payload string) error {
	t.Helper()
	conn, err := net.DialTimeout("tcp", addr, 3*time.Second)
	if err != nil {
		t.Fatalf("明文建连 %s 失败：%v", addr, err)
	}
	t.Cleanup(func() { _ = conn.Close() })
	if _, err := conn.Write([]byte(payload)); err != nil {
		t.Fatalf("写明文字节失败：%v", err)
	}
	_ = conn.SetReadDeadline(time.Now().Add(3 * time.Second))
	buffer := make([]byte, 64)
	read, readErr := conn.Read(buffer)
	if readErr == nil {
		t.Fatalf("明文连接不应收到任何协议回包，实际读到 %q", buffer[:read])
	}
	return readErr
}

// LogBuffer 并发安全的日志收集器（app.Run 的 Logger 参数）。
//
// 为什么需要它：TLS 模式的关键证据是**日志行**（`tls=on min=1.3 pin=…`、
// `tls_session … ver=1.3`、`code=TLS_PLAINTEXT_REJECTED`）。只断言"连接成功了"
// 无法区分"真的走了 TLS"与"其实还在明文上"。
type LogBuffer struct {
	mu  sync.Mutex
	buf bytes.Buffer
}

// Write 实现 io.Writer。
func (b *LogBuffer) Write(p []byte) (int, error) {
	b.mu.Lock()
	defer b.mu.Unlock()
	return b.buf.Write(p)
}

// String 返回当前累计日志（快照）。
func (b *LogBuffer) String() string {
	b.mu.Lock()
	defer b.mu.Unlock()
	return b.buf.String()
}

// Contains 报告是否包含某段文本（日志是逐行写的，不需要额外解析）。
func (b *LogBuffer) Contains(needle string) bool {
	return strings.Contains(b.String(), needle)
}
