// Package relaycmd 是中继进程的外壳：flag 解析 → 组 relay.Config → Run → 处理退出信号。
//
// 为什么和 app.Main 一样放在 internal 而不是 cmd/relay/main.go：薄壳纪律要求
// `cmd/*/main.go` 只留进程名与 os.Exit。flag 集合、密钥加载、信号处理这些一旦写进
// main.go，Linux 与 Windows 两个入口（或以后加的第二份）就会各长一份，然后慢慢漂移。
package relaycmd

import (
	"context"
	"flag"
	"fmt"
	"log"
	"net"
	"os"
	"os/signal"
	"syscall"
	"time"

	"nycdesk/signaling/internal/relay"
	"nycdesk/signaling/internal/relaytoken"
)

// Main 是一个中继进程的完整生命周期。返回值即退出码：0 正常，1 运行期错误，2 参数错误。
func Main(program string, argv []string) int {
	flags := flag.NewFlagSet(program, flag.ContinueOnError)
	listen := flags.String("listen", "127.0.0.1:3002", "中继监听地址（端口 0 = 随机，供测试）")
	hook := flags.String("hook-addr", "", "健康检查地址（/healthz + /metrics；空 = 不启用）")
	// 密钥只从环境变量或文件读，**不提供 --secret**：命令行会留在进程列表与
	// shell 历史里，而票据密钥等于"任意会话的入场券"。
	secretEnv := flags.String("secret-env", "NYCDESK_RELAY_SECRET",
		"保存票据 HMAC 密钥的环境变量名（必须与信令服务器一致）")
	secretFile := flags.String("secret-file", "",
		"票据密钥文件（与 --secret-env 二选一；文件优先）")
	chunkSize := flags.Int("chunk-size", 32<<10, "单次读写块大小（字节）：中继内存上限的因子")
	queueDepth := flags.Int("queue-depth", 4, "每个方向可积压的块数：慢对端在上限处被断开并计数")
	idle := flags.Duration("idle-timeout", 60*time.Second, "配对后任一方向无字节流动多久断开")
	pair := flags.Duration("pair-timeout", 10*time.Second, "鉴权后等对端的时间")
	writeTimeout := flags.Duration("write-timeout", 5*time.Second, "单块写不进对端多久判僵死")
	handshake := flags.Duration("handshake-timeout", 5*time.Second, "读前导行的预算")
	if err := flags.Parse(argv); err != nil {
		if err == flag.ErrHelp {
			return 0
		}
		return 2
	}

	secret, err := loadSecret(*secretFile, *secretEnv)
	if err != nil {
		log.Printf("%s 参数错误：%v", program, err)
		return 2
	}

	// 逐字段赋值：日志泄漏门禁会把"含 log.New 的那条语句"整体扫一遍，字面量里的
	// Secret / PairTimeout 会被当成"敏感标识符进了日志"（误报，但这样写也更清楚）。
	cfg := relay.Config{}
	cfg.Listen = *listen
	cfg.HookAddr = *hook
	cfg.Secret = secret
	cfg.ChunkSize = *chunkSize
	cfg.QueueDepth = *queueDepth
	cfg.IdleTimeout = *idle
	cfg.PairTimeout = *pair
	cfg.WriteTimeout = *writeTimeout
	cfg.HandshakeTimeout = *handshake
	cfg.Logger = log.New(os.Stdout, "", log.LstdFlags|log.LUTC)
	cfg.HookReady = func(addr net.Addr) { log.Printf("hook_ready=%s", addr.String()) }
	server, err := relay.New(cfg)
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

// loadSecret 按"文件优先、环境变量兜底"的顺序取密钥。
//
// 文件优先的理由：systemd 部署用 LoadCredential/0600 文件比环境变量更不容易被
// 同用户下的其它进程读到；两者都没配就直接失败 —— 没有"空密钥也能跑"的降级。
func loadSecret(path, envName string) ([]byte, error) {
	if path != "" {
		return relaytoken.LoadSecretFromFile(path)
	}
	if envName == "" {
		return nil, fmt.Errorf("--secret-file 与 --secret-env 至少要给一个")
	}
	return relaytoken.LoadSecretFromEnv(envName)
}
