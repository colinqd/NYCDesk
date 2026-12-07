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

// rawFlags 是 flag 的落点。用 StringVar/DurationVar 集中绑定而不是每个 flag 一个局部变量
// （与 cmd/relay 那份薄壳同样的写法会被复制门禁判成重复：两边都是同一串 `x := flags.String(...)`）。
type rawFlags struct {
	listen     string
	signaling  string
	tunnel     string
	sniPrefix  string
	relay      string
	upgradeDir string
	sniff      time.Duration
	dial       time.Duration
}

// parse 绑定并解析 flag。返回值 code>=0 表示"直接用它退出"（--help 是 0，参数错是 2）。
func parse(program string, argv []string) (rawFlags, int) {
	var raw rawFlags
	fs := flag.NewFlagSet(program, flag.ContinueOnError)
	fs.StringVar(&raw.listen, "listen", "0.0.0.0:8443", "公网入口监听地址")
	fs.StringVar(&raw.signaling, "signaling", "127.0.0.1:9443", "信令后端地址")
	fs.StringVar(&raw.tunnel, "tunnel", "", "会话隧道后端地址（空 = 本入口不提供隧道，TLS 一律送信令）")
	fs.StringVar(&raw.sniPrefix, "sni-prefix", "",
		"判给会话隧道的 SNI 前缀（配了 -tunnel 就必须给；线上是 nycdesk-tunnel.）")
	fs.StringVar(&raw.relay, "relay", "", "中继后端地址（空 = 中继流量在入口处被拒，留一行 reason）")
	fs.StringVar(&raw.upgradeDir, "upgrade-dir", "",
		"升级清单与产物的静态目录（空 = 不托管；配了就以 /upgrade/<file> 提供，仅 GET）")
	fs.DurationVar(&raw.sniff, "sniff-timeout", 10*time.Second, "等首字节/ClientHello 的预算")
	fs.DurationVar(&raw.dial, "dial-timeout", 5*time.Second, "连后端的超时")
	if err := fs.Parse(argv); err != nil {
		if err == flag.ErrHelp {
			return raw, 0
		}
		return raw, 2
	}
	return raw, -1
}

// Main 返回进程退出码：0 正常，1 运行期错误，2 参数错误。
func Main(program string, argv []string) int {
	raw, code := parse(program, argv)
	if code >= 0 {
		return code
	}
	server, err := muxd.New(muxd.Config{
		Listen:       raw.listen,
		Signaling:    raw.signaling,
		Tunnel:       raw.tunnel,
		SNIPrefix:    raw.sniPrefix,
		Relay:        raw.relay,
		UpgradeDir:   raw.upgradeDir,
		SniffTimeout: raw.sniff,
		DialTimeout:  raw.dial,
		Logger:       log.New(os.Stdout, "", log.LstdFlags|log.LUTC),
	})
	if err != nil {
		log.Printf("%s 启动失败：%v", program, err)
		return 1
	}
	// 停机审计：入口是公网唯一入口，一次重启会断掉所有在飞的会话，所以"谁在什么时候
	// 让它停过一次"（哪个信号）必须自己留一行 —— systemd 的 Stopping 只说明有人发了
	// stop，不说明进程收到了哪个信号，而 SIGINT 通常意味着有人在手工调试它。
	//
	// 这里不用 signal.NotifyContext：Run 需要的是"停止 accept，但不踢已在飞的连接"，
	// 而那个取消动作由一个显式 goroutine 触发，日志与行为在同一处，读起来才是一条线。
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	signals := make(chan os.Signal, 1)
	signal.Notify(signals, os.Interrupt, syscall.SIGTERM)
	defer signal.Stop(signals)
	go func() {
		select {
		case received := <-signals:
			log.Printf("event=muxd_signal signal=%s action=stop_accepting", received.String())
			cancel()
		case <-ctx.Done():
		}
	}()
	if err := server.Run(ctx); err != nil {
		log.Printf("%s 运行失败：%v", program, err)
		return 1
	}
	return 0
}
