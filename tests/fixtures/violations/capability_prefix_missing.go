// 夹具：capability_prefixes 缺少 tls:（模拟生成物漏前缀）。
// 期望：contract_check.py 的 capability_prefixes 判红。

package protocol

var CapabilityPrefixes = [4]string{"role:", "codec:", "render:", "input:"}
