// Package muxdcmd 是入口分流进程的壳：flag → Config → Run → 退出信号。
//
// 为什么与 internal/muxd 分开：flag 集合与信号处理一旦写进 main.go，第二个入口
// （比如以后加一个带 hook 的变体）就会各长一份，然后慢慢漂移。
package muxdcmd

import (
	"context"
	"flag"
	"log"
	"os"
	"os/signal"
	"syscall"
	"time"

	"nycdesk/ingress/internal/muxd"
)

// Main 返回进程退出码：0 正常，1 运行期错误，2 参数错误。
func Main(program string, argv []string) int {
	flags := flag.NewFlagSet(program, flag.ContinueOnError)
	listen := flags.String("listen", "0.0.0.0:8443", "公网入口监听地址")
	signaling := flags.String("signaling", "127.0.0.1:9443", "信令后端地址")
	tunnel := flags.String("tunnel", "", "会话隧道后端地址（空 = 本入口不提供隧道，TLS 一律送信令）")
	sniPrefix := flags.String("sni-prefix", "",
		"判给会话隧道的 SNI 前缀（配了 -tunnel 就必须给；线上是 nycdesk-tunnel.）")
	relay := flags.String("relay", "", "中继后端地址（空 = 中继流量在入口处被拒，留一行 reason）")
	sniff := flags.Duration("sniff-timeout", 10*time.Second, "等首字节/ClientHello 的预算")
	dial := flags.Duration("dial-timeout", 5*time.Second, "连后端的超时")
	if err := flags.Parse(argv); err != nil {
		if err == flag.ErrHelp {
			return 0
		}
		return 2
	}
	cfg := muxd.Config{
		Listen:       *listen,
		Signaling:    *signaling,
		Tunnel:       *tunnel,
		SNIPrefix:    *sniPrefix,
		Relay:        *relay,
		SniffTimeout: *sniff,
		DialTimeout:  *dial,
		Logger:       log.New(os.Stdout, "", log.LstdFlags|log.LUTC),
	}
	server, err := muxd.New(cfg)
	if err != nil {
		log.Printf("%s 启动失败：%v", program, err)
		return 1
	}
	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer stop()
	if err := server.Run(ctx); err != nil {
		log.Printf("%s 运行失败：%v", program, err)
		return 1
	}
	return 0
}
