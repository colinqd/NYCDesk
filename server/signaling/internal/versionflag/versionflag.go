// Package versionflag 让部署的二进制能回答"我是哪个版本"。
//
// 为什么不走各命令自己的 flag 解析：signaling / relay 的 flag 表在 internal/app 与
// internal/relaycmd 里，与服务运行参数混在一起；而版本必须**在没有配置文件、没有证书、
// 甚至参数非法时也能回答** —— 升级工具正是在"服务可能已经装坏"的场景下问它。
// 所以薄壳在最外层先拦这一种参数，其余参数原样交给服务自身。
package versionflag

import "fmt"

// Handle 在参数恰好是 --version / -version 时打印一行并返回 handled=true。
func Handle(name, version string, args []string) (code int, handled bool) {
	if len(args) != 1 {
		return 0, false
	}
	if args[0] != "--version" && args[0] != "-version" {
		return 0, false
	}
	fmt.Printf("%s %s\n", name, version)
	return 0, true
}
