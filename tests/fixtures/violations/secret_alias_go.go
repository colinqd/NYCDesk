// NYCDesk CI 违规夹具：把敏感值先赋给短别名再打日志（本文件不参与构建）。
// 用途：secret_leak_check.py --selftest 必须打印 DETECTED secret_alias_go.go。
// 复核原文的写法就是一行两条语句：`c := pairingCode; log.Printf("c = %s", c)`。
package fixture

import "log"

func LogAliasedPairingCode(pairingCode string) {
	c := pairingCode; log.Printf("c = %s", c)
}
