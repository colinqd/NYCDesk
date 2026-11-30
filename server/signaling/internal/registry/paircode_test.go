package registry

import (
	"errors"
	"io"
	"math/rand"
	"strings"
	"testing"
)

// deterministicReader 返回可复现的随机字节流（固定种子），让中继令牌用例稳定。
func deterministicReader(seed int64) io.Reader {
	return rand.New(rand.NewSource(seed))
}

// failingReader 模拟随机源故障。
type failingReader struct{}

func (failingReader) Read([]byte) (int, error) { return 0, errors.New("随机源故障") }

func TestValidPairCodeBoundaries(t *testing.T) {
	cases := []struct {
		code PairCode
		want bool
	}{
		{"000000", true},
		{"999999", true},
		{"123456", true},
		{"12345", false},   // 位数不足
		{"1234567", false}, // 位数过多
		{"12a456", false},  // 非数字
		{"", false},
		{"-12345", false},
	}
	for _, item := range cases {
		if got := ValidPairCode(item.code); got != item.want {
			t.Fatalf("ValidPairCode(%q) = %v，期望 %v", item.code, got, item.want)
		}
	}
}

func TestRelayTokenIsHex32(t *testing.T) {
	token, err := relayToken(deterministicReader(7))
	if err != nil {
		t.Fatalf("relayToken 失败：%v", err)
	}
	if len(token) != 32 {
		t.Fatalf("令牌长度应为 32，实际 %d（%q）", len(token), token)
	}
	for _, char := range token {
		if !strings.ContainsRune("0123456789abcdef", char) {
			t.Fatalf("令牌含非十六进制字符：%q", token)
		}
	}
	if _, err := relayToken(failingReader{}); err == nil {
		t.Fatal("随机源失败时 relayToken 必须报错")
	}
}
