// 命令 relay：中继服务进程入口。
//
// 薄壳纪律（与 cmd/signaling-* 同一条）：这里不做任何解析/判断，flag 与生命周期全在
// relaycmd.Main。中继与信令共用同一个 Go 模块，是为了让票据的签发与校验只有
// 一份实现（relaytoken）—— 两个模块各写一遍等于把"签名一致"变成人工约定。
package main

import (
	"os"

	"nycdesk/signaling/internal/relaycmd"
)

func main() {
	os.Exit(relaycmd.Main("relay", os.Args[1:]))
}
