// NYCDesk CI 违规夹具：`%+v` 整对象转储（本文件不参与构建）。
// 用途：secret_leak_check.py --selftest 必须打印 DETECTED secret_struct_dump_go.go。
// 这类写法一个敏感字段名都看不见（都在 %+v 里），但打出来的是整条消息（含 pub_key / 配对码）。
package fixture

import "log"

type RegisterReply struct {
	PairCode string
	PubKey   []byte
}

func LogReplyDump(reply RegisterReply) {
	log.Printf("reply = %+v", reply)
}
