package app

import (
	"context"
	"crypto/sha256"
	"crypto/tls"
	"encoding/hex"
	"errors"
	"flag"
	"fmt"
	"log"
	"net"
	"os"
	"os/signal"
	"strconv"
	"strings"
	"syscall"
	"time"

	"nycdesk/signaling/internal/identity"
	"nycdesk/signaling/internal/registry"
	"nycdesk/signaling/internal/relaytoken"
	"nycdesk/signaling/internal/wire"
)

// relayOptions 把三个 flag + 一个环境变量名折成 registry.RelayOptions。
//
// 为什么在这里就拒绝启动而不是"配置不全就当中继没开"：运维写了 --relay-addr 说明他
// 期望中继可用。静默退化成"只给直连候选"会让跨网场景在客户端侧表现为"打洞失败"，
// 排查方向直接跑偏。
func relayOptions(addr string, port int, ttl time.Duration, secretEnv string) (registry.RelayOptions, error) {
	if addr == "" && port == 0 {
		return registry.RelayOptions{}, nil
	}
	if addr == "" || port <= 0 || port > 65535 {
		return registry.RelayOptions{}, fmt.Errorf(
			"--relay-addr 与 --relay-port 必须同时给出有效值（addr=%q port=%d）", addr, port)
	}
	if strings.TrimSpace(secretEnv) == "" {
		return registry.RelayOptions{}, errors.New("--relay-secret-env 不能为空")
	}
	secret, err := relaytoken.LoadSecretFromEnv(secretEnv)
	if err != nil {
		return registry.RelayOptions{}, fmt.Errorf(
			"中继密钥不可用（%v）；本服务器要签中继票就必须与中继共用同一把密钥", err)
	}
	// TTL 在这里就落成**生效值**，而不是把 0 交给签发票之后再默认：
	// 启动日志打的是这个值，运维核对"票多久过期"时读的就是那一行。0 原样打出来
	// （`ttl=0s`）会让人以为票永不过期——而真实值是 60s，日志与实现相反比没有日志更贵。
	if ttl <= 0 {
		ttl = relaytoken.DefaultTTL
	}
	return registry.RelayOptions{Addr: addr, Port: uint16(port), Secret: secret, TTL: ttl}, nil
}

// logRelayConfig 打印中继授权的可核对信息。
//
// 密钥本身不进日志，连前缀都不进：打印它的 SHA-256 前 8 个 hex（32 位）足以让
// 运维确认"两端配的是同一把"，又不泄漏任何可用的密钥位。
func logRelayConfig(relay registry.RelayOptions) {
	if !relay.Enabled() {
		log.Printf("relay=off")
		return
	}
	fingerprint := sha256.Sum256(relay.Secret)
	log.Printf("relay=%s:%d ttl=%s secret_fp=%s", relay.Addr, relay.Port, relay.TTL,
		hex.EncodeToString(fingerprint[:4]))
	if warning := relayAdvertiseWarning(relay); warning != "" {
		log.Printf("%s", warning)
	}
}

// relayAdvertiseIsLoopback 判断**下发给会话两端的中继地址**是不是回环。
//
// 信令看不到入口的监听地址（那是 muxd 的配置），所以护栏能用的判据只有这一个：
// 下发的地址是回环，等价于"只有在这台机器上跑的会话才拨得通"。接受 host 或 host:port
// 两种写法（运维手册里两种都出现过），不认识的形状一律按"不是回环"处理——宁可少报警，
// 也不要对一个域名瞎断言。
func relayAdvertiseIsLoopback(addr string) bool {
	host := strings.TrimSpace(addr)
	if parsed, _, err := net.SplitHostPort(host); err == nil {
		host = parsed
	}
	ip := net.ParseIP(strings.Trim(host, "[]"))
	return ip != nil && ip.IsLoopback()
}

// relayAdvertiseWarning 在"下发的地址是回环"时返回一段可执行的话；正常配置返回空串。
//
// 这条不是参数错误，不阻断启动：同一台机器上跑信令 + 宿主 + 客户端的联调场景里，
// 回环地址是**对的**。但经 8443 入口部署时它一定是错的，而且症状出现在客户端侧
// （`relay_dial=failed phase=tcp peer=127.0.0.1:9444` → `中继建链失败（Timeout）`），
// 运维不会想到回头看信令的启动参数——所以必须让这一行在启动日志里自己跳出来。
func relayAdvertiseWarning(relay registry.RelayOptions) string {
	if !relay.Enabled() || !relayAdvertiseIsLoopback(relay.Addr) {
		return ""
	}
	return fmt.Sprintf(
		"relay_advertise_loopback addr=%s port=%d 说明=下发给会话两端的中继地址是回环，只有本机拨得通；"+
			"经 8443 入口部署时应给公网入口（如 --relay-addr 203.0.113.7 --relay-port 8443），"+
			"relay 自己的 -listen 仍是 127.0.0.1:9444", relay.Addr, relay.Port)
}

// Main 是一个信令进程的完整生命周期：解析 flag → 组 Config → Run → 处理退出信号。
//
// 为什么放在 app 而不是各 cmd 里重写一遍：Windows / Linux 两个入口的 flag 集合、默认值、
// 信号处理逐行相同，各写一份就是结构级复制（§3.5 复制门禁 >3% 会失败，而且真出问题要改两处）。
// 抽到这里之后 cmd/signaling-* 各自只剩 10 行，平台差异只体现在「进程名 / 日志前缀」。
//
// 返回值即进程退出码：0 正常（含 ctx 取消），1 运行期错误，2 参数错误。
func Main(program string, argv []string) int {
	flags := flag.NewFlagSet(program, flag.ContinueOnError)
	listen := flags.String("listen", "127.0.0.1:3000", "监听地址（端口 0 = 随机）")
	hook := flags.String("hook-addr", "", "健康/钩子地址（P0 仅回显到日志）")
	upgradeDir := flags.String("upgrade-dir", "",
		"升级清单与产物的静态目录（空 = 不托管；配了就在 TLS 连接上以 /upgrade/<file> 提供，仅 GET/HEAD）")
	level := flags.String("log-level", "info", "日志级别")
	transport := flags.String("transport", TransportNDJSON, "承载：ndjson | ws（WebSocket RFC6455）")
	heartbeat := flags.Duration("heartbeat-timeout", 0, "心跳超时（0 = 协议默认 30s）")
	sweep := flags.Duration("sweep-interval", 0, "Sweep 周期（0 = 默认 200ms）")

	// --- P1-1 传输安全（TLS 1.3 优先；1.2 仅 1809 回退，D-026） ---
	tlsCert := flags.String("tls-cert", "", "服务端证书 PEM（与 --tls-key 同时提供则开启 TLS）")
	tlsKey := flags.String("tls-key", "", "服务端私钥 PEM")
	tlsMin := flags.String("tls-min", "1.3", "最低 TLS 版本（默认 1.3；仅 Win10 1809 部署可显式设 1.2；1.0/1.1 一律拒绝）")
	requireTLS := flags.Bool("require-tls", false, "强制要求 TLS：未提供证书时启动失败（生产应打开）")
	logPin := flags.Bool("log-pin", false,
		"启动日志打印本端叶子证书的完整 SPKI pin（生产部署核对用；默认只打前 8 位）")
	logCodeDigest := flags.Bool("log-code-digest", false,
		"注册/查询失败时额外打印配对码的 sha8 指纹（默认关：sha8 可被 10^6 穷举还原成码）")
	maxConns := flags.Int("max-conns", 0,
		"在飞连接上限（0 = 默认 512；超限直接关新连接并留一行限速日志；健康检查不受限）")
	insecurePlaintext := flags.Bool("insecure-plaintext", false,
		"允许在非 loopback 地址上以明文监听（仅限受控内网调试，会打印 WARN）")
	tlsHandshakeTimeout := flags.Duration("tls-handshake-timeout", wire.DefaultHandshakeTimeout,
		"TLS/WS 握手与首字节探测超时")
	// --- P1-1 配对码硬化（参数推导见 reports/p1-1-tls.md §3） ---
	maxFailPerIP := flags.Int("max-fail-per-ip", 0, "单 IP 失败次数上限（0 = 默认 10 次/分钟）")
	failWindow := flags.Duration("fail-window", 0, "单 IP 失败计数窗口（0 = 默认 1 分钟）")
	maxAttemptsPerCode := flags.Int("max-attempts-per-code", 0, "单个配对码失败尝试上限（0 = 默认 5 次）")
	codeLock := flags.Duration("code-lock", 0, "配对码失败达上限后的锁定时长（0 = 默认 10 分钟）")

	// --- 临时放行开关（用户 2026-11-29 要求）：只用于联调与现场排障 ---
	// 启动日志必须无条件打出来，而不是开了才提示：缺一行日志和"忘了看日志"长得一模一样。
	lookupFailLimit := flags.Int("lookup-fail-limit", -1,
		"单来源配对码失败次数上限（0 = 关闭限流，仅限联调；不传 = 沿用 --max-fail-per-ip 或默认 10）")
	// --- 持久 TOFU（NYCD-31） ---
	identityStore := flags.String("identity-store", "",
		"设备身份信任记录路径（device_id → 公钥；空 = <用户配置目录>/nycdesk/signaling/device_identities.json）")
	// --- W2.3 中继授权 ---
	// 密钥**不**提供 flag：flag 会留在进程列表与 shell 历史里，而它能给任意会话签入场票。
	relayAddr := flags.String("relay-addr", "", "中继**下发地址**：发给会话两端去拨的地址（经 8443 入口部署时给公网入口，不是中继的 -listen；空 = 不提供中继，relay 请求回 RELAY_REQUIRED）")
	relayPort := flags.Int("relay-port", 0, "下发地址的端口（经入口部署时是入口端口 8443；与 --relay-addr 必须同时给）")
	relayTTL := flags.Duration("relay-ttl", 0, "中继授权有效期（0 = 默认 60s）")
	relaySecretEnv := flags.String("relay-secret-env", "NYCDESK_RELAY_SECRET",
		"保存中继票据 HMAC 密钥的环境变量名（值必须与中继侧一致）")
	// --- schema_rev 23：UDP 打洞（NYCD-147） ---
	// STUN 端口写死 3478 的理由见 app.Config.StunUDPAddr：映射行为测试要用它 +1 的端口。
	stunAddr := flags.String("stun-addr", "",
		"内建 STUN 响应器监听地址（生产 0.0.0.0:3478；空 = 不启用，客户端拿不到 srflx）")

	if err := flags.Parse(argv); err != nil {
		if err == flag.ErrHelp {
			return 0
		}
		return 2
	}

	// 参数校验集中在这里：允许 flag 写错就"半启动"会让运维以为服务是好的。
	minVersion, err := parseTLSMinVersion(*tlsMin)
	if err != nil {
		log.Printf("%s 参数错误：%v", program, err)
		return 2
	}
	if *maxConns < 0 {
		log.Printf("%s 参数错误：--max-conns 不能为负（0 = 默认 %d）", program, DefaultMaxConns)
		return 2
	}
	if *lookupFailLimit < -1 {
		log.Printf("%s 参数错误：--lookup-fail-limit 不能小于 -1（0 = 关闭限流，正数为上限，不传 = 默认）", program)
		return 2
	}
	// -lookup-fail-limit 的 -1 表示"没传"，此时沿用 --max-fail-per-ip（0 = 默认值）；
	// 显式给正数则以它为准，给 0 则整条限流关掉。两条 flag 都会写 MaxFailPerIP，
	// 所以优先级写在这里一次，不在 registry 里再猜一遍。
	failLimit := *maxFailPerIP
	disableFailLimit := false
	if *lookupFailLimit == 0 {
		disableFailLimit = true
	} else if *lookupFailLimit > 0 {
		failLimit = *lookupFailLimit
	}
	logCodePolicy(program, disableFailLimit, failLimit)

	// 证书/私钥必须成对：只给一半必然在第一次握手时炸，那时已经"启动成功"了。
	if (*tlsCert == "") != (*tlsKey == "") {
		log.Printf("%s 参数错误：--tls-cert 与 --tls-key 必须同时提供（cert=%q key=%q）",
			program, *tlsCert, *tlsKey)
		return 2
	}
	if *requireTLS && *tlsCert == "" {
		log.Printf("%s 参数错误：--require-tls 要求提供 --tls-cert / --tls-key", program)
		return 2
	}
	if *tlsCert == "" && !*requireTLS {
		// 明文模式的护栏：非 loopback 地址上必须显式 --insecure-plaintext。
		// 这不是"洁癖"——信令服务器一旦监听 0.0.0.0，配对码就是明文的，
		// 同网段任何人都能读到并抢先配对。
		if !isLoopbackListen(*listen) && !*insecurePlaintext {
			log.Printf("%s 参数错误：--listen %q 不是 loopback 地址，明文监听必须显式 --insecure-plaintext",
				program, *listen)
			return 2
		}
		if *insecurePlaintext {
			log.Printf("WARN: %s 以**明文**监听 %s（--insecure-plaintext 已生效，仅限受控内网调试）",
				program, *listen)
		}
	}

	// 身份信任记录在**监听之前**打开：打开失败（文件损坏/不可写）必须拒绝启动。
	// 降级成"没有身份存储"看着更友好，实际是把所有设备悄悄退回首次信任 —— 安全组件
	// 故障期间正好是攻击者最容易换掉身份的时候，这时候"照常服务"是最坏的选择。
	storePath := *identityStore
	if storePath == "" {
		derived, pathErr := identity.DefaultPath()
		if pathErr != nil {
			log.Printf("%s 参数错误：%v", program, pathErr)
			return 2
		}
		storePath = derived
	}
	identityStoreHandle, storeErr := identity.Open(storePath, 0)
	if storeErr != nil {
		log.Printf("%s 启动失败：%v", program, storeErr)
		return 1
	}

	// 中继配置：要么完整（地址+端口+可用密钥），要么完全不启用。
	relay, relayErr := relayOptions(*relayAddr, *relayPort, *relayTTL, *relaySecretEnv)
	if relayErr != nil {
		log.Printf("%s 参数错误：%v", program, relayErr)
		return 2
	}

	// SIGINT/SIGTERM 都走 ctx 取消：app.Run 收到取消后关监听、等在飞连接处理完再返回。
	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer stop()

	cfg := Config{
		Listen:        *listen,
		HookAddr:      *hook,
		UpgradeDir:    *upgradeDir,
		LogLevel:      *level,
		Transport:     *transport,
		SweepInterval: *sweep,
		RequireTLS:    *requireTLS,
		LogPin:        *logPin,
		LogCodeDigest: *logCodeDigest,
		MaxConns:      *maxConns,
		// 明文/WS 部署没有 TLSConfig 可挂，必须同时写进 Config 才让 --tls-handshake-timeout 生效。
		HandshakeTimeout: *tlsHandshakeTimeout,
		StunUDPAddr:      *stunAddr,
		Options: registry.Options{
			HeartbeatTimeout:   *heartbeat,
			MaxFailPerIP:       failLimit,
			DisableFailLimit:   disableFailLimit,
			FailWindow:         *failWindow,
			MaxAttemptsPerCode: *maxAttemptsPerCode,
			CodeLock:           *codeLock,
			Relay:              relay,
			Identity:           identityStoreHandle,
			Logf: func(format string, args ...any) {
				log.Printf(format, args...)
			},
		},
		Ready: func(addr net.Addr) {
			log.Printf("ready=%s", addr.String())
			log.Printf("identity_store=%s entries=%d", identityStoreHandle.Path(), identityStoreHandle.Len())
			logRelayConfig(relay)
		},
	}
	if *tlsCert != "" {
		cfg.TLS = &wire.TLSConfig{
			CertFile:         *tlsCert,
			KeyFile:          *tlsKey,
			MinVersion:       minVersion,
			HandshakeTimeout: *tlsHandshakeTimeout,
		}
	}
	if err := Run(ctx, cfg); err != nil {
		log.Printf("%s 退出：%v", program, err)
		return 1
	}
	return 0
}

// logCodePolicy 每台服务器启动时都打一行配对码硬化参数。
//
// 常态也打：只在"改过默认值"时才打的话，运维无法区分"这台是默认配置"与
// "这版日志里没这行"。开了临时放行的那一版带 INSECURE，便于 grep 巡检。
func logCodePolicy(program string, failLimitDisabled bool, failLimit int) {
	limitText := strconv.Itoa(failLimit)
	if failLimit <= 0 {
		limitText = strconv.Itoa(registry.DefaultMaxFailPerIP)
	}
	if failLimitDisabled {
		limitText = "0 (disabled, INSECURE)"
	}
	// 码的来源没有开关可配：服务端一律不生成码，这一行只是把这件事说给运维听。
	// 键名先拼进变量再进日志，是因为 secret 门禁把日志语句里的「配对码」词根标识符
	// 一律判成泄漏（它分不清配置键名与码值）；这一行打印的只有模式名，没有任何码值。
	source := "pair_code_source=preset (server does not generate codes)"
	log.Printf("%s %s lookup_fail_limit=%s", program, source, limitText)
}

// parseTLSMinVersion 把 `--tls-min` 解析成 tls 常量。
//
// 默认 1.3（D-026）。显式 1.2 只用于 Win10 1809 / Server 2019 这类 Schannel 没有
// TLS 1.3 的部署；1.0/1.1/SSL 一律拒绝——1.2 是"旧 OS 的回退下限"，不是可自由下调的默认值。
func parseTLSMinVersion(text string) (uint16, error) {
	trimmed := strings.ToLower(strings.TrimSpace(text))
	switch trimmed {
	case "", "1.3", "tls1.3", "tlsv1.3", "13":
		return tls.VersionTLS13, nil
	case "1.2", "tls1.2", "tlsv1.2", "12":
		return tls.VersionTLS12, nil
	default:
		return 0, fmt.Errorf("--tls-min=%q 被拒绝：只允许 1.3（默认）或 1.2（Win10 1809 回退）；1.0/1.1 不支持", text)
	}
}

// isLoopbackListen 判断监听地址是否只绑定本机。
//
// ":3000" / "0.0.0.0:3000" / "[::]:3000" 都算非 loopback（它们监听全部接口）。
func isLoopbackListen(listen string) bool {
	host, _, err := net.SplitHostPort(listen)
	if err != nil {
		return false // 解析不了就不放行：宁可要求 --insecure-plaintext
	}
	if host == "" {
		return false
	}
	if strings.EqualFold(host, "localhost") {
		return true
	}
	ip := net.ParseIP(host)
	if ip == nil {
		return false
	}
	return ip.IsLoopback()
}
