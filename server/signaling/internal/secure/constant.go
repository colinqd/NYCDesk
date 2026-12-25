// Package secure 收拢信令侧的密码学**胶水**与安全原语：常量时间比较、SPKI 指纹、
// 客户端证书固定（pinning）、开发证书。
//
// 为什么单独成包，而不是塞进 registry / app：
//   - 这些函数是纯逻辑，能脱离网络单测；一旦放进有监听器/goroutine 的包里，
//     边界条件（空输入、长度不等、窗口回绕、pin 轮换）就再也测不全；
//   - registry 只回答业务问题（这个配对码还能用吗），本包只回答原语问题
//     （两段字节是否相等、这个公钥是否被固定），两者正交，混在一起会让
//     「改一个限流参数」也需要理解 X.509。
//
// 本包**不**做任何自研密码学：只调用标准库（crypto/subtle、crypto/sha256、crypto/tls、crypto/x509）。
// SRP-6a / PAKE 属于 P1-4（客户端侧 C++ 层），不在本包范围内——本包只保证
// 「信令服务器这一跳」的机密性与对端身份。
package secure

import (
	"crypto/subtle"
)

// ConstantTimeEqualBytes 常量时间比较两段字节。
//
// 唯一允许提前返回的分支是**长度不等**：被比较的对象（配对码 6 位、SPKI 摘要 32 字节）
// 长度是公开常量，泄漏长度不泄漏内容；而长度相等之后逐字节比较必须走
// subtle.ConstantTimeCompare，否则 `a == b` 的短路求值会给出「前几位对了」的时序信号。
func ConstantTimeEqualBytes(a, b []byte) bool {
	if len(a) != len(b) {
		return false
	}
	return subtle.ConstantTimeCompare(a, b) == 1
}

// ConstantTimeEqualString 常量时间比较两个字符串（按字节，不做 Unicode 归一化）。
//
// 配对码是 ASCII 数字、pin 是 ASCII hex，因此按字节比较是正确语义。
func ConstantTimeEqualString(a, b string) bool {
	return ConstantTimeEqualBytes([]byte(a), []byte(b))
}
