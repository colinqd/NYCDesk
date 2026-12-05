// Package main 是内建 STUN 响应器的**独立进程**（NYCD-147）：
// 只监听一个 UDP 端口，只回答 RFC 5389 Binding Request。
//
// 为什么不并进信令进程（信令已经能用 --stun-addr 开这块端口）：
//   - STUN 端口要暴露在公网（安全组放行 3478/udp），而信令入口 8443 是 TLS 门面；
//     两者分开部署，被打的入口和承载会话的入口就不是同一个进程；
//   - 打洞端口的可用性直接影响"能不能直连"，把它放在一个每 90 天要换证书、每次换证书
//     都可能重启的进程里，会让一次证书轮换变成全网打洞失败。
//
// 薄壳约束（README 四层归属表）：这里只做 flag 解析与 stun.Start/Close，没有业务判断。
package main

import (
	"context"
	"flag"
	"fmt"
	"log"
	"os"
	"os/signal"
	"syscall"

	"nycdesk/signaling/internal/stun"
)

func main() {
	addr := flag.String("addr", "0.0.0.0:3478", "STUN 监听地址（UDP；生产 0.0.0.0:3478）")
	flag.Parse()

	logger := log.New(os.Stdout, "stun ", log.LstdFlags)
	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer stop()

	server, err := stun.Start(ctx, *addr, logger.Printf)
	if err != nil {
		fmt.Fprintf(os.Stderr, "stun: 监听 %s 失败：%v\n", *addr, err)
		os.Exit(1)
	}
	alternate := "off"
	if alt := server.AlternateAddr(); alt != nil {
		alternate = alt.String()
	}
	// 这两行是部署脚本与排障的唯一锚点：客户端配置里写的是主端口，映射行为测试用它 +1。
	logger.Printf("listen=%s alternate=%s", server.Addr().String(), alternate)
	<-ctx.Done()
	_ = server.Close()
	logger.Printf("stopped")
}
