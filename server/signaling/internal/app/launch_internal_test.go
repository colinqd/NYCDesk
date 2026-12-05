package app

import (
	"crypto/tls"
	"strings"
	"testing"
	"time"

	"nycdesk/signaling/internal/registry"
	"nycdesk/signaling/internal/relaytoken"
)

// launch 内部用例（package app，白盒）：flag 解析与"明文护栏"是本任务新增的
// **决策点**，它们的边界不能只靠 e2e 子进程用例间接覆盖（那样要起进程、还慢）。

func TestParseTLSMinVersionAccepts13AndExplicit12(t *testing.T) {
	accepted13 := []string{"", " ", "1.3", "TLS1.3", "tlsv1.3", "13"}
	for _, text := range accepted13 {
		version, err := parseTLSMinVersion(text)
		if err != nil {
			t.Fatalf("--tls-min=%q 应被接受：%v", text, err)
		}
		if version != tls.VersionTLS13 {
			t.Fatalf("--tls-min=%q 解析成 0x%04x，期望 TLS 1.3", text, version)
		}
	}
	// D-026：显式 1.2 供 Win10 1809 部署使用（Schannel 无 1.3）。
	accepted12 := []string{"1.2", "TLS1.2", "tlsv1.2", "12"}
	for _, text := range accepted12 {
		version, err := parseTLSMinVersion(text)
		if err != nil {
			t.Fatalf("--tls-min=%q 应被接受（1809 回退）：%v", text, err)
		}
		if version != tls.VersionTLS12 {
			t.Fatalf("--tls-min=%q 解析成 0x%04x，期望 TLS 1.2", text, version)
		}
	}
	rejected := []string{"1.0", "1.1", "tls1.1", "11", "ssl3", "garbage", "1.4"}
	for _, text := range rejected {
		if _, err := parseTLSMinVersion(text); err == nil {
			t.Fatalf("--tls-min=%q 必须被拒绝（不允许降到 1.2 以下）", text)
		}
	}
}

func TestIsLoopbackListenClassifiesAddresses(t *testing.T) {
	loopback := []string{"127.0.0.1:3000", "127.0.0.1:0", "[::1]:3000", "localhost:3000", "LOCALHOST:1"}
	for _, addr := range loopback {
		if !isLoopbackListen(addr) {
			t.Fatalf("%q 应判定为 loopback", addr)
		}
	}
	public := []string{"0.0.0.0:3000", ":3000", "[::]:3000", "192.168.1.5:3000", "not-an-address", ""}
	for _, addr := range public {
		if isLoopbackListen(addr) {
			t.Fatalf("%q 不应判定为 loopback（会放过明文监听）", addr)
		}
	}
}

// TestMainRejectsInvalidSecurityFlags 断言"参数错 → 退出码 2"，且**不会**启动监听。
func TestMainRejectsInvalidSecurityFlags(t *testing.T) {
	cases := []struct {
		name string
		argv []string
	}{
		{name: "只给证书不给私钥", argv: []string{"-tls-cert", "cert.pem"}},
		{name: "只给私钥不给证书", argv: []string{"-tls-key", "key.pem"}},
		{name: "要求 TLS 但无证书", argv: []string{"-require-tls"}},
		{name: "TLS 版本 1.1", argv: []string{"-tls-cert", "c", "-tls-key", "k", "-tls-min", "1.1"}},
		{name: "公网地址明文监听", argv: []string{"-listen", "0.0.0.0:0"}},
	}
	for _, tc := range cases {
		tc := tc
		t.Run(tc.name, func(t *testing.T) {
			if code := Main("signaling-test", tc.argv); code != 2 {
				t.Fatalf("%s：退出码 = %d，期望 2（参数错误必须在监听之前返回）", tc.name, code)
			}
		})
	}
}

func TestMainHelpExitsZero(t *testing.T) {
	if code := Main("signaling-test", []string{"-h"}); code != 0 {
		t.Fatalf("-h 应返回 0，实际 %d", code)
	}
}

// TestMainFailsWhenCertificateUnreadable：参数合法但证书读不到 → 退出码 1（运行期错误）。
func TestMainFailsWhenCertificateUnreadable(t *testing.T) {
	code := Main("signaling-test", []string{
		"-listen", "127.0.0.1:0",
		"-tls-cert", "definitely-missing-cert.pem",
		"-tls-key", "definitely-missing-key.pem",
	})
	if code != 1 {
		t.Fatalf("证书不可读时退出码 = %d，期望 1", code)
	}
}

// 中继配置的启动日志必须与**生效值**一致（NYCD-145）。
//
// 为什么值得一条用例：`--relay-ttl` 不传时 registry 会用 60s 的默认值，而日志以前打的是
// 传入的 0（`relay=host:port ttl=0s`）。运维照那一行核对"票多久过期"会得出"永不过期"，
// 与实际相反——日志与实现相反比没有日志更贵。
func TestRelayOptionsResolvesEffectiveTTL(t *testing.T) {
	t.Setenv("NYCDESK_TEST_RELAY_SECRET", "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff")
	options, err := relayOptions("127.0.0.1", 9444, 0, "NYCDESK_TEST_RELAY_SECRET")
	if err != nil {
		t.Fatalf("relayOptions: %v", err)
	}
	if options.TTL != relaytoken.DefaultTTL {
		t.Fatalf("未给 --relay-ttl 时应落成默认 %s，实际 %s", relaytoken.DefaultTTL, options.TTL)
	}
	custom, err := relayOptions("127.0.0.1", 9444, 5*time.Second, "NYCDESK_TEST_RELAY_SECRET")
	if err != nil {
		t.Fatalf("relayOptions: %v", err)
	}
	if custom.TTL != 5*time.Second {
		t.Fatalf("显式 TTL 被改写成了 %s", custom.TTL)
	}
	// 没配中继时必须**完全不启用**（客户端据此回 RELAY_REQUIRED 并回落直连）。
	disabled, err := relayOptions("", 0, 0, "NYCDESK_TEST_RELAY_SECRET")
	if err != nil {
		t.Fatalf("relayOptions: %v", err)
	}
	if disabled.Enabled() {
		t.Fatalf("addr/port 都为空时不应启用中继")
	}
}

// 下发的回环中继地址必须报警（NYCD-145，2026-12-05 生产部署踩到）。
//
// 现场：`docs/ingress.md` §3.5 曾把 `--relay-addr` 写成 relay 的绑定地址（127.0.0.1），
// 于是信令把 `127.0.0.1:9444` 下发给会话两端，客户端去拨**自己的**回环，红字是
// `relay_dial=failed phase=tcp peer=127.0.0.1:9444` + `中继建链失败（Timeout）`。
// 这条用例钉两件事：正常配置**不**报警（否则警告会被忽略成噪音）、回环配置必须报警
// 且带上正确配法。
func TestRelayAdvertiseLoopbackWarns(t *testing.T) {
	secret := []byte("00112233445566778899aabbccddeeff")
	loopback := registry.RelayOptions{Addr: "127.0.0.1", Port: 9444, Secret: secret, TTL: time.Minute}
	warning := relayAdvertiseWarning(loopback)
	if warning == "" {
		t.Fatalf("下发回环地址时必须有 relay_advertise_loopback 警告")
	}
	if !strings.Contains(warning, "relay_advertise_loopback") {
		t.Fatalf("警告行必须带 event 名，实际：%s", warning)
	}
	// 正确配法要在同一行里，否则运维还得回去翻文档。
	if !strings.Contains(warning, "8443") {
		t.Fatalf("警告里要给出经入口部署时的正确配法，实际：%s", warning)
	}
	for _, addr := range []string{"127.0.0.1", "127.1.2.3", "::1", "[::1]", "127.0.0.1:9444"} {
		if !relayAdvertiseIsLoopback(addr) {
			t.Fatalf("%q 应判成回环", addr)
		}
	}
	for _, addr := range []string{"100.27.204.28", "10.0.0.5", "relay.example.com", ""} {
		if relayAdvertiseIsLoopback(addr) {
			t.Fatalf("%q 不应判成回环", addr)
		}
	}
	public := registry.RelayOptions{Addr: "100.27.204.28", Port: 8443, Secret: secret, TTL: time.Minute}
	if warning := relayAdvertiseWarning(public); warning != "" {
		t.Fatalf("公网下发地址不应报警，实际：%s", warning)
	}
	// 中继没启用时更不能报警（否则没配中继的部署每次启动都多一行噪音）。
	if warning := relayAdvertiseWarning(registry.RelayOptions{}); warning != "" {
		t.Fatalf("中继未启用时不应报警，实际：%s", warning)
	}
}
