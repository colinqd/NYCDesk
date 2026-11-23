// 命令 signaling-windows：Windows 侧信令进程入口。
//
// 薄壳纪律：这里不做任何解析/判断，flag 与生命周期全在 app.Main（Windows 与 Linux
// 两个入口只差进程名，逻辑重复一份就是复制门禁要罚的结构级复制）。
package main

import (
	"os"

	"nycdesk/signaling/internal/app"
)

func main() {
	os.Exit(app.Main("signaling-windows", os.Args[1:]))
}
