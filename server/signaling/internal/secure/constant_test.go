package secure

import (
	"bytes"
	"strings"
	"testing"
)

// 常量时间比较的测试策略：**不断言时序**。
//
// 时序断言（"两次比较耗时差 < X ns"）在 CI 上必然 flaky：GC、调度、CPU 频率都会
// 把差异淹没。所以这里测的是**行为等价**：ConstantTimeEqual* 对任何输入都必须
// 返回与 `bytes.Equal` 相同的结论——只要等价性成立，实现就不可能"漏比某些字节"
// （例如把 64 字节的比较截断成前 16 字节）。实现本身用不用 subtle，由代码评审 +
// 这一层的等价性共同保证。

func TestConstantTimeEqualBytesAgreesWithBytesEqual(t *testing.T) {
	cases := []struct {
		name  string
		left  []byte
		right []byte
	}{
		{name: "相同内容", left: []byte("0123456789abcdef"), right: []byte("0123456789abcdef")},
		{name: "最后一位不同", left: []byte("0123456789abcdef"), right: []byte("0123456789abcdee")},
		{name: "第一位不同", left: []byte("0123456789abcdef"), right: []byte("1123456789abcdef")},
		{name: "左边为空", left: nil, right: []byte("x")},
		{name: "两边为空", left: nil, right: []byte{}},
		{name: "长度前缀相同但更短", left: []byte("0123456789"), right: []byte("0123456789abcdef")},
		{name: "含零字节", left: []byte{0x00, 0x01, 0x00}, right: []byte{0x00, 0x01, 0x00}},
		{name: "含零字节但不同", left: []byte{0x00, 0x01, 0x00}, right: []byte{0x00, 0x01, 0x01}},
	}
	for _, tc := range cases {
		tc := tc
		t.Run(tc.name, func(t *testing.T) {
			got := ConstantTimeEqualBytes(tc.left, tc.right)
			want := bytes.Equal(tc.left, tc.right)
			if got != want {
				t.Fatalf("ConstantTimeEqualBytes=%v，期望与 bytes.Equal 一致=%v", got, want)
			}
		})
	}
}

func TestConstantTimeEqualStringHandlesNonASCIIBytes(t *testing.T) {
	// 配对码是 ASCII 数字，但"按字节比较"这件事必须成立：多字节字符如果被
	// 按 rune 比较，两个不同的串可能在某个前缀之后被判定相等。
	if ConstantTimeEqualString("配对码", "配对码") != true {
		t.Fatal("相同的中文串应判定相等")
	}
	if ConstantTimeEqualString("配对码", "配对吗") != false {
		t.Fatal("不同的中文字符串应判定不相等（按字节比较）")
	}
	if ConstantTimeEqualString("", "") != true {
		t.Fatal("两个空串应判定相等")
	}
}

func TestConstantTimeEqualHexIsCaseInsensitive(t *testing.T) {
	lower := strings.Repeat("ab", 32)
	upper := strings.ToUpper(lower)
	if !ConstantTimeEqualHex(lower, upper) {
		t.Fatal("hex 比较应大小写不敏感（pin 的写法不能影响判定）")
	}
	if ConstantTimeEqualHex(lower, strings.Repeat("ac", 32)) {
		t.Fatal("内容不同的 hex 不应判定相等")
	}
	if ConstantTimeEqualHex("zz", "zz") {
		t.Fatal("非法 hex 必须判定不相等（不能因为两边都解不出来就放行）")
	}
	// 长短不同的 hex 解码后长度不同 → 不等（长度不是秘密，可以直接早退）。
	if ConstantTimeEqualHex("ab", "abcd") {
		t.Fatal("不同长度的 hex 不应判定相等")
	}
}
