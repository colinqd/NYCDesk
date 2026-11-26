// NYCDesk CI 违规夹具：Go 的 camelCase 配对码字段直接进日志（本文件不参与构建）。
// 用途：secret_leak_check.py --selftest 必须打印 DETECTED secret_paircode_go.go。
// 2026-11-26 复核里这是 8 种假阴性写法之一：`pairCode` 里 `C` 是大写，
// 旧的词根正则（后面只允许 `_xxx`）当场断判。
package fixture

import "log"

func LogPairCode(pairCode string) {
	log.Printf("register pair code = %s", pairCode)
}
