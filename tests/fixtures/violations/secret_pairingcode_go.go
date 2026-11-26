// NYCDesk CI 违规夹具：Go 的 `pairingCode`（词根 + 驼峰后缀）直接进日志。
// 用途：secret_leak_check.py --selftest 必须打印 DETECTED secret_pairingcode_go.go。
// 旧实现在 `pairing` 之后遇到大写 `C` 就断判，必须靠「驼峰段」匹配才能抓到。
package fixture

import "log"

func LogPairingCode(pairingCode string) {
	log.Printf("register code = %s", pairingCode)
}
