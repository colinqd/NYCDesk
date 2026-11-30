package app_test

import (
	"context"
	"crypto/tls"
	"errors"
	"log"
	"strings"
	"testing"
	"time"

	"nycdesk/signaling/internal/app"
	"nycdesk/signaling/internal/protocol"
	"nycdesk/signaling/internal/wire"
	"nycdesk/signaling/test/harness"
)

// app 层的 TLS 测试：关注**接线**（flag → Config → Run → 监听器 → 日志），
// 而不是 TLS 本身（那在 internal/wire 里已经逐条验证）。
//
// 为什么非要有这一层：P0 的教训是"flag 没接进 Config，进程内测试仍然全绿"。
// 这里每一条断言都锚在**可观测输出**上——日志行、连接是否建立、错误分类。

// startTLSApp 起一个只开 TLS 的 app.Run，并把日志收进 LogBuffer。
func startTLSApp(t *testing.T, mutate func(*app.Config)) (string, *harness.TLSFixture, *harness.LogBuffer) {
	t.Helper()
	logs := &harness.LogBuffer{}
	fixture := harness.NewTLSFixture(t)
	addr, _ := harness.StartServer(t, func(cfg *app.Config) {
		cfg.TLS = fixture.ServerTLSConfig()
		cfg.Logger = log.New(logs, "", 0)
		if mutate != nil {
			mutate(cfg)
		}
	})
	return addr, fixture, logs
}

// TestTLSModeServesSignalingAndLogsOn 覆盖「给了证书 → tls=on + 业务可用」。
func TestTLSModeServesSignalingAndLogsOn(t *testing.T) {
	addr, fixture, logs := startTLSApp(t, nil)

	// 1) 日志必须显式声明 tls=on、min=1.3，并带上本端 pin 的前 8 位。
	if !logs.Contains("tls=on") {
		t.Fatalf("启动日志必须显式打印 tls=on，实际：\n%s", logs.String())
	}
	if !logs.Contains("min=1.3") {
		t.Fatalf("启动日志必须声明 min=1.3，实际：\n%s", logs.String())
	}
	if !strings.Contains(logs.String(), "pin="+fixture.PinHex()[:8]) {
		t.Fatalf("启动日志必须带本端 pin 的前 8 位（便于与客户端比对），实际：\n%s", logs.String())
	}

	// 2) 业务必须真的能用（不是"握手成功但收不到回包"）。
	client := harness.DialTLSClient(t, addr, fixture.ClientTLSConfig(t))
	client.Send(protocol.MsgSignalingRegister, harness.RegisterRequest("app-tls-host"))
	registered := harness.Decode[protocol.SignalingRegisterReply](t, client.Recv())
	if registered.DeviceID == "" {
		t.Fatal("TLS 模式下的 register 必须成功并回 device_id")
	}
	if !logs.Contains("tls_session") || !logs.Contains("ver=1.3") {
		t.Fatalf("每条连接都应当留下 ver=1.3 的证据行，实际：\n%s", logs.String())
	}
}

// TestPlaintextModeStillWorksAndLogsOff 是**回归用例**（P0 的明文路径不能坏）。
func TestPlaintextModeStillWorksAndLogsOff(t *testing.T) {
	logs := &harness.LogBuffer{}
	addr, _ := harness.StartServer(t, func(cfg *app.Config) {
		cfg.Logger = log.New(logs, "", 0)
	})
	if !logs.Contains("tls=off") {
		t.Fatalf("明文模式必须显式打印 tls=off（不能静默明文），实际：\n%s", logs.String())
	}
	if logs.Contains("tls=on") {
		t.Fatalf("明文模式不应出现 tls=on：\n%s", logs.String())
	}
	client := harness.Dial(t, addr)
	client.Send(protocol.MsgSignalingPing, protocol.SignalingPing{Nonce: 42})
	reply := harness.Decode[protocol.SignalingPingReply](t, client.Recv())
	if reply.Nonce != 42 {
		t.Fatalf("明文模式下 ping 应回显 42，实际 %d", reply.Nonce)
	}
}

// TestPlaintextClientRejectedOnTLSPort 覆盖「拒绝回落到明文」的连接级证据。
func TestPlaintextClientRejectedOnTLSPort(t *testing.T) {
	addr, _, logs := startTLSApp(t, nil)

	harness.AssertPlaintextRejected(t, addr, `{"id":102,"body":{"device_id":"plain"}}`+"\n")
	// 日志必须给出可诊断的失败码，而不是含糊的握手失败。
	deadline := time.Now().Add(2 * time.Second)
	for time.Now().Before(deadline) {
		if logs.Contains(wire.FailurePlaintextRejected) {
			return
		}
		time.Sleep(10 * time.Millisecond)
	}
	t.Fatalf("日志里应出现 %s，实际：\n%s", wire.FailurePlaintextRejected, logs.String())
}

// TestRequireTLSWithoutCertificateFailsFast 覆盖「--require-tls 但没给证书 → 启动失败」。
func TestRequireTLSWithoutCertificateFailsFast(t *testing.T) {
	err := app.Run(context.Background(), app.Config{
		Listen:     "127.0.0.1:0",
		RequireTLS: true,
		Logger:     log.New(&harness.LogBuffer{}, "", 0),
	})
	if err == nil {
		t.Fatal("RequireTLS 但未提供证书时必须返回错误（不得静默明文启动）")
	}
	if !errors.Is(err, app.ErrRequireTLSWithoutCert) {
		t.Fatalf("错误应可识别为 ErrRequireTLSWithoutCert，实际 %v", err)
	}
}

// TestRunFailsWhenCertificateIsUnreadable 覆盖「证书路径写错」的启动期失败。
func TestRunFailsWhenCertificateIsUnreadable(t *testing.T) {
	err := app.Run(context.Background(), app.Config{
		Listen: "127.0.0.1:0",
		TLS:    &wire.TLSConfig{CertFile: "definitely-missing.pem", KeyFile: "also-missing.pem"},
		Logger: log.New(&harness.LogBuffer{}, "", 0),
	})
	if err == nil {
		t.Fatal("证书不可读时必须启动失败（不能在第一次握手时才发现）")
	}
	if !strings.Contains(err.Error(), "证书") {
		t.Fatalf("错误信息应指出是证书问题，实际 %v", err)
	}
}

// TestTLSModeRejectsLegacyClientEndToEnd 在**app 层**再证一次 TLS 1.2 被拒。
//
// 与 internal/wire 的同名用例不重复：这里验证的是 app.Run 装配出来的监听器
// （包括握手超时参数、per-connection goroutine）也具备同样的强制性。
func TestTLSModeRejectsLegacyClientEndToEnd(t *testing.T) {
	addr, fixture, _ := startTLSApp(t, nil)
	_, dialErr := wire.DialTLS(addr, fixture.LegacyClientTLSConfig12(t), 5*time.Second)
	if dialErr == nil {
		t.Fatal("app 装配的 TLS 监听器必须拒绝 TLS 1.2 客户端")
	}
	if failure := wire.StatusFromTLSError(dialErr); failure.Code != wire.FailureVersionRejected {
		t.Fatalf("失败分类 = %s，期望 %s（%v）", failure.Code, wire.FailureVersionRejected, dialErr)
	}
}

// 断言 tls.Config 的关键字段在 app 装配后仍然是"只允许 1.3"。
func TestServerConfigKeepsTLS13Only(t *testing.T) {
	fixture := harness.NewTLSFixture(t)
	cfg, err := wire.BuildServerTLSConfig(*fixture.ServerTLSConfig())
	if err != nil {
		t.Fatalf("构造服务端配置失败：%v", err)
	}
	if cfg.MinVersion < tls.VersionTLS13 {
		t.Fatalf("MinVersion=0x%04x 允许了低于 1.3 的版本", cfg.MinVersion)
	}
	if cfg.ClientAuth == tls.RequireAndVerifyClientCert {
		t.Fatal("P1 不校验客户端证书（身份由配对码 + SRP 承担），不应要求 mTLS")
	}
}
