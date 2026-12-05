package stun

import (
	"context"
	"errors"
	"net"
	"sync"
)

// Server 是 STUN 响应器：主端口 + 一个"另一端口"（RFC 5780 的 OTHER-ADDRESS 用它）。
//
// 为什么要两块端口而不是一块：映射行为测试的全部意义在于"同一个 socket 换一个目标再问
// 一次，看公网端口变不变"。目标端口的差异是**唯一**能在单 IP 服务器上做出的目标差异
// （端口相关型 NAT 正是我们最需要识别的那一类）。所以第二块端口不是优化项，是判据的输入。
type Server struct {
	primary   *net.UDPConn
	alternate *net.UDPConn
	cancel    context.CancelFunc
	done      chan struct{}
}

// Addr 返回主端口实际绑定地址。
func (s *Server) Addr() net.Addr { return s.primary.LocalAddr() }

// AlternateAddr 返回另一端口；第二个端口没绑上时返回 nil（客户端会拿到 Unknown 的映射行为）。
func (s *Server) AlternateAddr() net.Addr {
	if s.alternate == nil {
		return nil
	}
	return s.alternate.LocalAddr()
}

func (s *Server) Close() error {
	s.cancel()
	_ = s.primary.Close()
	if s.alternate != nil {
		_ = s.alternate.Close()
	}
	<-s.done
	return nil
}

// Start 绑定主端口，并尽力绑定 port+1（主端口为 0 时用内核给主端口分配的端口 +1）。
// 第二块端口绑不上**不算启动失败**：STUN 的地址回显照常可用，只是映射行为会报 Unknown，
// 客户端应当按"照常打洞、照常 3 秒回退"处理（见 NatMapping 的零值语义）。
func Start(ctx context.Context, addr string, logf func(string, ...any)) (*Server, error) {
	const alternatePortOffset = 1
	if logf == nil {
		logf = func(string, ...any) {}
	}
	udpAddr, err := net.ResolveUDPAddr("udp", addr)
	if err != nil {
		return nil, err
	}
	primary, err := net.ListenUDP("udp", udpAddr)
	if err != nil {
		return nil, err
	}

	var alternate *net.UDPConn
	primaryPort := primary.LocalAddr().(*net.UDPAddr).Port
	alternateAddr := &net.UDPAddr{IP: udpAddr.IP, Port: primaryPort + alternatePortOffset}
	if bound, altErr := net.ListenUDP("udp", alternateAddr); altErr == nil {
		alternate = bound
	} else {
		logf("stun_alternate=off port=%d err=%v（客户端会把 NAT 映射行为报成 Unknown）",
			alternateAddr.Port, altErr)
	}

	runCtx, cancel := context.WithCancel(ctx)
	server := &Server{primary: primary, alternate: alternate, cancel: cancel, done: make(chan struct{})}
	go server.serve(runCtx)
	return server, nil
}

func (s *Server) serve(ctx context.Context) {
	defer close(s.done)
	var readers sync.WaitGroup
	for _, entry := range s.conns() {
		readers.Add(1)
		go func(conn *net.UDPConn, other *net.UDPAddr) {
			defer readers.Done()
			s.readLoop(ctx, conn, other)
		}(entry.conn, entry.other)
	}
	<-ctx.Done() // Close 关掉 socket，读循环随之返回
	readers.Wait()
}

type listener struct {
	conn  *net.UDPConn
	other *net.UDPAddr
}

// conns 列出参与的端口，并给每块端口配好它在 OTHER-ADDRESS 里该推荐的目标。
// 从哪块端口问，就推**另一块** —— 这样"换端口再问"在两个方向上都成立。
func (s *Server) conns() []listener {
	list := []listener{{s.primary, portAddr(s.alternate)}}
	if s.alternate != nil {
		list = append(list, listener{s.alternate, portAddr(s.primary)})
	}
	return list
}

// portAddr 取一块**本机已绑定**端口的地址。绑在通配地址上时取不到对外 IP，
// 这种情况返回 nil，客户端据 OTHER-ADDRESS 缺失退回"端口 +1"的约定（见 stun.hpp）。
func portAddr(conn *net.UDPConn) *net.UDPAddr {
	if conn == nil {
		return nil
	}
	bound := conn.LocalAddr().(*net.UDPAddr)
	if bound.IP == nil || bound.IP.IsUnspecified() {
		return nil
	}
	return &net.UDPAddr{IP: bound.IP, Port: bound.Port}
}

func (s *Server) readLoop(ctx context.Context, conn *net.UDPConn, other *net.UDPAddr) {
	buffer := make([]byte, 1500)
	for {
		read, from, err := conn.ReadFromUDP(buffer)
		if err != nil {
			if ctx.Err() != nil || errors.Is(err, net.ErrClosed) {
				return
			}
			// 单条坏包（例如对端端口已关导致 ICMP）不打断服务。
			continue
		}
		reply, ok := BindingSuccess(buffer[:read], from, other)
		if !ok {
			continue
		}
		// 写失败只影响这一次探测：客户端会重发（打洞阶段本来就是多轮）。
		_, _ = conn.WriteToUDP(reply, from)
	}
}
