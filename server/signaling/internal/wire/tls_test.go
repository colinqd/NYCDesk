package wire_test

import (
	"crypto/tls"
	"errors"
	"net"
	"strings"
	"testing"
	"time"

	"nycdesk/signaling/internal/secure"
	"nycdesk/signaling/internal/secure/devcert"
	"nycdesk/signaling/internal/wire"
	"nycdesk/signaling/test/harness"
)

// TLS 层的服务端侧测试（P1-1）。
//
// 全部走**真套接字**（127.0.0.1:0）+ 真证书，不用 net.Pipe：
// 这一层要证明的正是"监听器包装之后真实的握手行为"，而 net.Pipe 会绕开
// 首字节探测（明文被拒）这一条的物理前提——它是真的读 socket 首字节。

// startTLSListener 起一个 TLS 监听器 + accept 循环，返回地址与关闭函数。
//
// accept 出来的连接只做一次握手然后记录结果：本层的关注点是握手是否成立，
// 不做业务（业务由 app / e2e 层的用例覆盖）。
func startTLSListener(t *testing.T, cfg wire.TLSConfig) (string, chan error, func()) {
	t.Helper()
	raw, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatalf("监听失败：%v", err)
	}
	listener, err := wire.NewTLSListener(raw, cfg)
	if err != nil {
		_ = raw.Close()
		t.Fatalf("NewTLSListener 失败：%v", err)
	}
	results := make(chan error, 8)
	done := make(chan struct{})
	go func() {
		for {
			conn, acceptErr := listener.Accept()
			if acceptErr != nil {
				close(results)
				return
			}
			go func(c net.Conn) {
				handshakeErr := wire.Handshake(c, cfg.HandshakeTimeoutOrDefault())
				// 先回传握手结论再阻塞读：让用例不必等超时就能拿到结果
				// （否则每个成功用例都要白等一个读超时，整套测试会慢一个数量级）。
				select {
				case results <- handshakeErr:
				case <-done:
				}
				if handshakeErr == nil {
					// 握手成功后保持连接一小会儿：客户端要观察连接可用（读状态）。
					_ = conn.SetReadDeadline(time.Now().Add(3 * time.Second))
					buffer := make([]byte, 1)
					_, _ = c.Read(buffer)
				}
				_ = c.Close()
			}(conn)
		}
	}()
	closer := func() {
		close(done)
		_ = listener.Close()
	}
	return listener.Addr().String(), results, closer
}

// TestTLSListenerHandshakesSuccessfully 覆盖"握手成功"。
func TestTLSListenerHandshakesSuccessfully(t *testing.T) {
	fixture := harness.NewTLSFixture(t)
	addr, results, closer := startTLSListener(t, *fixture.ServerTLSConfig())
	defer closer()

	conn, err := wire.DialTLS(addr, fixture.ClientTLSConfig(t), 5*time.Second)
	if err != nil {
		t.Fatalf("TLS 心跳建连失败：%v", err)
	}
	defer func() { _ = conn.Close() }()

	if version := wire.ConnectionVersionName(conn); version != "1.3" {
		t.Fatalf("协商到的版本 = %q，期望 1.3（服务端必须强制 TLS 1.3）", version)
	}
	// 服务端证书必须就是我们的开发证书（而不是某个默认证书）。
	tlsConn, ok := conn.(*tls.Conn)
	if !ok {
		t.Fatalf("DialTLS 应返回 *tls.Conn，实际 %T", conn)
	}
	state := tlsConn.ConnectionState()
	if len(state.PeerCertificates) == 0 {
		t.Fatal("客户端没有拿到服务端证书")
	}
	fingerprint, err := secure.FingerprintCertificate(state.PeerCertificates[0])
	if err != nil {
		t.Fatalf("计算对端指纹失败：%v", err)
	}
	// 比的是**叶子**：pin 的对象已经换成签发 CA（fixture.PinHex），
	// 这条断言要证明的仍是"服务端出示的是夹具那张证书"。
	if secure.FingerprintHex(fingerprint) != fixture.LeafPinHex() {
		t.Fatal("协商到的服务端证书与夹具不一致")
	}
	if serverErr := <-results; serverErr != nil {
		t.Fatalf("服务端握手失败：%v", serverErr)
	}
}

// TestTLSListenerRejectsTLS12Client 是"禁用 TLS 1.0/1.1/1.2"的核心反证：
// 一个只支持到 1.2 的客户端必须**握手失败**，而不是被服务端降级接受。
func TestTLSListenerRejectsTLS12Client(t *testing.T) {
	fixture := harness.NewTLSFixture(t)
	addr, results, closer := startTLSListener(t, *fixture.ServerTLSConfig())
	defer closer()

	legacy := fixture.LegacyClientTLSConfig12(t)
	_, dialErr := wire.DialTLS(addr, legacy, 5*time.Second)
	if dialErr == nil {
		t.Fatal("只支持 TLS 1.2 的客户端必须被拒绝（不允许降级）")
	}
	failure := wire.StatusFromTLSError(dialErr)
	t.Logf("tls12_client_rejected code=%s detail=%q", failure.Code, failure.Detail)
	if failure.Code != wire.FailureVersionRejected {
		t.Fatalf("失败分类 = %s，期望 %s（原始错误：%v）",
			failure.Code, wire.FailureVersionRejected, dialErr)
	}
	if serverErr := <-results; serverErr == nil {
		t.Fatal("服务端应当也报告握手失败")
	}
}

// TestTLSListenerRejectsWrongPin 覆盖"pin 错误 → 握手失败且可诊断"。
func TestTLSListenerRejectsWrongPin(t *testing.T) {
	fixture := harness.NewTLSFixture(t)
	addr, results, closer := startTLSListener(t, *fixture.ServerTLSConfig())
	defer closer()

	other, err := devcert.Generate([]string{"127.0.0.1"})
	if err != nil {
		t.Fatalf("生成另一张证书失败：%v", err)
	}
	pins, err := secure.NewPinSet(other.Pin)
	if err != nil {
		t.Fatalf("构造 PinSet 失败：%v", err)
	}
	clientConfig, err := secure.NewClientConfig(secure.ClientConfig{
		Pins: pins, RootCAPEM: fixture.Bundle.CAPEM,
	})
	if err != nil {
		t.Fatalf("构造客户端配置失败：%v", err)
	}
	_, dialErr := wire.DialTLS(addr, clientConfig, 5*time.Second)
	if dialErr == nil {
		t.Fatal("错误 pin 必须导致握手失败")
	}
	failure := wire.StatusFromTLSError(dialErr)
	if failure.Code != wire.FailurePinMismatch {
		t.Fatalf("失败分类 = %s，期望 %s（原始错误：%v）",
			failure.Code, wire.FailurePinMismatch, dialErr)
	}
	if !strings.Contains(failure.Detail, "spki=") {
		t.Fatalf("诊断信息应包含对端 spki 短指纹：%q", failure.Detail)
	}
	<-results
}

// TestTLSListenerRejectsPlaintextClient 覆盖"明文客户端被首字节探测挡掉"。
//
// 断言两条：
//  1. 客户端侧读到的不是正常的 TLS 响应（连接被关）；
//  2. 服务端错误可被 errors.Is(ErrPlaintext) 识别 ⇒ 日志会落在
//     TLS_PLAINTEXT_REJECTED 而不是含糊的"握手失败"。
func TestTLSListenerRejectsPlaintextClient(t *testing.T) {
	fixture := harness.NewTLSFixture(t)
	addr, results, closer := startTLSListener(t, *fixture.ServerTLSConfig())
	defer closer()

	// 发一行 NDJSON；首字节 '{' (0x7b) 不是 TLS handshake record。
	harness.AssertPlaintextRejected(t, addr, "{\"id\":102}\n")

	serverErr := <-results
	if serverErr == nil {
		t.Fatal("服务端必须报告握手失败")
	}
	if !errors.Is(serverErr, wire.ErrPlaintext) {
		t.Fatalf("服务端错误应可识别为 ErrPlaintext，实际 %v", serverErr)
	}
	if code := wire.StatusFromTLSError(serverErr).Code; code != wire.FailurePlaintextRejected {
		t.Fatalf("失败分类 = %s，期望 %s", code, wire.FailurePlaintextRejected)
	}
}

func TestBuildServerTLSConfigRefusesBelowTLS12(t *testing.T) {
	fixture := harness.NewTLSFixture(t)
	cases := []struct {
		name string
		cfg  wire.TLSConfig
	}{
		{name: "TLS 1.0", cfg: wire.TLSConfig{CertFile: fixture.CertFile, KeyFile: fixture.KeyFile, MinVersion: tls.VersionTLS10}},
		{name: "TLS 1.1", cfg: wire.TLSConfig{CertFile: fixture.CertFile, KeyFile: fixture.KeyFile, MinVersion: tls.VersionTLS11}},
		{name: "缺证书", cfg: wire.TLSConfig{KeyFile: fixture.KeyFile}},
		{name: "缺私钥", cfg: wire.TLSConfig{CertFile: fixture.CertFile}},
		{name: "证书不存在", cfg: wire.TLSConfig{CertFile: "no-such-cert.pem", KeyFile: fixture.KeyFile}},
	}
	for _, tc := range cases {
		tc := tc
		t.Run(tc.name, func(t *testing.T) {
			if _, err := wire.BuildServerTLSConfig(tc.cfg); err == nil {
				t.Fatalf("%s 的配置必须被拒绝（不允许降级/半配置启动）", tc.name)
			}
		})
	}
	ok, err := wire.BuildServerTLSConfig(wire.TLSConfig{CertFile: fixture.CertFile, KeyFile: fixture.KeyFile})
	if err != nil {
		t.Fatalf("合法配置应成功：%v", err)
	}
	if ok.MinVersion != tls.VersionTLS13 {
		t.Fatalf("零值 MinVersion 应默认为 TLS 1.3，实际 0x%04x", ok.MinVersion)
	}
	// D-026：显式 1.2 合法（Win10 1809 / Server 2019 回退），但不是默认值。
	legacy, err := wire.BuildServerTLSConfig(wire.TLSConfig{
		CertFile: fixture.CertFile, KeyFile: fixture.KeyFile, MinVersion: tls.VersionTLS12,
	})
	if err != nil {
		t.Fatalf("显式 MinVersion=1.2 应被接受（1809 回退）：%v", err)
	}
	if legacy.MinVersion != tls.VersionTLS12 {
		t.Fatalf("显式 1.2 应原样生效，实际 0x%04x", legacy.MinVersion)
	}
}

func TestNewTLSListenerRejectsNilInner(t *testing.T) {
	if _, err := wire.NewTLSListener(nil, wire.TLSConfig{}); err == nil {
		t.Fatal("nil 内层 Listener 必须报错")
	}
}

func TestServerCertPinMatchesCertificate(t *testing.T) {
	fixture := harness.NewTLSFixture(t)
	pin, err := wire.ServerCertPin(fixture.CertFile)
	if err != nil {
		t.Fatalf("ServerCertPin 失败：%v", err)
	}
	if secure.FingerprintHex(pin) != fixture.PinHex() {
		t.Fatal("ServerCertPin 与证书生成器的 pin 不一致（日志里的 pin 会误导运维）")
	}
	if _, err := wire.ServerCertPin("no-such-cert.pem"); err == nil {
		t.Fatal("不存在的证书文件必须报错")
	}
}

func TestHandshakeIsNoOpForPlaintextConnections(t *testing.T) {
	left, right := net.Pipe()
	defer func() { _ = left.Close() }()
	defer func() { _ = right.Close() }()
	// 明文模式下 app 也会调用 Handshake：它必须是 no-op，否则明文路径会回归失败。
	if err := wire.Handshake(left, 10*time.Millisecond); err != nil {
		t.Fatalf("非 TLS 连接的 Handshake 应为 no-op，实际 %v", err)
	}
}

func TestDialTLSRequiresConfig(t *testing.T) {
	if _, err := wire.DialTLS("127.0.0.1:1", nil, time.Second); err == nil {
		t.Fatal("nil tls.Config 必须报错")
	}
}

func TestVersionNameCoversKnownVersions(t *testing.T) {
	cases := map[uint16]string{
		tls.VersionTLS10: "1.0",
		tls.VersionTLS11: "1.1",
		tls.VersionTLS12: "1.2",
		tls.VersionTLS13: "1.3",
		0x0000:           "0x0000",
	}
	for version, want := range cases {
		if got := wire.VersionName(version); got != want {
			t.Fatalf("VersionName(0x%04x) = %q，期望 %q", version, got, want)
		}
	}
}

func TestStatusFromTLSErrorClassifiesNoPin(t *testing.T) {
	// 客户端没配 pin 属于配置错误：必须与"pin 不匹配（可能是攻击）"区分开。
	failure := wire.StatusFromTLSError(secure.ErrNoPin)
	if failure.Code != wire.FailureNoPin {
		t.Fatalf("分类 = %s，期望 %s", failure.Code, wire.FailureNoPin)
	}
	if wire.StatusFromTLSError(nil).Code != "" {
		t.Fatal("nil 错误不应产生分类")
	}
	if code := wire.StatusFromTLSError(errors.New("connection reset by peer")).Code; code != wire.FailureHandshake {
		t.Fatalf("未知错误应归为 TLS_HANDSHAKE_FAILED，实际 %s", code)
	}
}

// TestClientCertificateFingerprintCoversBothSides 覆盖诊断入口的两个分支。
//
// 语义提醒（容易误解）：对**客户端**来说 PeerCertificates 是服务端证书，
// 对**服务端**来说（未开 mTLS 时）它是空的。所以这个函数必须能报"没有证书"
// 而不是 panic 或返回一个全零指纹冒充有效值。
func TestClientCertificateFingerprintCoversBothSides(t *testing.T) {
	left, right := net.Pipe()
	defer func() { _ = left.Close() }()
	defer func() { _ = right.Close() }()
	if _, ok := wire.ClientCertificateFingerprint(left); ok {
		t.Fatal("非 TLS 连接不应报告对端证书")
	}

	fixture := harness.NewTLSFixture(t)
	addr, results, closer := startTLSListener(t, *fixture.ServerTLSConfig())
	defer closer()
	conn, err := wire.DialTLS(addr, fixture.ClientTLSConfig(t), 5*time.Second)
	if err != nil {
		t.Fatalf("建连失败：%v", err)
	}
	defer func() { _ = conn.Close() }()
	fingerprint, ok := wire.ClientCertificateFingerprint(conn)
	if !ok {
		t.Fatal("TLS 客户端应能看到服务端证书指纹")
	}
	if secure.FingerprintHex(fingerprint) != fixture.LeafPinHex() {
		t.Fatal("对端证书指纹与夹具不一致")
	}
	<-results
}

// TestTLSListenerNotifiesOnPlaintextReject 覆盖 OnReject 回调（日志落点）。
func TestTLSListenerNotifiesOnPlaintextReject(t *testing.T) {
	fixture := harness.NewTLSFixture(t)
	rejects := make(chan error, 1)
	addr, results, closer := startTLSListener(t, wire.TLSConfig{
		CertFile: fixture.CertFile, KeyFile: fixture.KeyFile,
		OnReject: func(remote net.Addr, reason error) {
			if remote == nil {
				t.Error("OnReject 必须带上对端地址（否则日志无法定位来源）")
			}
			select {
			case rejects <- reason:
			default:
			}
		},
	})
	defer closer()

	conn, err := net.DialTimeout("tcp", addr, 3*time.Second)
	if err != nil {
		t.Fatalf("建连失败：%v", err)
	}
	defer func() { _ = conn.Close() }()
	if _, err := conn.Write([]byte("GET / HTTP/1.1\r\n\r\n")); err != nil {
		t.Fatalf("写明文失败：%v", err)
	}
	select {
	case reason := <-rejects:
		if !errors.Is(reason, wire.ErrPlaintext) {
			t.Fatalf("回调原因应为 ErrPlaintext，实际 %v", reason)
		}
	case <-time.After(3 * time.Second):
		t.Fatal("明文连接没有触发 OnReject 回调")
	}
	<-results
}

// TestTLSListenerRejectsSilentClientAfterTimeout 覆盖"连上但不说话"（slowloris 的最简形式）。
//
// 断言两件事：服务端必须在一个短超时内放弃；且分类为握手失败而不是明文拒绝
// （两者处置动作不同：前者查网络/负载，后者查客户端版本）。
func TestTLSListenerRejectsSilentClientAfterTimeout(t *testing.T) {
	fixture := harness.NewTLSFixture(t)
	addr, results, closer := startTLSListener(t, wire.TLSConfig{
		CertFile:         fixture.CertFile,
		KeyFile:          fixture.KeyFile,
		HandshakeTimeout: 150 * time.Millisecond,
	})
	defer closer()

	conn, err := net.DialTimeout("tcp", addr, 3*time.Second)
	if err != nil {
		t.Fatalf("建连失败：%v", err)
	}
	defer func() { _ = conn.Close() }()

	select {
	case serverErr := <-results:
		if serverErr == nil {
			t.Fatal("静默客户端必须被握手超时清理")
		}
		if errors.Is(serverErr, wire.ErrPlaintext) {
			t.Fatalf("超时不应归类为明文拒绝：%v", serverErr)
		}
		if code := wire.StatusFromTLSError(serverErr).Code; code != wire.FailureHandshake {
			t.Fatalf("失败分类 = %s，期望 %s", code, wire.FailureHandshake)
		}
	case <-time.After(5 * time.Second):
		t.Fatal("静默客户端没有被超时清理（slowloris 风险）")
	}
}

func TestTLSFailureStringAndMatching(t *testing.T) {
	plain := wire.TLSFailure{Code: wire.FailurePlaintextRejected}
	if plain.Error() != wire.FailurePlaintextRejected {
		t.Fatalf("无 Detail 时 Error() 应只输出 Code，实际 %q", plain.Error())
	}
	detailed := wire.TLSFailure{Code: wire.FailurePinMismatch, Detail: "spki=abcd1234", Err: secure.ErrPinMismatch}
	if detailed.Error() != wire.FailurePinMismatch+": spki=abcd1234" {
		t.Fatalf("Error() = %q", detailed.Error())
	}
	if !errors.Is(detailed, secure.ErrPinMismatch) {
		t.Fatal("TLSFailure 应能 unwrap 到原始错误（否则 errors.Is 在日志/脚本里失效）")
	}
	if plain.Is(secure.ErrPinMismatch) {
		t.Fatal("没有原始错误时不应匹配任何哨兵错误")
	}
}

func TestHandshakeTimeoutOrDefaultFallsBack(t *testing.T) {
	if got := (wire.TLSConfig{}).HandshakeTimeoutOrDefault(); got != wire.DefaultHandshakeTimeout {
		t.Fatalf("零值应回落到默认 %v，实际 %v", wire.DefaultHandshakeTimeout, got)
	}
	custom := wire.TLSConfig{HandshakeTimeout: time.Second}
	if got := custom.HandshakeTimeoutOrDefault(); got != time.Second {
		t.Fatalf("自定义值应生效，实际 %v", got)
	}
}
