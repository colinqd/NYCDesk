// Package jsonwriter 把字符串按「签名契约」的写法写进 strings.Builder：
// 只有 " \ 与控制字符需要转义，其余原样输出 UTF-8。
//
// 为什么单独一个包：pin manifest 与升级 manifest 的规范化器各写一份转义逻辑时，
// 两边只要有一处少转一个字符，同一份内容就会算出两段不同的被签字节 —— 而症状是
// "这个字段里带引号时偶尔验签失败"。这类分歧不会在评审里被发现，只会被现场撞到。
package jsonwriter

import "strings"

// String 写一个 JSON 字符串字面量（含两侧引号）。
func String(out *strings.Builder, text string) {
	out.WriteByte('"')
	for _, ch := range text {
		switch {
		case ch == '"':
			out.WriteString(`\"`)
		case ch == '\\':
			out.WriteString(`\\`)
		case ch < 0x20:
			out.WriteString(`\u00`)
			out.WriteByte("0123456789abcdef"[ch>>4])
			out.WriteByte("0123456789abcdef"[ch&0x0f])
		default:
			out.WriteRune(ch)
		}
	}
	out.WriteByte('"')
}
