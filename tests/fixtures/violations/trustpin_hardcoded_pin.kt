// NYCDesk CI 违规夹具：生产代码里硬编码服务端 pin（本文件不参与构建）。
// 用途：python tools/ci/runall.py --selftest / trust_pin_check.py --selftest 必须打印 DETECTED。
// 命中形态：常量名 DEFAULT_PIN_HEX（被禁标识符）+ 64 位 hex 字面量。

package net

// 这就是 W1.5 从 TlsPin.kt 里删掉的那种写法：把部署 pin 编译进客户端。
// 它看起来"只是兜底"，实际让 pin 校验形同虚设——攻击者不需要中间 CA 私钥。
const val DEFAULT_PIN_HEX: String =
    "c4086715c4d1ebb1570bc104892f94b8ba0fddd517b9b2655186a94ab303b559"

// 改名绕过也要被抓到：只有字面量、没有常量名时同样应当命中。
const val kSignalingIssuer = "0906b9b6fd93543738006f4b79fd8db9f00f6aaca1e9491716f68e2ff7ffe806"
