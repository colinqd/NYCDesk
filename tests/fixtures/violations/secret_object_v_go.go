// NYCDesk CI 违规夹具：`%v` 转储整条消息（本文件不参与构建）。
// 用途：secret_leak_check.py --selftest 必须打印 DETECTED secret_object_v_go.go。
// 连 "pubkey" 三个字都在格式串里，被 strip_noise 抹掉，只能靠「参数像整条消息」判定。
package fixture

import "log"

type LookupReply struct {
	PubKey []byte
}

func LogPubKeyDump(reply LookupReply) {
	log.Printf("pubkey = %v", reply)
}
