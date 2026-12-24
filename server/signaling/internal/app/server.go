// Package app 是信令服务器的进程外壳：监听、连接循环、消息分发、Sweep 定时器。
//
// 纪律：业务判断一律在 internal/registry，这里只做「解析 → 调 registry → **显式映射** → 回包」，
// 所以两个平台薄壳（cmd/signaling-{windows,linux}）各自只有 10 行左右。
//
// 传输封装（Envelope）与回包纪律：
//   - 请求 body 一律是 protocol 生成物里的消息结构（SignalingRegister/Lookup/Connect/Candidate/Ping）；
//   - 回包 body **必须**是 schema 里成对的 reply 消息（register_reply=108 … ping_reply=112），
//     并且由本包把 registry 的内部类型逐字段映射成生成类型之后再序列化。
//
// 为什么必须显式映射（QA F1 的根因）：
//
//	registry.Device 含 Addr / LastSeen 这类**服务器内部状态**。第一版直接 json.Marshal 了
//	registry.RegisterReply / LookupReply，结果 wire 上是 PascalCase 键（PairCode/ID/Profile），
//	既不在 schema 里，又把「对端观测到的地址」泄漏给了对端。现在的规则：
//	  1. 回包消息本身进 protocol.toml（三端生成物一致）；
//	  2. registry 类型只在 process 内流转，转换点只有 deviceInfo() / unixMilli() 两处；
//	  3. 少映射一个字段 = 回包里少一个键，e2e 的「键集合 == schema」断言会立刻失败。
package app

import (
	"bufio"
	"context"
	"crypto/sha256"
	"crypto/tls"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"log"
	"net"
	"os"
	"sync"
	"sync/atomic"
	"time"

	"nycdesk/signaling/internal/protocol"
	"nycdesk/signaling/internal/registry"
	"nycdesk/signaling/internal/secure"
	"nycdesk/signaling/internal/stun"
	"nycdesk/signaling/internal/wire"
)

// Envelope 传输封装：id 决定 body 该解成哪条消息。
// Seq 是客户端可选的请求序号（NYCD-350 F-14）：服务端原样回显在回复信封里，
// 客户端据此丢弃前一次超时请求的迟到回复。老客户端不发（0）→ omitempty 不写该键，
// 老服务端不回显 → 新客户端按 seq=0 退回按 id 匹配，双向兼容。
type Envelope struct {
	ID   protocol.MsgID  `json:"id"`
	Seq  uint64          `json:"seq,omitempty"`
	Body json.RawMessage `json:"body,omitempty"`
}

// NewEnvelope 把任意值打包成 Envelope。
func NewEnvelope(id protocol.MsgID, value any) (Envelope, error) {
	if value == nil {
		return Envelope{ID: id}, nil
	}
	raw, err := json.Marshal(value)
	if err != nil {
		return Envelope{}, err
	}
	return Envelope{ID: id, Body: raw}, nil
}

// 承载名。只允许这两个值：再多一个就等于多一份「连接怎么分帧」的实现。
const (
	TransportNDJSON = "ndjson"
	TransportWS     = "ws"
)

// Config 运行参数。零值都有安全默认。
type Config struct {
	Listen   string // "127.0.0.1:0" 表示随机端口
	HookAddr string // 健康检查监听地址（空 = 不启用）；/healthz 返回设备/会话计数
	// UpgradeDir 非空且存在时，TLS 连接里以 GET/HEAD 开头的 HTTP 请求从该目录发
	// /upgrade/<file>（清单与升级产物）。空 = 不托管。
	UpgradeDir    string
	LogLevel      string // "debug" / "info"（默认）/ "warn" / "error"
	Transport     string // TransportNDJSON（默认）/ TransportWS
	Options       registry.Options
	SweepInterval time.Duration
	// TLS 非 nil 时**只**开 TLS（TLS 1.3）：明文入口不存在，也不做回落。
	// nil = 明文（开发兼容），启动日志会显式打印 `tls=off`。
	TLS *wire.TLSConfig
	// RequireTLS 强制要求 TLS：为 true 且 TLS 为 nil 时 Run 直接失败。
	// 生产部署应当打开（本机联调/冒烟脚本保持 false 以覆盖明文回归路径）。
	RequireTLS bool
	// LogPin 启动日志额外打印本端叶子证书的**完整** SPKI pin（64 位 hex）。
	//
	// 为什么不默认打开：默认日志只印前 8 位（够人工比对，不够被离线爆破）。生产部署需要
	// 完整值——运维要把它写进客户端下发的 endpoint.json —— 由安装脚本显式打开。
	// 这不是"把 pin 打进日志"那类泄漏：pin 是对端证书公钥的摘要，本来就要交给客户端。
	LogPin bool
	// MaxConns 是**在飞连接**上限（含 TLS 握手中的连接）。
	//
	// 为什么必须有上限：connSet 以前只登记不限额，公开部署可被撑到进程 FD 上限，
	// 之后连 accept 都拿不到新 fd —— 对运维表现为"服务端挂了"，对用户表现为所有人一起掉线。
	// 超限时连接**直接关掉**（不回任何业务帧）并留一行限速日志，不排队、不阻塞 accept。
	//
	// 0 = DefaultMaxConns。健康检查（HookAddr）走独立监听，不受这个上限影响。
	MaxConns int
	// HandshakeTimeout 覆盖 TLS 握手与 WS 握手的超时（0 = TLSConfig.HandshakeTimeoutOrDefault 或默认 5s）。
	HandshakeTimeout time.Duration
	// PreRegisterTimeout 连接完成握手后必须在此时间内发出第一条消息（默认 30s）。
	// 没有它，几百条只握手不发消息的连接就能把 MaxConns 槽位永久占满（S-05）。
	PreRegisterTimeout time.Duration
	// IdleTimeout 已注册连接允许的最长静默时间（默认 90s，需大于心跳周期）。
	IdleTimeout time.Duration
	// LogCodeDigest 让注册/查询失败的那一行带上配对码的 sha8 指纹（默认关，R-13）。
	//
	// 为什么默认关：6 位码只有 10^6 种，sha8 可离线穷举还原成码本身；而失败日志里
	// 最常见的两种（PAIR_CODE_TAKEN / RATE_LIMITED）恰好打的是**正确码**的指纹。
	// 默认只打规范化后的长度；需要跨端对照时显式 --log-code-digest。
	// 三端同一口径：宿主 --log-code-digest、Android `srp_code_failed`。
	LogCodeDigest bool
	Ready         func(net.Addr) // 监听成功回调（测试/脚本取真实端口）
	// HookReady 在 hook 监听成功后回调（测试用；生产靠启动日志）。
	HookReady func(net.Addr)
	Logger    *log.Logger
	// StunUDPAddr 是内建 STUN 响应器的监听地址（RFC 5389），生产固定 "0.0.0.0:3478"。
	//
	// 空 = 不启用：服务端仍能做 punch_offer 撮合（113/114），但客户端拿不到自己的 srflx
	// （STUN 没人回），于是打洞退化成"只有同网段/已知端口能通"。这是**可解释的降级**，
	// 不是静默失败：客户端会把 observed_port=0 写进 offer，并在 3 秒后给出 reason。
	//
	// 端口写死的理由：它要和信令地址一起下发到 endpoints 配置里（运维只改一处），
	// 而且 NAT 映射行为测试还要用它 +1 的另一个端口，两个端口的相对关系是判据本身。
	StunUDPAddr string
	// StunReady 在 STUN 主端口绑定成功后回调（测试据此取内核分配的真实端口）。
	StunReady func(net.Addr)
}

const (
	defaultSweepInterval      = 200 * time.Millisecond
	defaultPreRegisterTimeout = 30 * time.Second
	defaultIdleTimeout        = 90 * time.Second
)

// writeTimeout 单条消息写出的上限。包级变量而不是常量：测试要把它调小来验证慢读对端不会卡死发送方。
var writeTimeout = 10 * time.Second

// DefaultMaxConns 是在飞连接的默认上限。
//
// 挑 512 的依据是部署机的软限制：`ulimit -n` 默认 1024，进程里除了会话连接还有
// 监听（信令 + hook + STUN）、identity store 文件、日志、relay 票据等若干 fd。
// 512 留出一半余量，超限时**先关新连接**而不是让进程撞上 EMFILE 把已有会话一起带走。
// 需要更多并发就显式 --max-conns（同时记得抬 ulimit）。
const DefaultMaxConns = 512

// ErrRequireTLSWithoutCert 配置矛盾：--require-tls 但没有证书。
//
// 导出成哨兵错误（而不是就地 errors.New）：启动失败的四种原因里，
// "忘了配证书"是唯一一个**必须拒绝启动**的（其余可以带日志继续）。
// 脚本与测试用它区分"参数错"与"端口被占"。
var ErrRequireTLSWithoutCert = errors.New("app: --require-tls 要求同时提供 --tls-cert / --tls-key（拒绝退回明文）")

// normaliseTransport 校验并归一承载名（空 = ndjson）。未知值直接拒绝：
// 静默回落到 ndjson 会让「以为开了 ws 其实是明文行」这种事故查不出来。
func normaliseTransport(name string) (string, error) {
	switch name {
	case "", TransportNDJSON:
		return TransportNDJSON, nil
	case TransportWS:
		return TransportWS, nil
	default:
		return "", errors.New("未知传输承载 " + name + "（只支持 ndjson / ws）")
	}
}

// Run 阻塞运行直到 ctx 取消或监听失败。
func Run(ctx context.Context, cfg Config) error {
	if ctx == nil {
		ctx = context.Background()
	}
	if cfg.Listen == "" {
		cfg.Listen = "127.0.0.1:0"
	}
	if cfg.SweepInterval <= 0 {
		cfg.SweepInterval = defaultSweepInterval
	}
	if cfg.PreRegisterTimeout <= 0 {
		cfg.PreRegisterTimeout = defaultPreRegisterTimeout
	}
	if cfg.IdleTimeout <= 0 {
		cfg.IdleTimeout = defaultIdleTimeout
	}
	transport, err := normaliseTransport(cfg.Transport)
	if err != nil {
		return err
	}
	level, err := parseLogLevel(cfg.LogLevel)
	if err != nil {
		return err
	}
	baseLogger := cfg.Logger
	if baseLogger == nil {
		baseLogger = log.New(os.Stdout, "signaling ", log.LstdFlags)
	}
	logger := newLeveledLogger(baseLogger, level)

	reg, err := registry.New(cfg.Options)
	if err != nil {
		return err
	}
	defer func() { _ = reg.Close() }()

	// RequireTLS 与 TLS==nil 的矛盾在**监听之前**拒绝：先绑端口再报错会留下
	// 一个"看起来启动了"的进程窗口，健康检查会误判为可用。
	if cfg.RequireTLS && cfg.TLS == nil {
		return ErrRequireTLSWithoutCert
	}

	rawListener, err := net.Listen("tcp", cfg.Listen)
	if err != nil {
		return err
	}
	defer func() { _ = rawListener.Close() }()

	// TLS 装饰器：包一层之后**没有第二条入口**，因此"拒绝回落到明文"是结构性的
	// （不是靠某个 if 判断），任何后续改动都不可能悄悄开出一个明文端口。
	listener := rawListener
	tlsField := "tls=off"
	handshakeTimeout := wire.DefaultHandshakeTimeout
	if cfg.TLS != nil {
		tlsCfg := *cfg.TLS
		wrapped, wrapErr := wire.NewTLSListener(rawListener, tlsCfg)
		if wrapErr != nil {
			return wrapErr
		}
		listener = wrapped
		handshakeTimeout = tlsCfg.HandshakeTimeoutOrDefault()
		// 日志里的 pin 是**本端**叶子证书的前 8 个 hex，方便与客户端 --tls-pin 人工比对。
		// min 打**实际生效**版本：显式 --tls-min 1.2 的 1809 回退部署必须一眼可辨。
		effectiveMin := tlsCfg.MinVersion
		if effectiveMin == 0 {
			effectiveMin = tls.VersionTLS13
		}
		tlsField = "tls=on min=" + wire.VersionName(effectiveMin)
		if fingerprint, pinErr := wire.ServerCertPin(tlsCfg.CertFile); pinErr == nil {
			tlsField += " pin=" + secure.ShortFingerprint(fingerprint)
			// 完整值单独一行：既有脚本按 `tls=…` 整行匹配，改这一行会连带改脚本。
			if cfg.LogPin {
				logger.Printf("tls_pin=%s cert=%s", secure.FingerprintHex(fingerprint), tlsCfg.CertFile)
			}
		} else {
			// cert.pem 里只有叶子（客户端钉中间 CA 会直接失败）或链拼错。
			// 这条必须明说：否则现象只会出现在客户端那侧，运维会先去查网络与 pin。
			tlsField += " pin=?"
			// 不把 err 打进来：门禁把 pin* 变量当敏感标识符，且这条的原因只有一种。
			logger.Printf("tls_pin_missing=1 cert=%s（证书文件里没有签发叶子的 CA；钉中间 CA 的客户端会报 TLS_CHAIN_INCOMPLETE）",
				tlsCfg.CertFile)
		}
	}
	if cfg.HandshakeTimeout > 0 {
		handshakeTimeout = cfg.HandshakeTimeout
	}

	// hook（健康检查）必须在**监听阶段**就成功或失败：先 Listen 再异步 Serve，
	// 绑定失败直接返回错误，不会出现「进程起来了、钩子却连不上」的假接口窗口。
	// STUN 端口必须在**监听阶段**就成功或失败（与 hook 同一条理由：先起来再异步绑，
	// 会留下一个"服务端在跑、客户端却拿不到公网地址"的假接口窗口）。
	var stunServer *stun.Server
	if cfg.StunUDPAddr != "" {
		bound, stunErr := stun.Start(ctx, cfg.StunUDPAddr, logger.Printf)
		if stunErr != nil {
			return stunErr
		}
		stunServer = bound
		defer func() { _ = stunServer.Close() }()
		if cfg.StunReady != nil {
			cfg.StunReady(stunServer.Addr())
		}
		alternate := "off"
		if alt := stunServer.AlternateAddr(); alt != nil {
			alternate = alt.String()
		}
		logger.Printf("stun_udp=%s alternate=%s", stunServer.Addr().String(), alternate)
	} else {
		logger.Printf("stun_udp=off（未配置 --stun-addr：客户端拿不到 srflx，打洞只剩同网段直连）")
	}

	var hook *hookServer
	if cfg.HookAddr != "" {
		hook, err = startHookServer(cfg.HookAddr, reg)
		if err != nil {
			return err
		}
		defer func() { _ = hook.Close() }()
		if cfg.HookReady != nil {
			cfg.HookReady(hook.Addr())
		}
		logger.Printf("hook_listen=%s path=/healthz", hook.Addr().String())
	}

	// 这一行是本机联调/冒烟脚本定位端口与校验 TLS 状态的唯一约定
	// （脚本按 "listen=" 提取端口、按 "tls=on"/"tls=off" 断言模式）。
	logger.Printf("listen=%s transport=%s hook=%q level=%q %s",
		listener.Addr().String(), transport, cfg.HookAddr, cfg.LogLevel, tlsField)
	if cfg.Ready != nil {
		cfg.Ready(listener.Addr())
	}

	// 升级产物托管：目录不存在只是"没发布过"，不该让信令起不来。
	// 只在 ndjson 承载上启用：WS 的握手本身就是 GET /… Upgrade: websocket，分流会把它当静态请求（S-15①）。
	var upgrade *upgradeHandler
	if cfg.UpgradeDir != "" {
		if transport != TransportNDJSON {
			logger.Printf("event=upgrade_disabled transport=%s dir=%s reason=ws_handshake_uses_get",
				transport, cfg.UpgradeDir)
		} else {
			handler, upgradeErr := newUpgradeHandler(cfg.UpgradeDir, logger)
			if upgradeErr != nil {
				logger.Printf("event=upgrade_dir_unavailable dir=%s error=%q", cfg.UpgradeDir, upgradeErr)
			} else {
				upgrade = handler
				logger.Printf("upgrade_dir=%s path=%s", cfg.UpgradeDir, upgradePathPrefix)
			}
		}
	}

	sweepCtx, stopSweep := context.WithCancel(ctx)
	defer stopSweep()
	go sweepLoop(sweepCtx, reg, cfg.SweepInterval, logger)

	// 在飞连接一律登记：ctx 取消或监听失败时先关连接（让 ReadMessage 立刻返回），
	// 再等所有 per-connection goroutine 退出。Run 返回 == 没有残留连接 goroutine。
	var connWG sync.WaitGroup
	maxConns := cfg.MaxConns
	if maxConns <= 0 {
		maxConns = DefaultMaxConns
	}
	active := newConnSet(maxConns)
	logger.Printf("conn_limit max_conns=%d", maxConns)
	go func() {
		<-ctx.Done()
		_ = listener.Close()
		active.closeAll()
	}()

	// 超限拒绝的计数与限速日志（R-26）。accept 循环是单 goroutine，这几个变量不需要锁。
	// 时间戳留零值：**第一条拒绝必须立刻打出来**。若以"循环开始时刻"为窗口起点，
	// 启动后一秒内的拒绝会被静默吞掉，而"服务刚起来就连不上"正是最要命的那一段。
	var rejectedConnTotal uint64
	var rejectedConnWindow uint64
	var lastRejectLogAt time.Time

	for {
		conn, acceptErr := listener.Accept()
		if acceptErr != nil {
			active.closeAll()
			connWG.Wait()
			if ctx.Err() != nil || errors.Is(acceptErr, net.ErrClosed) {
				return nil
			}
			return acceptErr
		}
		if !active.add(conn) {
			// 超限：立刻关，不读不写。放在 accept 循环里做（而不是登记后再判）是为了
			// 让"拒绝"这条路既不占 goroutine 也不占握手超时窗口。
			_ = conn.Close()
			rejectedConnTotal++
			rejectedConnWindow++
			// 限速：被撑爆时每秒可能有几百条拒绝，逐条打日志会把"服务过载"变成"日志过载"。
			// 压下去的条数在下一条日志里补出来，否则"拒绝了 3 条"与"拒绝了 3 万条"看起来一样。
			if now := time.Now(); lastRejectLogAt.IsZero() || now.Sub(lastRejectLogAt) >= time.Second {
				warnf(logger, "conn_rejected reason=max_conns limit=%d rejected=%d total=%d",
					maxConns, rejectedConnWindow, rejectedConnTotal)
				rejectedConnWindow = 0
				lastRejectLogAt = now
			}
			continue
		}
		connWG.Add(1)
		go func(c net.Conn) {
			defer connWG.Done()
			defer active.remove(c)
			defer func() { _ = c.Close() }()
			// 握手必须在 per-connection goroutine 里带超时完成：
			// 放进 Accept 会让一条挂起连接堵住整个 accept 循环（slowloris）。
			if handshakeErr := wire.Handshake(c, handshakeTimeout); handshakeErr != nil {
				failure := wire.StatusFromTLSError(handshakeErr)
				warnf(logger, "tls_handshake remote=%s code=%s detail=%q",
					remoteText(c.RemoteAddr()), failure.Code, failure.Detail)
				return
			}
			if version := wire.ConnectionVersionName(c); version != "" {
				// 每条连接一行：这是"每次会话都真的跑了 TLS（1.3，或显式 1.2 回退）"
				// 的直接证据，冒烟脚本与 e2e 都按这一行断言，不靠"配置里有证书"这种间接推断。
				logger.Printf("tls_session remote=%s ver=%s", remoteText(c.RemoteAddr()), version)
			}
			// 升级托管只在 ndjson transport 上开：WS transport 的握手本身就是
			// `GET /… Upgrade: websocket`，在这里窥探会把它当静态请求。
			if upgrade != nil && transport == TransportNDJSON {
				reader := bufio.NewReaderSize(c, 8<<10)
				_ = c.SetReadDeadline(time.Now().Add(handshakeTimeout))
				prefix, peekErr := reader.Peek(upgradePeekBytes)
				_ = c.SetReadDeadline(time.Time{})
				if peekErr == nil && isUpgradeHTTPPrefix(prefix) {
					serveUpgradeConn(c, reader, upgrade, handshakeTimeout, upgradeWriteTimeout)
					return
				}
				c = &replayConn{Conn: c, reader: reader}
			}
			wrapped, wrapErr := wrapConn(c, transport, logger, handshakeTimeout)
			if wrapErr != nil {
				return
			}
			serve(ctx, wrapped, reg, logger, cfg.LogCodeDigest, serveTimeouts{
				preRegister: cfg.PreRegisterTimeout,
				idle:        cfg.IdleTimeout,
			})
		}(conn)
	}
}

// connSet 记录在飞连接，供关闭时统一打断阻塞读。
type connSet struct {
	mu    sync.Mutex
	conns map[net.Conn]struct{}
	// limit <= 0 表示不限。上限放在这里而不是 accept 循环里的一个计数器：
	// 登记与淘汰是同一次加锁里的同一件事，拆成两处迟早会漂移（计数对不上连接数）。
	limit int
}

func newConnSet(limit int) *connSet {
	if limit < 0 {
		limit = 0
	}
	return &connSet{conns: make(map[net.Conn]struct{}), limit: limit}
}

// add 登记一条连接；超过上限时**不登记**并返回 false（调用方负责关闭它）。
func (s *connSet) add(c net.Conn) bool {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.limit > 0 && len(s.conns) >= s.limit {
		return false
	}
	s.conns[c] = struct{}{}
	return true
}

func (s *connSet) remove(c net.Conn) {
	s.mu.Lock()
	defer s.mu.Unlock()
	delete(s.conns, c)
}

func (s *connSet) closeAll() {
	s.mu.Lock()
	defer s.mu.Unlock()
	for c := range s.conns {
		_ = c.Close()
	}
}

// remoteText 安全地取地址文本（nil Addr 在内存 Conn 与半关闭连接上会出现）。
func remoteText(addr net.Addr) string {
	if addr == nil {
		return "unknown"
	}
	return addr.String()
}

// remoteAddrer 是承载连接可选实现的能力：交出真实远端地址。
//
// 为什么不放进 wire.Conn 接口：单测与脚本用的内存 Conn 没有远端端点，硬塞进接口
// 只会逼所有夹具返回一个假地址。拿不到时就退化为 "unknown"，全站共享一个桶 ——
// 宁可集体限流，也不能像 P0-1 那样集体豁免。
type remoteAddrer interface {
	RemoteAddr() net.Addr
}

// remoteSource 取一条连接**服务器观测到的**来源地址，供限流做键。
func remoteSource(conn wire.Conn) string {
	if rc, ok := conn.(remoteAddrer); ok {
		return remoteText(rc.RemoteAddr())
	}
	return "unknown"
}

// wrapConn 按承载把 TCP 连接包成 wire.Conn。
//
// WebSocket 握手失败只影响这一条连接（半开扫描、用错端口的客户端都会走到这里），
// 记一行日志后丢弃：不能让 Accept 循环因为一个坏客户端退出。
func wrapConn(c net.Conn, transport string, logger Logger, handshakeTimeout time.Duration) (wire.Conn, error) {
	if transport == TransportWS {
		if handshakeTimeout <= 0 {
			handshakeTimeout = wire.DefaultHandshakeTimeout
		}
		// WS 握手读请求头同样是对端可控的慢路径：没有 deadline 时半截握手能无限挂起
		// goroutine 与 fd（S-05）。握手完成后立刻清掉，业务阶段由 Serve 的读超时接管。
		_ = c.SetDeadline(time.Now().Add(handshakeTimeout))
		conn, err := wire.NewWebSocketServer(c, wire.WSOptions{})
		_ = c.SetDeadline(time.Time{})
		if err != nil {
			warnf(logger, "ws handshake rejected remote=%s err=%v", c.RemoteAddr(), err)
			return nil, err
		}
		return conn, nil
	}
	return wire.NewNDJSON(c), nil
}

func sweepLoop(ctx context.Context, reg registry.Registry, interval time.Duration, logger Logger) {
	ticker := time.NewTicker(interval)
	defer ticker.Stop()
	for {
		select {
		case <-ctx.Done():
			return
		case <-ticker.C:
			if removed := reg.Sweep(ctx); removed > 0 {
				logger.Printf("sweep removed=%d", removed)
			}
		}
	}
}

// peerSeq 生成连接级唯一 ID（只在日志与 registry 内部使用，不上 wire）。
var peerSeq atomic.Uint64

// serveTimeouts 是一条信令连接的读超时参数（由 Config 传入；Serve 用默认值）。
type serveTimeouts struct {
	preRegister time.Duration
	idle        time.Duration
}

// readDeadliner / writeDeadliner 是承载连接可选实现的能力。
//
// 不进 wire.Conn 接口：单测与脚本用的内存 Conn 没有 deadline 概念，硬塞进接口只会逼
// 所有夹具实现空方法。真实承载（NDJSON / WS）都转发到底层 net.Conn。
type readDeadliner interface {
	SetReadDeadline(time.Time) error
}

type writeDeadliner interface {
	SetWriteDeadline(time.Time) error
}

// writeMessage 在写之前设置写超时：慢读对端不能把另一个连接的 Serve goroutine 永久卡在 Write 上。
func writeMessage(conn wire.Conn, raw []byte) error {
	if wd, ok := conn.(writeDeadliner); ok && writeTimeout > 0 {
		_ = wd.SetWriteDeadline(time.Now().Add(writeTimeout))
	}
	return conn.WriteMessage(raw)
}

// Serve 处理一条连接的完整生命周期（导出是为了单测能直接喂一个内存 Conn）。
// logCodeDigest 决定失败日志要不要带码的 sha8 指纹（见 Config.LogCodeDigest）：
// 这条连接的每条失败都在同一口径下打，不由调用方各自决定。
func Serve(ctx context.Context, conn wire.Conn, reg registry.Registry, logger Logger, logCodeDigest bool) {
	serve(ctx, conn, reg, logger, logCodeDigest, serveTimeouts{
		preRegister: defaultPreRegisterTimeout,
		idle:        defaultIdleTimeout,
	})
}

func serve(ctx context.Context, conn wire.Conn, reg registry.Registry, logger Logger, logCodeDigest bool, timeouts serveTimeouts) {
	if logger == nil {
		logger = log.New(io.Discard, "", 0)
	}
	deviceID := registry.DeviceID("")
	peer := registry.Peer{
		ID: fmt.Sprintf("conn-%d", peerSeq.Add(1)),
		Deliver: func(id protocol.MsgID, value any) error {
			envelope, err := NewEnvelope(id, value)
			if err != nil {
				return err
			}
			raw, err := json.Marshal(envelope)
			if err != nil {
				return err
			}
			return writeMessage(conn, raw)
		},
	}
	defer reg.DetachPeer(ctx, peer.ID)
	// replySeq 是当前请求信封的 Seq（每轮循环开头更新）；out/replyError 都在同一轮里
	// 同步调用，所以不需要锁。推送走 peer.Deliver（seq=0），不是请求的回复。
	var replySeq uint64
	out := func(id protocol.MsgID, value any) { send(conn, id, replySeq, value, logger) }
	// 限流键只认这条连接的真实来源（P0-1）：wire 上的 requester_addr 是客户端自填字段，
	// Android 客户端至今发空串，用它做键等于把限流开关交给攻击者。
	remote := remoteSource(conn)
	auditLogged := false

	for {
		// 未注册连接只给 PreRegisterTimeout；注册后按 IdleTimeout 续期。
		// 没有它，完成握手却不发消息的连接能把 MaxConns 槽位永久占满（S-05）。
		if rd, ok := conn.(readDeadliner); ok {
			limit := timeouts.preRegister
			if deviceID != "" {
				limit = timeouts.idle
			}
			if limit > 0 {
				_ = rd.SetReadDeadline(time.Now().Add(limit))
			}
		}
		raw, err := conn.ReadMessage()
		if err != nil {
			return
		}
		var envelope Envelope
		if err := json.Unmarshal(raw, &envelope); err != nil {
			replyError(conn, 0, protocol.ErrorInternal, "非法 JSON 封装", 0, logger)
			continue
		}
		replySeq = envelope.Seq

		switch envelope.ID {
		case protocol.MsgSignalingRegister:
			var message protocol.SignalingRegister
			if !decode(conn, replySeq, envelope.Body, &message, envelope.ID, logger) || !validate(conn, replySeq, &message, logger) {
				continue
			}
			reply, regErr := reg.Register(ctx, registry.RegisterRequest{
				DeviceID:     registry.DeviceID(message.DeviceID),
				PubKey:       message.PubKey,
				Candidates:   message.Candidates,
				Capabilities: message.Capabilities,
				Profile:      message.Profile,
				Displays:     message.Displays,
				SessionPin:   message.SessionPin,
				// 自设配对码（schema_rev 19 起必填）：服务端不再生成任何码，
				// 空值由 registry.Register 直接拒成 PAIR_CODE_REQUIRED。
				PairCode:   registry.PairCode(message.PairCode),
				RemoteAddr: remote,
			})
			if regErr != nil {
				recordRegistryFailure(logger, "register", message.PairCode, regErr, logCodeDigest)
				replyRegistryError(conn, replySeq, regErr, logger)
				continue
			}
			deviceID = reply.DeviceID
			peer.Device = reply.DeviceID
			if attachErr := reg.AttachPeer(ctx, peer); attachErr != nil {
				errorf(logger, "attach_peer device=%s err=%v", reply.DeviceID, attachErr)
			}
			// 注册日志不带码值（它是凭证）。码的来源只剩一种：用户自设 ——
			// 这一行保留 code_source 是为了让老运维的 grep 继续有东西可看。
			logger.Printf("register device=%s code_source=preset", reply.DeviceID)
			out(protocol.MsgSignalingRegisterReply, protocol.SignalingRegisterReply{
				DeviceID: string(reply.DeviceID),
				// expires_at_ms 恒为 0：配对码没有到期时间（协议里 0 = 无到期）。
				// 字段留着是为了老客户端仍旧解析得到"无到期"，不必为新旧混跑加分支。
				ExpiresAtMs: 0,
			})

		case protocol.MsgSignalingLookup:
			var message protocol.SignalingLookup
			if !decode(conn, replySeq, envelope.Body, &message, envelope.ID, logger) || !validate(conn, replySeq, &message, logger) {
				continue
			}
			// requester_addr 降级为纯审计字段：只在这里比对一次并记一行日志，
			// 不参与任何判定（schema 里删掉它属于下一轮协议演进）。
			if !auditLogged && message.RequesterAddr != remote {
				auditLogged = true
				logger.Printf("lookup requester_addr 与真实来源不一致（只作审计，不参与限流）remote=%s requester_addr=%q",
					remote, message.RequesterAddr)
			}
			reply, regErr := reg.Lookup(ctx, registry.LookupRequest{
				Code:       registry.PairCode(message.Code),
				RemoteAddr: remote,
			})
			if regErr != nil {
				recordRegistryFailure(logger, "lookup", message.Code, regErr, logCodeDigest)
				replyRegistryError(conn, replySeq, regErr, logger)
				continue
			}
			logger.Printf("lookup device=%s", reply.Device.ID)
			out(protocol.MsgSignalingLookupReply, protocol.SignalingLookupReply{
				Device:      deviceInfo(reply.Device),
				Candidates:  reply.Candidates,
				ExpiresAtMs: 0, // 配对码无到期时间
			})

		case protocol.MsgSignalingConnect:
			var message protocol.SignalingConnect
			if !decode(conn, replySeq, envelope.Body, &message, envelope.ID, logger) || !validate(conn, replySeq, &message, logger) {
				continue
			}
			regErr := reg.ConnectWithPeer(ctx, registry.ConnectRequest{
				SessionID:       registry.SessionID(message.SessionID),
				Target:          registry.DeviceID(message.DeviceID),
				RemoteAddr:      message.RemoteAddr,
				Requester:       peer,
				RequesterPubKey: message.PubKey,
			})
			if regErr != nil {
				replyRegistryError(conn, replySeq, regErr, logger)
				continue
			}
			logger.Printf("connect session=%s device=%s peer=%s", message.SessionID, message.DeviceID, peer.ID)
			out(protocol.MsgSignalingConnectReply, protocol.SignalingConnectReply{
				SessionID: message.SessionID,
				DeviceID:  message.DeviceID,
			})

		case protocol.MsgSignalingCandidate:
			var message protocol.SignalingCandidate
			if !decode(conn, replySeq, envelope.Body, &message, envelope.ID, logger) || !validate(conn, replySeq, &message, logger) {
				continue
			}
			candidate := registry.Candidate{
				Addr:     message.Addr,
				Port:     message.Port,
				Proto:    message.Proto,
				Kind:     message.Kind,
				Priority: message.Priority,
			}
			if regErr := reg.ExchangeCandidateFrom(ctx, registry.SessionID(message.SessionID), peer.ID, candidate); regErr != nil {
				replyRegistryError(conn, replySeq, regErr, logger)
				continue
			}
			debugf(logger, "candidate_forward session=%s from=%s addr=%s:%d",
				message.SessionID, peer.ID, message.Addr, message.Port)
			out(protocol.MsgSignalingCandidateReply, protocol.SignalingCandidateReply{SessionID: message.SessionID})

		case protocol.MsgSignalingPunchOffer:
			// punch_offer(115)：direction=both —— 入站是「本端上报打洞端点」，
			// 出站是服务器把**同一条消息**转给会话内另一端（由 registry 的 Deliver 完成）。
			var message protocol.SignalingPunchOffer
			if !decode(conn, replySeq, envelope.Body, &message, envelope.ID, logger) || !validate(conn, replySeq, &message, logger) {
				continue
			}
			result, regErr := reg.SubmitPunch(ctx, registry.SessionID(message.SessionID), peer.ID, message.Endpoint)
			if regErr != nil {
				replyRegistryError(conn, replySeq, regErr, logger)
				continue
			}
			// 不把观测到的公网 IP 打进日志：它是用户出口地址，日志会落盘/被采集。
			// 排障需要的是"有没有拿到映射"与端口（端口决定能不能打），不是那串地址。
			// local_addr（schema_rev 25）同样不进日志（内网地址也是地址），只报"有没有"。
			logger.Printf("punch_offer session=%s from=%s matched=%t observed_port=%d local_port=%d local_addr=%t ticket=%d",
				message.SessionID, peer.ID, result.Matched,
				message.Endpoint.ObservedPort, message.Endpoint.LocalPort,
				message.Endpoint.LocalAddr != "", message.Endpoint.Ticket)
			out(protocol.MsgSignalingPunchReply, protocol.SignalingPunchReply{
				SessionID: message.SessionID,
				Matched:   result.Matched,
				Peer:      result.Peer,
			})

		case protocol.MsgSignalingRelay:
			// relay 的方向是 both：入站就是「申请中继」，只带 session_id；
			// addr/port/token/expires_at_ms 由 RelayTo 生成后在推送里填满。
			var message protocol.SignalingRelay
			if !decode(conn, replySeq, envelope.Body, &message, envelope.ID, logger) || !validate(conn, replySeq, &message, logger) {
				continue
			}
			if _, regErr := reg.RelayTo(ctx, registry.SessionID(message.SessionID), peer); regErr != nil {
				replyRegistryError(conn, replySeq, regErr, logger)
				continue
			}
			// RelayTo 已经把 105 推给会话内所有连接（含请求方），这里不再额外回包。
			debugf(logger, "relay_forward session=%s requester=%s", message.SessionID, peer.ID)

		case protocol.MsgSignalingPing:
			var message protocol.SignalingPing
			if !decode(conn, replySeq, envelope.Body, &message, envelope.ID, logger) || !validate(conn, replySeq, &message, logger) {
				continue
			}
			// 已注册的连接把 ping 当心跳：设备被 Sweep 清掉后这里会回 DEVICE_OFFLINE。
			if deviceID != "" {
				// debug 级留一行：中继会话期间"心跳还在跑"这件事只能从服务端看到
				// （客户端只在失败时说话），没有这行 e2e 就没法与"注册早已过期"区分。
				debugf(logger, "ping device=%s nonce=%d", deviceID, message.Nonce)
				if regErr := reg.Heartbeat(ctx, deviceID); regErr != nil {
					replyRegistryError(conn, replySeq, regErr, logger)
					continue
				}
			}
			out(protocol.MsgSignalingPingReply, protocol.SignalingPingReply{
				Nonce:      message.Nonce,
				SentAtMs:   message.SentAtMs,
				ServerAtMs: unixMilli(time.Now()),
			})

		default:
			replyError(conn, replySeq, protocol.ErrorVersionUnsupported, "未知消息 id", 0, logger)
		}
	}
}

// deviceInfo 是 registry.Device -> protocol.DeviceInfo 的**唯一**转换点。
//
// 逐字段写而不是 struct 转换：Device 里有 Addr / LastSeen，而 DeviceInfo 里没有这两个字段，
// 所以它们不可能被带到 wire 上（这是 F1 要求的「禁止 last_seen/addr」的编译期保证）。
// 切片做深拷贝：回包序列化与 registry 内部状态解耦，避免并发下读到半改的候选列表。
func deviceInfo(device registry.Device) protocol.DeviceInfo {
	return protocol.DeviceInfo{
		DeviceID:     string(device.ID),
		PubKey:       append([]byte(nil), device.PubKey...),
		Profile:      device.Profile,
		Capabilities: append([]string(nil), device.Capabilities...),
		// 屏表原样回传（schema_rev 6）：主控端据此决定 display_id，服务器不解释坐标。
		Displays: append([]protocol.Display(nil), device.Displays...),
		// 会话通道身份（schema_rev 15）：**服务器只转发，不校验、不生成**。
		// 这一跳的语义是「宿主说自己的证书是哪一个」，而客户端信任这一跳是因为信令通道
		// 已按 CA pin 校验过。反过来说：能改这条回包的人能把客户端引到别的机器上，
		// 所以这是「服务器可信」模型（docs/session-identity.md 写明了边界）。
		SessionPin: device.SessionPin,
	}
}

// unixMilli 把 time.Time 转成协议里的 Unix 毫秒（零值 → 0，避免出现 -6.2e12 这种脏数字）。
func unixMilli(moment time.Time) uint64 {
	if moment.IsZero() {
		return 0
	}
	millis := moment.UnixMilli()
	if millis < 0 {
		return 0
	}
	return uint64(millis)
}

// decode 把信封 body 解成具体消息。失败必须留一行日志（F1 的防再发）。
//
// 为什么非记不可：客户端只会看到「body 解析失败」这一句，而服务端此前一行都不打 ——
// 于是「谁发了一条解不开的消息」在日志里完全没有痕迹，只能靠客户端那一半证据猜
// （与 COL-242 的 lookup_failed 同一条病）。
//
// 只记消息类型、来源与错误，**不记 body**：body 里可能有配对码、口令、文件路径这类
// 凭证/隐私内容；而 json 的错误本身已经说清了字段与期望类型（UnmarshalTypeError 带的是
// 类型名，不是值），足够定位是哪一端把哪个字段写错了。
func decode(conn wire.Conn, seq uint64, body json.RawMessage, target any, id protocol.MsgID, logger Logger) bool {
	if len(body) == 0 {
		logger.Printf("decode_failed msg=%s remote=%s reason=empty_body", messageKind(id), remoteSource(conn))
		replyError(conn, seq, protocol.ErrorInternal, "缺少 body", 0, logger)
		return false
	}
	if err := json.Unmarshal(body, target); err != nil {
		logger.Printf("decode_failed msg=%s remote=%s err=%v", messageKind(id), remoteSource(conn), err)
		replyError(conn, seq, protocol.ErrorInternal, "body 解析失败", 0, logger)
		return false
	}
	return true
}

// messageKind 把消息 id 翻成 `namespace.name`（读生成物里的 MessageMeta，不另维护一份表）。
// 查不到就退回数字：一条解不开的消息仍然要能定位，哪怕它是这一版还不认识的 id。
func messageKind(id protocol.MsgID) string {
	if meta, ok := protocol.LookupMessage(id); ok {
		return meta.Namespace + "." + meta.Name
	}
	return fmt.Sprintf("id=%d", id)
}

// validator 覆盖生成物里的 Validate()（必填字段/枚举合法性），避免在 app 里再写一遍校验。
type validator interface{ Validate() error }

func validate(conn wire.Conn, seq uint64, message validator, logger Logger) bool {
	if err := message.Validate(); err != nil {
		replyError(conn, seq, protocol.ErrorInternal, err.Error(), 0, logger)
		return false
	}
	return true
}

// recordRegistryFailure 把注册/查询失败的原因写进服务端日志（COL-242）。
//
// 为什么非记不可：错误码以前只回给客户端，服务端一行都不打。于是「主控端说配对码无效」
// 永远只有客户端那一半证据——分不清是码没对上、设备刚被 sweep 掉，还是单码被限流；
// 2026-12-10 的现场就卡在这里（`journalctl` 里没有 PAIR_CODE_INVALID/RATE_LIMITED 行，
// 因为这一行本来就不存在）。
//
// 指纹（code_sha8）默认**不打**（R-13）：它只有 4 字节，而 6 位码只有 10^6 种，
// 拿到日志的人可以离线穷举还原出码本身；更要紧的是 PAIR_CODE_TAKEN / RATE_LIMITED 这两类
// 失败打的是**正确码**的指纹。默认只打规范化后的长度（判定"两端规范化一不一样"的第一刀），
// 需要跨端对照指纹时由 --log-code-digest 显式打开。
func recordRegistryFailure(logger Logger, op, rawCode string, err error, logDigest bool) {
	var registryErr *registry.Error
	if !errors.As(err, &registryErr) {
		logger.Printf("%s_failed err=%v", op, err)
		return
	}
	retryMs := uint32(0)
	if registryErr.RetryAfter > 0 {
		retryMs = uint32(registryErr.RetryAfter / time.Millisecond)
	}
	codeLen, digest := codeFingerprint(rawCode)
	if logDigest {
		logger.Printf("%s_failed code=%s code_sha8=%s retry_after_ms=%d code_len=%d", op,
			string(registryErr.Code), digest, retryMs, codeLen)
		return
	}
	logger.Printf("%s_failed code=%s retry_after_ms=%d code_len=%d", op,
		string(registryErr.Code), retryMs, codeLen)
}

// codeFingerprint 返回规范化后的码长度与跨端对照用的短指纹（SHA-256 前 4 字节 = 8 hex），
// 与宿主 `srp_require_code_failed … sha8=` 同源。码本身仍不进日志。
func codeFingerprint(raw string) (length int, digest string) {
	canonical, ok := registry.NormalizePairCode(raw)
	if !ok {
		return 0, "invalid"
	}
	sum := sha256.Sum256([]byte(canonical))
	return len(canonical), hex.EncodeToString(sum[:4])
}

func replyRegistryError(conn wire.Conn, seq uint64, err error, logger Logger) {
	var registryErr *registry.Error
	if errors.As(err, &registryErr) {
		retryMs := uint32(0)
		if registryErr.RetryAfter > 0 {
			retryMs = uint32(registryErr.RetryAfter / time.Millisecond)
		}
		replyError(conn, seq, registryErr.Code, registryErr.Msg, retryMs, logger)
		return
	}
	replyError(conn, seq, protocol.ErrorInternal, err.Error(), 0, logger)
}

func replyError(conn wire.Conn, seq uint64, code protocol.ErrorCode, message string, retryAfterMs uint32, logger Logger) {
	send(conn, protocol.MsgSignalingError, seq, protocol.SignalingError{
		Code:         string(code),
		Message:      message,
		RetryAfterMs: retryAfterMs,
	}, logger)
}

// send 序列化并写出一条消息。写失败必须留痕（QA F3）：连接已断时上层靠这条日志定位，
// 吞掉错误会让「服务器以为回了、客户端永远等」变成无法排查的静默故障。
// seq 是请求信封的序号（0 = 不写该键）：回复原样回显，客户端据此丢弃迟到回复。
func send(conn wire.Conn, id protocol.MsgID, seq uint64, value any, logger Logger) {
	envelope, err := NewEnvelope(id, value)
	if err != nil {
		errorf(logger, "encode id=%d failed: %v", id, err)
		return
	}
	envelope.Seq = seq
	raw, err := json.Marshal(envelope)
	if err != nil {
		errorf(logger, "encode envelope id=%d failed: %v", id, err)
		return
	}
	if err := writeMessage(conn, raw); err != nil {
		errorf(logger, "send id=%d failed: %v", id, err)
	}
}
