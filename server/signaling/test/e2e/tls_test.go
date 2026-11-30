// TLS / 配对码硬化的端到端用例（P1-1）。
//
// 分两层写：
//  1. **进程内**（harness.StartServer）：验证业务链路在 TLS 上真的能跑通
//     （复用 driveMainPath，主链路断言与明文模式**完全同一份**——否则两套断言
//     迟早漂移，"TLS 模式下有一半字段没回"这类问题就漏掉了）；
//  2. **真子进程**：验证 flag → 二进制 → 监听器 → 握手这条装配链在真实进程里成立
//     （进程内测试永远证明不了 `--tls-cert` 有没有接进 Config）。
//
// 明文回归（tls=off）由 internal/app 的用例覆盖；这里再保证一次"没配证书时
// 主链路照旧可跑"，因为这条路径是全仓库回归风险最高的（所有脚本都依赖它）。
package e2e

import (
	"os/exec"
	"strings"
	"testing"
	"time"

	"nycdesk/signaling/internal/app"
	"nycdesk/signaling/internal/protocol"
	"nycdesk/signaling/internal/secure"
	"nycdesk/signaling/internal/wire"
	"nycdesk/signaling/test/harness"
)

// TestTLSModeRunsFullMainPath 在进程内 TLS 服务端上跑**完整主链路**。
func TestTLSModeRunsFullMainPath(t *testing.T) {
	// 主链路里的 relay(105) 那一步要求服务器真的配了中继（W2.3），
	// 所以 TLS 这条承载同样带上中继配置，否则会拿到 RELAY_REQUIRED。
	addr, fixture := harness.StartServerTLS(t, withTestRelay)
	tlsTransport := transport{
		name: "tls-1.3",
		dial: func(t *testing.T, target string) *harness.Client {
			return harness.DialTLSClient(t, target, fixture.ClientTLSConfig(t))
		},
	}
	// 与明文/ws 完全同一份主链路断言（register→lookup→connect→candidate→ping）。
	driveMainPath(t, addr, tlsTransport)

	// bye：TLS 下"客户端半关闭 → 服务端收尾"同样必须成立（与明文/ws 同一份断言）。
	assertRegisterThenHalfClose(t, tlsTransport.dial(t, addr), "e2e-tls-bye")
	t.Logf("tls_bye_ok server_closed=true")
}

// TestTLSModeRejectsWrongPin 在 e2e 层再证一次"pin 错误 → 握手失败且无业务流量"。
func TestTLSModeRejectsWrongPin(t *testing.T) {
	addr, fixture := harness.StartServerTLS(t, nil)

	other := harness.NewTLSFixture(t) // 另一张证书的 pin
	wrongPin := fixture.ClientTLSConfigWithPin(t, other.PinHex())
	conn, err := wire.DialTLS(addr, wrongPin, 5*time.Second)
	if err == nil {
		_ = conn.Close()
		t.Fatal("错误 pin 必须导致握手失败")
	}
	failure := wire.StatusFromTLSError(err)
	if failure.Code != wire.FailurePinMismatch {
		t.Fatalf("失败分类 = %s，期望 %s（%v）", failure.Code, wire.FailurePinMismatch, err)
	}
	t.Logf("pin_mismatch_rejected code=%s detail=%q", failure.Code, failure.Detail)
}

// TestTLSModePlaintextCannotSpeakSignaling 证明明文客户端在 TLS 端口上拿不到任何回包。
//
// 与 app 层同名用例的区别：这里断言的是**协议层面**的"没有回包"——
// 明文客户端不会收到任何 ENVELOPE，它读到的只能是错误/EOF。
func TestTLSModePlaintextCannotSpeakSignaling(t *testing.T) {
	addr, _ := harness.StartServerTLS(t, nil)
	readErr := harness.AssertPlaintextRejected(t, addr, `{"id":102,"body":{"device_id":"plain-e2e"}}`+"\n")
	t.Logf("plaintext_rejected err=%v", readErr)
}

// TestPlaintextRegressionWithoutCertificate 是明文路径的回归保险。
func TestPlaintextRegressionWithoutCertificate(t *testing.T) {
	addr, _ := harness.StartServer(t, nil)
	client := harness.Dial(t, addr)
	client.Send(protocol.MsgSignalingRegister, harness.RegisterRequest("e2e-plain-regression"))
	registered := harness.Decode[protocol.SignalingRegisterReply](t, client.Recv())
	if registered.DeviceID != "e2e-plain-regression" {
		t.Fatalf("明文模式下注册应成功并回显 device_id，实际 %q", registered.DeviceID)
	}
	t.Logf("plaintext_regression_ok device=%s", registered.DeviceID)
}

// TestRealProcessTLSMode 是"真子进程 + 真 TLS"的验收（P1-1 第 6 类测试）。
//
// 覆盖：flag 接线、日志证据（tls=on / min=1.3 / pin=…）、完整主链路、
// 明文被拒、TLS 1.2 被拒——都在**同一个真实进程**上观察。
func TestRealProcessTLSMode(t *testing.T) {
	fixture := harness.NewTLSFixture(t)
	server := startRealServer(t,
		"-tls-cert", fixture.CertFile,
		"-tls-key", fixture.KeyFile,
		"-tls-min", "1.3",
		"-require-tls",
		"-heartbeat-timeout", "30s",
		"-sweep-interval", "200ms",
	)
	logText := server.logText(t)
	for _, needle := range []string{"tls=on", "min=1.3", "pin=" + fixture.PinHex()[:8]} {
		if !strings.Contains(logText, needle) {
			t.Fatalf("启动日志缺少 %q，实际：\n%s", needle, logText)
		}
	}

	// 1) 主链路（复用同一份断言）。
	driveMainPath(t, server.addr, transport{
		name: "tls-real",
		dial: func(t *testing.T, target string) *harness.Client {
			return harness.DialTLSClient(t, target, fixture.ClientTLSConfig(t))
		},
	})
	if !strings.Contains(server.logText(t), "ver=1.3") {
		t.Fatalf("每条连接都应留下 ver=1.3 的证据行，实际：\n%s", server.logText(t))
	}

	// 2) TLS 1.2 客户端必须被拒（贴原始错误）。
	_, legacyErr := wire.DialTLS(server.addr, fixture.LegacyClientTLSConfig12(t), 5*time.Second)
	if legacyErr == nil {
		t.Fatal("真进程必须拒绝 TLS 1.2 客户端")
	}
	t.Logf("real_process_tls12_rejected detail=%q", legacyErr.Error())

	// 3) 明文客户端必须被拒。
	harness.AssertPlaintextRejected(t, server.addr, `{"id":102,"body":{"device_id":"plain-real"}}`+"\n")

	// 4) 服务端日志必须记录明文拒绝的分类码（可诊断性）。
	deadline := time.Now().Add(2 * time.Second)
	for time.Now().Before(deadline) {
		if strings.Contains(server.logText(t), wire.FailurePlaintextRejected) {
			break
		}
		time.Sleep(20 * time.Millisecond)
	}
	if !strings.Contains(server.logText(t), wire.FailurePlaintextRejected) {
		t.Fatalf("日志里应出现 %s，实际：\n%s", wire.FailurePlaintextRejected, server.logText(t))
	}
}

// TestRealProcessTLS12MinVersionIsExplicitFallback 覆盖 D-026 的两半：
//   - `--tls-min 1.2` 必须**能启动**，且真进程里 TLS 1.2 客户端能完成握手，
//     日志同时留下 min=1.2 与 ver=1.2（1809 回退路径确实可用）；
//   - `--tls-min 1.1` 仍必须启动即失败：1.2 是下限，不是可随意下调的默认值。
func TestRealProcessTLS12MinVersionIsExplicitFallback(t *testing.T) {
	fixture := harness.NewTLSFixture(t)
	server := startRealServer(t,
		"-tls-cert", fixture.CertFile,
		"-tls-key", fixture.KeyFile,
		"-tls-min", "1.2",
		"-require-tls",
		"-heartbeat-timeout", "30s",
		"-sweep-interval", "200ms",
	)
	logText := server.logText(t)
	for _, needle := range []string{"tls=on", "min=1.2"} {
		if !strings.Contains(logText, needle) {
			t.Fatalf("启动日志缺少 %q，实际：\n%s", needle, logText)
		}
	}
	conn, err := wire.DialTLS(server.addr, fixture.LegacyClientTLSConfig12(t), 5*time.Second)
	if err != nil {
		t.Fatalf("--tls-min 1.2 下 TLS 1.2 客户端应能握手：%v", err)
	}
	_ = conn.Close()
	deadline := time.Now().Add(2 * time.Second)
	for time.Now().Before(deadline) && !strings.Contains(server.logText(t), "ver=1.2") {
		time.Sleep(20 * time.Millisecond)
	}
	if !strings.Contains(server.logText(t), "ver=1.2") {
		t.Fatalf("日志应留下 ver=1.2 的会话证据，实际：\n%s", server.logText(t))
	}

	output, exitErr := runServerExpectFailure(t,
		"-listen", "127.0.0.1:0",
		"-tls-cert", fixture.CertFile,
		"-tls-key", fixture.KeyFile,
		"-tls-min", "1.1",
	)
	if exitErr == nil {
		t.Fatalf("--tls-min 1.1 必须启动失败，实际进程正常退出；输出：\n%s", output)
	}
	if !strings.Contains(output, "1.0/1.1 不支持") {
		t.Fatalf("失败原因应指出 1.0/1.1 不支持，实际输出：\n%s", output)
	}
	t.Logf("tls_min_1.2_started tls_min_1.1_refused exit=%v", exitErr)
}

// TestRealProcessRequireTLSWithoutCertFails 覆盖"要求 TLS 但没给证书"。
func TestRealProcessRequireTLSWithoutCertFails(t *testing.T) {
	output, exitErr := runServerExpectFailure(t, "-listen", "127.0.0.1:0", "-require-tls")
	if exitErr == nil {
		t.Fatalf("--require-tls 无证书必须启动失败；输出：\n%s", output)
	}
	if !strings.Contains(output, "--require-tls") {
		t.Fatalf("失败原因应指出 --require-tls 缺证书，实际输出：\n%s", output)
	}
}

// TestRealProcessRefusesPlaintextOnPublicInterface 覆盖"非 loopback 明文监听必须显式放行"。
func TestRealProcessRefusesPlaintextOnPublicInterface(t *testing.T) {
	output, exitErr := runServerExpectFailure(t, "-listen", "0.0.0.0:0")
	if exitErr == nil {
		t.Fatalf("0.0.0.0 上明文监听必须被拒绝；输出：\n%s", output)
	}
	if !strings.Contains(output, "insecure-plaintext") {
		t.Fatalf("失败原因应提示 --insecure-plaintext，实际输出：\n%s", output)
	}
}

// runServerExpectFailure 起一个注定失败的进程，返回它的输出与退出错误。
//
// 与 startRealServer 的区别：那些用例等的是 `listen=` 日志（成功启动），
// 这里等的是**进程退出**。两者语义相反，不能复用同一个 helper
// （硬塞一个 flag 参数会让"成功启动"的用例偷偷接受"立即退出"）。
func runServerExpectFailure(t *testing.T, args ...string) (string, error) {
	t.Helper()
	command := exec.Command(serverBinary(t), args...)
	done := make(chan error, 1)
	var builder strings.Builder
	command.Stdout = &builder
	command.Stderr = &builder
	if err := command.Start(); err != nil {
		t.Fatalf("启动进程失败：%v", err)
	}
	go func() { done <- command.Wait() }()
	select {
	case err := <-done:
		return builder.String(), err
	case <-time.After(10 * time.Second):
		_ = command.Process.Kill()
		t.Fatalf("进程 10s 内没有退出（期望参数非法时立刻退出）；输出：\n%s", builder.String())
		return "", nil
	}
}

// 编译期断言：app 与 secure 的关键标识在 e2e 包可见（防止被误删/改名）。
var (
	_ = app.TransportNDJSON
	_ = secure.ErrPinMismatch
)
