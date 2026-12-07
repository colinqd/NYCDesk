// 命令 signaling-linux：Linux 侧信令进程入口。
//
// 与 signaling-windows 的唯一区别是进程名与日志前缀 —— 这是有意的：信令核心本身与平台
// 无关（`GOOS=linux GOARCH=amd64 go build ./cmd/signaling-linux` 可直接验证 ELF 产物），
// 两个入口分开放只是为了让部署脚本/服务单元各取所需。逻辑仍然只有一份（app.Main）。
package main

import (
	"os"

	"nycdesk/signaling/internal/app"
	"nycdesk/signaling/internal/versionflag"
)

// version 由构建脚本用 -X main.version 注入（tools/deploy/aws-ubuntu22/build-deploy.sh
// 从仓库根 VERSION 读）。默认值 "dev" 是**刻意不可升级**的：升级工具要求 semver，
// 手工 go build 出来的二进制会得到 unversioned_component 而不是"看起来是 0.0.0"。
var version = "dev"

func main() {
	if code, handled := versionflag.Handle("signaling-linux", version, os.Args[1:]); handled {
		os.Exit(code)
	}
	os.Exit(app.Main("signaling-linux", os.Args[1:]))
}
