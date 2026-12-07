// 命令 nycdesk-upgrade：部署包自带的升级工具。判定逻辑全在 internal/upgradecmd。
//
// 与 signtool / manifesttool 的关系：signtool 是"拿信令服务练手"的调试客户端，
// manifesttool 是**离线**签发工具（私钥在签发机上）；本命令跑在服务器上、以 root
// 执行、会动二进制与 systemd 单元，所以它是单独一个命令，权限模型与那两者不同。
package main

import (
	"os"

	"nycdesk/signaling/internal/upgradecmd"
	"nycdesk/signaling/internal/versionflag"
)

// version 由构建脚本用 -X main.version 注入。工具自己也必须有版本号：排查现场时第一个
// 要问的正是"这个 nycdesk-upgrade 是哪个版本"（三个服务二进制早就有 --version 了）。
var version = "dev"

func main() {
	if code, handled := versionflag.Handle("nycdesk-upgrade", version, os.Args[1:]); handled {
		os.Exit(code)
	}
	os.Exit(upgradecmd.Main("nycdesk-upgrade", os.Args[1:]))
}
