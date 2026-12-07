// 命令 muxd：公网 8443 入口的分流器（信令 / 会话隧道 / 中继共用一个端口）。
//
// 薄壳纪律（与 cmd/relay、cmd/signaling-* 同一条）：这里只留进程名与退出码，
// flag 解析与生命周期全在 internal/muxdcmd。
package main

import (
	"fmt"
	"os"

	"nycdesk/ingress/internal/muxdcmd"
)

// version 由构建脚本用 -X main.version 注入；"dev" 表示手工构建（升级工具会拒绝它）。
var version = "dev"

func main() {
	// 版本必须在参数非法、配置缺失时也能回答：升级工具正是在服务可能已经装坏的
	// 场景下来问它。所以这一种参数在交给 muxdcmd 之前先拦掉。
	if len(os.Args) == 2 && (os.Args[1] == "--version" || os.Args[1] == "-version") {
		fmt.Printf("muxd %s\n", version)
		return
	}
	os.Exit(muxdcmd.Main("muxd", os.Args[1:]))
}
