package registry

import (
	"context"
	"errors"
	"io"
	"math/rand"
	"strings"
	"testing"
)

// deterministicReader 返回可复现的随机字节流（固定种子），让配对码用例稳定。
func deterministicReader(seed int64) io.Reader {
	return rand.New(rand.NewSource(seed))
}

// failingReader 模拟随机源故障。
type failingReader struct{}

func (failingReader) Read([]byte) (int, error) { return 0, errors.New("随机源故障") }

func TestGeneratePairCodeIsSixDigits(t *testing.T) {
	source := deterministicReader(20260101)
	seen := make(map[PairCode]bool)
	for index := 0; index < 100; index++ {
		code, err := GeneratePairCode(source)
		if err != nil {
			t.Fatalf("GeneratePairCode 失败：%v", err)
		}
		if !ValidPairCode(code) {
			t.Fatalf("生成了非法配对码：%q", code)
		}
		seen[code] = true
	}
	if len(seen) < 90 {
		t.Fatalf("100 次生成只得到 %d 个不同值，随机性可疑", len(seen))
	}
}

func TestGeneratePairCodeRejectsNilReader(t *testing.T) {
	if _, err := GeneratePairCode(nil); err == nil {
		t.Fatal("nil 随机源必须报错")
	}
}

func TestGeneratePairCodeReportsReaderError(t *testing.T) {
	if _, err := GeneratePairCode(failingReader{}); err == nil {
		t.Fatal("随机源读取失败必须向上报错")
	}
}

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

func TestPairCodeIsNotReusedAfterLookup(t *testing.T) {
	reg, _ := newTestRegistry(t, nil)
	reply := registerDevice(t, reg, "dev-a")
	if _, err := reg.Lookup(context.Background(), LookupRequest{Code: reply.PairCode, RemoteAddr: "203.0.113.101:9000"}); err != nil {
		t.Fatalf("首次查询失败：%v", err)
	}
	// 再次注册同一设备应拿到不同的码（不会复用已消费的码）
	again := registerDevice(t, reg, "dev-a")
	if again.PairCode == reply.PairCode {
		t.Fatalf("已消费的配对码不应被复用：%q", again.PairCode)
	}
	assertPairCodeInvalid(t, reg, reply.PairCode, "已消费的码")
}
