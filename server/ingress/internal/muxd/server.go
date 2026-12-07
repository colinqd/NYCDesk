package muxd

import (
	"context"
	"fmt"
	"io"
	"log"
	"net"
	"os"
	"path/filepath"
	"sync"
	"time"
)

// Config 是一条入口的全部参数。字段与线上那台 `muxd` 的 -flag 一一对应
// （-listen / -signaling / -tunnel / -sni-prefix），中继那条是新增的 -relay。
type Config struct {
	Listen    string
	Signaling string
	Tunnel    string
	SNIPrefix string
	Relay     string
	// UpgradeDir 非空时，命中"中继前导"分支的 HTTP 请求会改为从该目录发静态文件
	// （路径前缀 /upgrade/）。空 = 入口不托管升级产物（默认，不影响任何既有部署）。
	UpgradeDir string
	// SniffTimeout 是"等首字节/ClientHello"的预算。开着它，一个只连不发的扫描器
	// 不会永久占着一个连接槽；也给不出启动期的假象。
	SniffTimeout time.Duration
	DialTimeout  time.Duration
	Logger       *log.Logger
}

// Server 是分流器的运行体。零值不可用，用 New。
type Server struct {
	cfg         Config
	listener    net.Listener
	upgradeRoot string // UpgradeDir 解析过符号链接之后的真实路径
	wg          sync.WaitGroup
}

// New 校验参数并绑定监听。
//
// 校验纪律：中继/隧道没配就是**没配**（该路流量在入口处被明确拒绝并留一行 reason），
// 而不是"配了个空字符串"——空后端的表现是每条连接都去 dial "" 然后报一个
// 看起来像网络问题的错。
func New(cfg Config) (*Server, error) {
	if cfg.Listen == "" {
		return nil, fmt.Errorf("muxd: -listen 不能为空")
	}
	if cfg.Signaling == "" {
		return nil, fmt.Errorf("muxd: -signaling 不能为空（入口至少要能送信令）")
	}
	if cfg.Tunnel != "" && cfg.SNIPrefix == "" {
		return nil, fmt.Errorf("muxd: 配了 -tunnel 就必须给 -sni-prefix（否则没有判据能选它）")
	}
	if cfg.SNIPrefix != "" && cfg.Tunnel == "" {
		return nil, fmt.Errorf("muxd: 配了 -sni-prefix 就必须给 -tunnel")
	}
	if cfg.SniffTimeout <= 0 {
		cfg.SniffTimeout = 10 * time.Second
	}
	if cfg.DialTimeout <= 0 {
		cfg.DialTimeout = 5 * time.Second
	}
	if cfg.Logger == nil {
		cfg.Logger = log.Default()
	}
	upgradeRoot := ""
	if cfg.UpgradeDir != "" {
		resolved, err := filepath.EvalSymlinks(cfg.UpgradeDir)
		if err != nil {
			// 目录不存在不该让入口起不来：一台还没发布过任何版本的服务器也能正常分流。
			cfg.Logger.Printf("event=muxd_upgrade_dir_missing dir=%s error=%q", cfg.UpgradeDir, err)
		} else {
			info, statErr := os.Stat(resolved)
			if statErr != nil || !info.IsDir() {
				return nil, fmt.Errorf("muxd: -upgrade-dir 不是目录：%s", cfg.UpgradeDir)
			}
			upgradeRoot = resolved
		}
	}
	listener, err := net.Listen("tcp", cfg.Listen)
	if err != nil {
		return nil, fmt.Errorf("muxd: 监听 %s 失败：%w", cfg.Listen, err)
	}
	return &Server{cfg: cfg, listener: listener, upgradeRoot: upgradeRoot}, nil
}

// Addr 是实际监听地址（-listen 给端口 0 时脚本靠它拿真实端口，不靠猜）。
func (s *Server) Addr() net.Addr { return s.listener.Addr() }

// Run 接受连接直到 ctx 取消；取消后关监听并等已在飞的连接处理完（长连接不主动踢，
// 与信令/中继同一口径：重启会断会话，所以重启要由运维显式做）。
func (s *Server) Run(ctx context.Context) error {
	s.cfg.Logger.Printf("event=muxd_ready listen=%s signaling=%s tunnel=%s relay=%s sni_prefix=%q",
		s.listener.Addr(), s.cfg.Signaling, orNone(s.cfg.Tunnel), orNone(s.cfg.Relay), s.cfg.SNIPrefix)
	go func() {
		<-ctx.Done()
		_ = s.listener.Close()
	}()
	for {
		conn, err := s.listener.Accept()
		if err != nil {
			if ctx.Err() != nil {
				break
			}
			s.cfg.Logger.Printf("event=muxd_accept_error error=%q", err)
			continue
		}
		s.wg.Add(1)
		go func() {
			defer s.wg.Done()
			s.handle(conn)
		}()
	}
	s.wg.Wait()
	return nil
}

// handle 走完一条连接：分流 → 拨后端 → 双向拼接。
//
// 三条出口都要关连接（成功时由 splice 关），失败时由这里的 defer 关：漏一个就是
// 文件描述符泄漏，而它在进程的 /proc/<pid>/fd 里才看得见。
func (s *Server) handle(conn net.Conn) {
	remote := conn.RemoteAddr().String()
	decision, err := Sniff(conn, s.cfg.SNIPrefix, s.cfg.SniffTimeout)
	if err != nil {
		_ = conn.Close()
		s.cfg.Logger.Printf("event=muxd_reject reason=no_first_byte remote=%s error=%q", remote, err)
		return
	}
	// 升级产物走"中继分支"里唯一一个 HTTP 例外：发布 = 把文件丢进目录。
	// 只在中继后端已配置或未配置都成立 —— 这条连接根本不会被拨到中继去。
	if decision.Route == RouteRelay && s.cfg.UpgradeDir != "" && isHTTPRequest(decision.Head) {
		root := s.upgradeRoot
		if root == "" {
			root = s.cfg.UpgradeDir
		}
		ServeUpgrade(conn, decision.Head, s.cfg.UpgradeDir, root, s.cfg.Logger)
		_ = conn.Close()
		return
	}
	backend, ok := s.backendFor(decision.Route)
	if !ok {
		_ = conn.Close()
		s.cfg.Logger.Printf("event=muxd_reject reason=backend_unconfigured route=%s remote=%s", decision.Route, remote)
		return
	}
	dialed, err := net.DialTimeout("tcp", backend, s.cfg.DialTimeout)
	if err != nil {
		_ = conn.Close()
		s.cfg.Logger.Printf("event=muxd_reject reason=backend_dial route=%s remote=%s backend=%s error=%q",
			decision.Route, remote, backend, err)
		return
	}
	s.cfg.Logger.Printf("event=muxd_route route=%s reason=%s sni=%q remote=%s backend=%s",
		decision.Route, decision.Reason, decision.SNI, remote, backend)
	splice(conn, dialed, decision.Head)
}

// backendFor 把一条路由翻成地址；没配就返回 false（调用方留 reason 并关连接）。
func (s *Server) backendFor(route Route) (string, bool) {
	switch route {
	case RouteRelay:
		return s.cfg.Relay, s.cfg.Relay != ""
	case RouteTunnel:
		return s.cfg.Tunnel, s.cfg.Tunnel != ""
	default:
		return s.cfg.Signaling, true
	}
}

// splice 把两条流接起来：先补写分流时读走的字节，再双向拷贝。
//
// 半关闭：一个方向读完后只关对方的写端（CloseWrite），不立刻双向 close——TLS 的对端
// 要先把 close_notify 读完，直接关会把最后一段数据变成 RST（客户端记成 IoError）。
// 不是 TCP（net.Pipe 这类测试夹具）时退化成整体关闭。
func splice(a, b net.Conn, head []byte) {
	done := make(chan struct{}, 2)
	copyOne := func(dst, src net.Conn) {
		defer func() { done <- struct{}{} }()
		_, _ = io.Copy(dst, src)
		closeWrite(dst)
	}
	if len(head) > 0 {
		if _, err := b.Write(head); err != nil {
			_ = a.Close()
			_ = b.Close()
			return
		}
	}
	go copyOne(b, a)
	go copyOne(a, b)
	<-done
	<-done
	_ = a.Close()
	_ = b.Close()
}

func closeWrite(conn net.Conn) {
	type closeWriter interface{ CloseWrite() error }
	if cw, ok := conn.(closeWriter); ok {
		_ = cw.CloseWrite()
	}
}

func orNone(text string) string {
	if text == "" {
		return "off"
	}
	return text
}
