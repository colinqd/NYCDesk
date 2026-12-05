// 命令 muxd：公网 8443 入口的分流器（信令 / 会话隧道 / 中继共用一个端口）。
//
// 薄壳纪律（与 cmd/relay、cmd/signaling-* 同一条）：这里只留进程名与退出码，
// flag 解析与生命周期全在 internal/muxdcmd。
package main

import (
	"os"

	"nycdesk/ingress/internal/muxdcmd"
)

func main() {
	os.Exit(muxdcmd.Main("muxd", os.Args[1:]))
}
