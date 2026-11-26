package secure

import (
	"crypto/tls"
	"errors"
	"strings"
	"testing"

	"nycdesk/signaling/internal/secure/devcert"
)

func TestVerifyAcceptsMatchingCertificate(t *testing.T) {
	leaf := mustLeaf(t)
	fingerprint, err := FingerprintCertificate(leaf)
	if err != nil {
		t.Fatalf("计算指纹失败：%v", err)
	}
	set, err := NewPinSet(fingerprint)
	if err != nil {
		t.Fatalf("构造 PinSet 失败：%v", err)
	}
	if set.Len() != 1 || set.Empty() {
		t.Fatalf("PinSet 计数错误：len=%d empty=%v", set.Len(), set.Empty())
	}
	if _, err := set.Verify(leaf); err != nil {
		t.Fatalf("正确 pin 应通过：%v", err)
	}
	if err := set.VerifyCertificateDER(leaf.Raw); err != nil {
		t.Fatalf("正确 pin 应通过（DER 入口）：%v", err)
	}
}

func TestVerifyRejectsWrongPinAndKeepsDiagnosticsShort(t *testing.T) {
	leaf := mustLeaf(t)
	other := mustLeaf(t) // 另一张独立证书：公钥不同
	otherPin, err := FingerprintCertificate(other)
	if err != nil {
		t.Fatalf("计算指纹失败：%v", err)
	}
	set, err := NewPinSet(otherPin)
	if err != nil {
		t.Fatalf("构造 PinSet 失败：%v", err)
	}
	_, verifyErr := set.Verify(leaf)
	if verifyErr == nil {
		t.Fatal("错误 pin 必须拒绝")
	}
	if !errors.Is(verifyErr, ErrPinMismatch) {
		t.Fatalf("错误必须是 ErrPinMismatch，实际 %v", verifyErr)
	}
	// 诊断信息里只允许出现**对端**指纹的前 8 位，绝不能把期望的完整 pin 打出来。
	message := verifyErr.Error()
	expected := FingerprintHex(otherPin)
	if strings.Contains(message, expected) {
		t.Fatalf("错误信息泄漏了固定的完整 pin：%q", message)
	}
	actual, err := FingerprintCertificate(leaf)
	if err != nil {
		t.Fatalf("计算指纹失败：%v", err)
	}
	if !strings.Contains(message, ShortFingerprint(actual)) {
		t.Fatalf("错误信息应包含对端 spki 短指纹 %s：%q", ShortFingerprint(actual), message)
	}
}

func TestVerifySupportsRotation(t *testing.T) {
	current := mustLeaf(t)
	previous := mustLeaf(t)
	unrelated := mustLeaf(t)
	firstPin, err := FingerprintCertificate(current)
	if err != nil {
		t.Fatalf("计算指纹失败：%v", err)
	}
	secondPin, err := FingerprintCertificate(previous)
	if err != nil {
		t.Fatalf("计算指纹失败：%v", err)
	}
	set, err := NewPinSet(firstPin, secondPin)
	if err != nil {
		t.Fatalf("构造 PinSet 失败：%v", err)
	}
	// 轮换期：新旧两张证书都必须被接受（否则续期当天一半客户端掉线）。
	if _, err := set.Verify(current); err != nil {
		t.Fatalf("当前证书应通过：%v", err)
	}
	if _, err := set.Verify(previous); err != nil {
		t.Fatalf("轮换中的旧证书应通过：%v", err)
	}
	if _, err := set.Verify(unrelated); err == nil {
		t.Fatal("不在固定集合里的证书必须拒绝")
	}
}

func TestVerifyRejectsNilAndEmptySet(t *testing.T) {
	leaf := mustLeaf(t)
	fingerprint, err := FingerprintCertificate(leaf)
	if err != nil {
		t.Fatalf("计算指纹失败：%v", err)
	}
	full, err := NewPinSet(fingerprint)
	if err != nil {
		t.Fatalf("构造 PinSet 失败：%v", err)
	}
	if _, err := full.Verify(nil); !errors.Is(err, ErrPinMismatch) {
		t.Fatalf("nil 叶子证书必须报 ErrPinMismatch，实际 %v", err)
	}
	var empty PinSet
	if _, err := empty.Verify(leaf); !errors.Is(err, ErrNoPin) {
		t.Fatalf("空 PinSet 必须报 ErrNoPin（不是放行），实际 %v", err)
	}
	if !empty.Empty() || empty.Len() != 0 {
		t.Fatal("零值 PinSet 必须是空集合")
	}
}

func TestParsePinsHandlesCSVEdgeCases(t *testing.T) {
	leaf := mustLeaf(t)
	fingerprint, err := FingerprintCertificate(leaf)
	if err != nil {
		t.Fatalf("计算指纹失败：%v", err)
	}
	text := FingerprintHex(fingerprint)

	if set, parseErr := ParsePins(""); parseErr != nil || !set.Empty() {
		t.Fatalf("空串应得到空 PinSet 且不报错：%v / %v", set.Len(), parseErr)
	}
	if set, parseErr := ParsePins(" , , "); parseErr != nil || !set.Empty() {
		t.Fatalf("只有分隔符应得到空 PinSet：%v", parseErr)
	}
	// 尾随逗号在脚本拼接时很常见，不能当成错误。
	if set, parseErr := ParsePins(text + ","); parseErr != nil || set.Len() != 1 {
		t.Fatalf("尾随逗号应被容忍：len=%d err=%v", set.Len(), parseErr)
	}
	// 轮换：两条都要保留。
	second := mustLeaf(t)
	secondPin, err := FingerprintCertificate(second)
	if err != nil {
		t.Fatalf("计算指纹失败：%v", err)
	}
	rotating, parseErr := ParsePins(text + ", " + FingerprintHex(secondPin))
	if parseErr != nil || rotating.Len() != 2 {
		t.Fatalf("逗号分隔两条 pin 应得到 2 条：len=%d err=%v", rotating.Len(), parseErr)
	}
	if len(rotating.ShortList()) != 2 {
		t.Fatalf("ShortList 长度应为 2，实际 %v", rotating.ShortList())
	}
	// 非法项必须整条拒绝，不能"跳过坏的那条继续"。
	if _, parseErr := ParsePins(text + ",zzzz"); parseErr == nil {
		t.Fatal("含非法项的列表必须报错（静默跳过会让配错 pin 的人以为已生效）")
	}
}

func TestParsePinsEnforcesMaxPins(t *testing.T) {
	parts := make([]string, 0, MaxPins+1)
	for index := 0; index <= MaxPins; index++ {
		parts = append(parts, FingerprintHex([FingerprintSize]byte{byte(index)}))
	}
	if _, err := ParsePins(strings.Join(parts, ",")); err == nil {
		t.Fatalf("超过 %d 条 pin 必须报错", MaxPins)
	}
	if _, err := NewPinSet(make([]Fingerprint, MaxPins+1)...); err == nil {
		t.Fatal("NewPinSet 也应拒绝超量 pin")
	}
}

// TestPinnedHandshakeRejectsWrongPin 是 pin 校验的**端到端行为**证据：
// 用 net.Pipe 走一次真握手，证明错误 pin 会让 Handshake 失败而不是"连上但没人管"。
func TestPinnedHandshakeRejectsWrongPin(t *testing.T) {
	serverBundle, err := devcert.Generate([]string{"127.0.0.1"})
	if err != nil {
		t.Fatalf("生成服务端证书失败：%v", err)
	}
	serverCert, err := serverBundle.Certificate()
	if err != nil {
		t.Fatalf("构造服务端证书失败：%v", err)
	}
	serverConfig := &tls.Config{Certificates: []tls.Certificate{serverCert}, MinVersion: tls.VersionTLS13}

	wrongBundle, err := devcert.Generate([]string{"127.0.0.1"})
	if err != nil {
		t.Fatalf("生成错误 pin 来源失败：%v", err)
	}
	wrongPins, err := NewPinSet(wrongBundle.Pin)
	if err != nil {
		t.Fatalf("构造 PinSet 失败：%v", err)
	}
	clientConfig, err := NewClientConfig(ClientConfig{
		Pins:       wrongPins,
		RootCAPEM:  serverBundle.CAPEM,
		ServerName: "127.0.0.1", // net.Pipe 没有对端地址，必须显式给 SNI/校验名
	})
	if err != nil {
		t.Fatalf("构造客户端配置失败：%v", err)
	}

	err = handshakeOverPipe(serverConfig, clientConfig)
	if err == nil {
		t.Fatal("错误 pin 的握手必须失败")
	}
	if !errors.Is(err, ErrPinMismatch) {
		t.Fatalf("握手错误应可被 errors.Is(ErrPinMismatch) 识别，实际 %v", err)
	}
}
