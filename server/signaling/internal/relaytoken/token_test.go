package relaytoken

import (
	"bytes"
	"encoding/base64"
	"errors"
	"strings"
	"testing"
	"time"
)

// 固定时钟与固定密钥：令牌里带过期时间，用 time.Now 的话「过期/未过期」只能靠 sleep，
// 而 sleep 50ms 与 sleep 60s 的用例在 CI 上表现不同（前者会偶发假绿）。
var testSecret = bytes.Repeat([]byte{0x5A}, 32)

func fixedClock(at time.Time) func() time.Time {
	return func() time.Time { return at }
}

// counterReader 每次读取都给出一段新字节：nonce 必须每次不同，
// 用一个固定内容的 bytes.Reader 会让两次 Issue 拿到同一个 nonce，
// 于是「两个独立会话的票据都可用」这条断言会误报重放。
type counterReader struct{ next byte }

func (r *counterReader) Read(p []byte) (int, error) {
	for index := range p {
		p[index] = r.next
		r.next++
	}
	return len(p), nil
}

func newTestPair(t *testing.T, at time.Time) (*Issuer, *Verifier) {
	t.Helper()
	issuer, err := NewIssuer(testSecret, 60*time.Second, fixedClock(at), &counterReader{next: 1})
	if err != nil {
		t.Fatalf("NewIssuer: %v", err)
	}
	verifier := NewVerifier(testSecret, fixedClock(at))
	return issuer, verifier
}

func hostClaims() Claims {
	return Claims{SessionID: "sess-1", HostDevice: "dev-host", ViewerDevice: "dev-view", Role: RoleHost}
}

func TestIssuedTokenRedeems(t *testing.T) {
	now := time.Date(2026, time.November, 26, 12, 0, 0, 0, time.UTC)
	issuer, verifier := newTestPair(t, now)

	token, claims, err := issuer.Issue(hostClaims())
	if err != nil {
		t.Fatalf("Issue: %v", err)
	}
	if claims.ExpiresAtMs != now.Add(60*time.Second).UnixMilli() {
		t.Fatalf("过期时间应为 签发时刻+TTL，实际 %d", claims.ExpiresAtMs)
	}
	if claims.Nonce == "" {
		t.Fatal("令牌必须带 nonce（一次性语义靠它，没有 nonce 就无法区分重放）")
	}
	if claims.Version != TokenVersion {
		t.Fatalf("版本号 = %d", claims.Version)
	}

	got, err := verifier.Redeem(token, RedeemRequest{SessionID: "sess-1", Role: RoleHost})
	if err != nil {
		t.Fatalf("Redeem: %v", err)
	}
	if got.SessionID != "sess-1" || got.HostDevice != "dev-host" || got.ViewerDevice != "dev-view" {
		t.Fatalf("兑换出的 claims 不对：%+v", got)
	}
}

// 伪造：签名被改一个字节就必须拒。这条是 HMAC 的全部意义 —— 没有它，
// 令牌里的 session_id 就是客户端自填字段，中继会被任意人拉进任意会话。
func TestForgedSignatureRejected(t *testing.T) {
	now := time.Date(2026, time.November, 26, 12, 0, 0, 0, time.UTC)
	issuer, verifier := newTestPair(t, now)
	token, _, err := issuer.Issue(hostClaims())
	if err != nil {
		t.Fatalf("Issue: %v", err)
	}

	parts := strings.SplitN(token, ".", 3)
	if len(parts) != 3 {
		t.Fatalf("令牌形态应为 3 段，实际 %d 段：%q", len(parts), token)
	}
	// 翻签名里的**一个比特**再重新编码：不能改 base64 末字符，因为 32 字节的
	// base64 末字符带 2 个填充位，改动可能落在被丢弃的位上（那样"伪造"其实没改到签名）。
	signature, err := base64.RawURLEncoding.DecodeString(parts[2])
	if err != nil {
		t.Fatalf("签名段不是 base64url：%v", err)
	}
	signature[len(signature)/2] ^= 0x01
	tampered := parts[0] + "." + parts[1] + "." + base64.RawURLEncoding.EncodeToString(signature)
	if _, err := verifier.Redeem(tampered, RedeemRequest{SessionID: "sess-1", Role: RoleHost}); !errors.Is(err, ErrSignature) {
		t.Fatalf("篡改签名应被拒（ErrSignature），实际 %v", err)
	}

	// 换密钥签出来的令牌同样必须拒：否则中继与信令服务器之间的密钥根本没生效。
	other, err := NewIssuer(bytes.Repeat([]byte{0x11}, 32), 60*time.Second, fixedClock(now), bytes.NewReader(make([]byte, 64)))
	if err != nil {
		t.Fatalf("NewIssuer(other): %v", err)
	}
	foreign, _, err := other.Issue(hostClaims())
	if err != nil {
		t.Fatalf("Issue(foreign): %v", err)
	}
	if _, err := verifier.Redeem(foreign, RedeemRequest{SessionID: "sess-1", Role: RoleHost}); !errors.Is(err, ErrSignature) {
		t.Fatalf("换密钥签发的令牌应被拒（ErrSignature），实际 %v", err)
	}
}

func TestExpiredTokenRejected(t *testing.T) {
	issued := time.Date(2026, time.November, 26, 12, 0, 0, 0, time.UTC)
	issuer, _ := newTestPair(t, issued)
	token, _, err := issuer.Issue(hostClaims())
	if err != nil {
		t.Fatalf("Issue: %v", err)
	}

	// 61s 之后（TTL 60s）：过期判定必须由 verifier 自己的时钟做，
	// 不能信令牌里的 exp（那是签发方写的，客户端能改不了，但时钟可能偏）。
	late := NewVerifier(testSecret, fixedClock(issued.Add(61*time.Second)))
	if _, err := late.Redeem(token, RedeemRequest{SessionID: "sess-1", Role: RoleHost}); !errors.Is(err, ErrExpired) {
		t.Fatalf("过期令牌应被拒（ErrExpired），实际 %v", err)
	}

	// 边界口径：exp 是**排他**上界（now < exp 有效），与 JWT 一致 —— 这样
	// 「有效期 60s」在日志里能直接对着 exp-iat 读出来，不需要心算 ±1ms。
	edge := NewVerifier(testSecret, fixedClock(issued.Add(60*time.Second)))
	if _, err := edge.Redeem(token, RedeemRequest{SessionID: "sess-1", Role: RoleHost}); !errors.Is(err, ErrExpired) {
		t.Fatalf("exp 当刻应判过期，实际 %v", err)
	}
	justBefore := NewVerifier(testSecret, fixedClock(issued.Add(60*time.Second-time.Millisecond)))
	if _, err := justBefore.Redeem(token, RedeemRequest{SessionID: "sess-1", Role: RoleHost}); err != nil {
		t.Fatalf("exp 前 1ms 应仍可用，实际 %v", err)
	}
}

// 重放：同一个令牌第二次兑换必须拒。这是"一次性"的全部内容。
func TestReplayedTokenRejected(t *testing.T) {
	now := time.Date(2026, time.November, 26, 12, 0, 0, 0, time.UTC)
	issuer, verifier := newTestPair(t, now)
	token, _, err := issuer.Issue(hostClaims())
	if err != nil {
		t.Fatalf("Issue: %v", err)
	}

	if _, err := verifier.Redeem(token, RedeemRequest{SessionID: "sess-1", Role: RoleHost}); err != nil {
		t.Fatalf("首次兑换应成功：%v", err)
	}
	if _, err := verifier.Redeem(token, RedeemRequest{SessionID: "sess-1", Role: RoleHost}); !errors.Is(err, ErrReplay) {
		t.Fatalf("重放应被拒（ErrReplay），实际 %v", err)
	}

	// 独立票据之间不互相影响（否则并发两个会话会莫名其妙失败）。
	other, _, err := issuer.Issue(Claims{SessionID: "sess-2", Role: RoleViewer})
	if err != nil {
		t.Fatalf("Issue(sess-2): %v", err)
	}
	if _, err := verifier.Redeem(other, RedeemRequest{SessionID: "sess-2", Role: RoleViewer}); err != nil {
		t.Fatalf("不同会话的令牌应独立可用：%v", err)
	}
}

// 跨会话挪用：令牌绑定 session_id，拿来加入另一个会话必须拒。
//
// 为什么这条单独立项：中继按 session_id 配对的，如果令牌不与 sid 绑定，
// 一次授权就等于"任意会话的门票"，而 relay 授权本来是最短命的那类凭据。
func TestCrossSessionTokenRejected(t *testing.T) {
	now := time.Date(2026, time.November, 26, 12, 0, 0, 0, time.UTC)
	issuer, verifier := newTestPair(t, now)
	token, _, err := issuer.Issue(hostClaims())
	if err != nil {
		t.Fatalf("Issue: %v", err)
	}
	if _, err := verifier.Redeem(token, RedeemRequest{SessionID: "sess-2", Role: RoleHost}); !errors.Is(err, ErrSessionMismatch) {
		t.Fatalf("跨会话挪用应被拒（ErrSessionMismatch），实际 %v", err)
	}

	// 角色同样绑定：host 票不能顶替 viewer 位（否则一个攻击者拿自己的 host 票
	// 就能占住 viewer 侧，把真正的观众挤出去）。
	if _, err := verifier.Redeem(token, RedeemRequest{SessionID: "sess-1", Role: RoleViewer}); !errors.Is(err, ErrRoleMismatch) {
		t.Fatalf("跨角色挪用应被拒（ErrRoleMismatch），实际 %v", err)
	}
}

// 代数必须原样往返：它是"新旧票"的唯一判据，一旦在编解码里被丢掉，
// 中继就会认为所有票一样新，重授权等于没做。
func TestGenerationRoundTrips(t *testing.T) {
	now := time.Date(2026, time.November, 26, 12, 0, 0, 0, time.UTC)
	issuer, verifier := newTestPair(t, now)

	for _, want := range []int64{0, 1, 7, 1 << 40} {
		claims := hostClaims()
		claims.Generation = want
		token, _, err := issuer.Issue(claims)
		if err != nil {
			t.Fatalf("Issue(gen=%d): %v", want, err)
		}
		got, err := verifier.Verify(token)
		if err != nil {
			t.Fatalf("Verify(gen=%d): %v", want, err)
		}
		if got.Generation != want {
			t.Fatalf("代数往返失真：want=%d got=%d", want, got.Generation)
		}
	}

	// 负代数视为畸形：签发方不该产出它，验证方也不接受（防止有人用 -1 绕"最小代"）。
	negative := hostClaims()
	negative.Generation = -1
	token, _, err := issuer.Issue(negative)
	if err != nil {
		t.Fatalf("Issue: %v", err)
	}
	if _, err := verifier.Verify(token); !errors.Is(err, ErrMalformed) {
		t.Fatalf("负代数应判畸形，实际 %v", err)
	}
}

func TestMalformedTokensRejected(t *testing.T) {
	now := time.Date(2026, time.November, 26, 12, 0, 0, 0, time.UTC)
	_, verifier := newTestPair(t, now)
	for _, bad := range []string{"", "abc", "nrt1.only-two", "nrt1..", "nrt2.abc.def", "nrt1.!!!.???"} {
		if _, err := verifier.Redeem(bad, RedeemRequest{SessionID: "sess-1", Role: RoleHost}); err == nil {
			t.Fatalf("畸形令牌 %q 必须被拒", bad)
		}
	}
}

// 密钥强度是安全前提：短密钥等于没有密钥。空/短/非规范编码一律在启动期拒。
func TestSecretValidation(t *testing.T) {
	if _, err := ParseSecret(nil); err == nil {
		t.Fatal("空密钥必须拒")
	}
	if _, err := ParseSecret([]byte("short")); err == nil {
		t.Fatal("短于 32 字节的密钥必须拒")
	}
	secret := bytes.Repeat([]byte{0xAB}, 32)
	if _, err := ParseSecret(secret); err != nil {
		t.Fatalf("32 字节原始密钥应可用：%v", err)
	}
	hexed := "abababababababababababababababababababababababababababababababab"
	parsed, err := ParseSecret([]byte(hexed))
	if err != nil {
		t.Fatalf("64 位 hex 密钥应可用：%v", err)
	}
	if !bytes.Equal(parsed, secret) {
		t.Fatalf("hex 解码结果不对：%x", parsed)
	}
}
