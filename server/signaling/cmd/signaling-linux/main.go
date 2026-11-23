// 命令 signaling-linux：Linux 侧信令进程入口。
//
// 与 signaling-windows 的唯一区别是进程名与日志前缀 —— 这是有意的：信令核心本身与平台
// 无关（`GOOS=linux GOARCH=amd64 go build ./cmd/signaling-linux` 可直接验证 ELF 产物），
// 两个入口分开放只是为了让部署脚本/服务单元各取所需。逻辑仍然只有一份（app.Main）。
package main

import (
	"os"

	"nycdesk/signaling/internal/app"
)

func main() {
	os.Exit(app.Main("signaling-linux", os.Args[1:]))
}
