package wire

import (
	"bufio"
	"crypto/tls"
	"crypto/x509"
	"encoding/pem"
	"errors"
	"fmt"
	"net"
	"os"
	"strings"
	"sync"
	"time"

	"nycdesk/signaling/internal/secure"
)

// 信令承载的 TLS 层（P1-1）。
//
// 分层理由：TLS 只包裹**字节流**，NDJSON / WebSocket 两种承载继续跑在其上，
// 因此 `--transport` 与 `--tls-*` 正交（4 种组合都成立，冒烟脚本按需组合）。
// 业务层（app.Serve / registry）完全不知道有没有 TLS——这是能把安全层
// 当"装饰器"来验收的前提（v1.1 D2）。
//
// 三条硬约束：
//  1. **默认只允许 TLS 1.3**：`MinVersion` 的零值即 1.3；显式 1.2 仅供
//     Win10 1809 / Server 2019 这类没有 TLS 1.3 的部署（D-026）。
//     `< 1.2`（1.0/1.1）在构造期就报错；服务端从不"自动降级"——
//     只有显式配置 1.2 时才放开 1.2。
//  2. **默认拒绝明文**：开启 TLS 后，Accept 出来的连接首字节不是 TLS handshake
//     record 时立刻关闭（`ErrPlaintext`）。不做这一步的话，「明文客户端连上 TLS 端口」
//     的失败会表现为握手阶段的一堆 SSL 错误，运维看到的日志是
//     「tls: first record does not look like a TLS handshake」——没人能一眼看出
//     「有客户端还在跑明文版本」。
//  3. **服务端不校验客户端证书**（RequireClientCert 默认 false，见 P1-1 要点 2）：
//     P1 的客户端身份由配对码 + SRP（P1-4）在应用层建立，信令服务器不是 CA。

// DefaultHandshakeTimeout 握手超时默认值。
//
// 为什么需要它：TLS 握手是**对端可控**的有限状态机（半开 TCP、只发半个 ClientHello、
// 协商到一半卡住）。没有超时，攻击者用几百条挂起连接就能把 goroutine 与 fd 吃满。
const DefaultHandshakeTimeout = 5 * time.Second

// tlsRecordHandshake TLS 记录层的 handshake 内容类型（RFC 8446 §5.1）。
// ClientHello 永远是第一条记录，因此"首字节 == 0x16"是明文的可靠反证。
const tlsRecordHandshake byte = 0x16

// ErrPlaintext 开启 TLS 后收到非 TLS 流量（明文客户端 / 端口扫描 / 用错端口）。
//
// 单独一个哨兵错误：它需要在日志里被归成 `TLS_PLAINTEXT_REJECTED` 而不是
// 「握手失败」——前者要人去看是不是有个旧客户端没升级，后者才是证书/套件问题。
var ErrPlaintext = errors.New("wire: 明文连接被拒绝（该端口要求 TLS）")

// TLSConfig 服务端 TLS 参数（CertFile/KeyFile/MinVersion/RequireClientCert）。
type TLSConfig struct {
	// CertFile / KeyFile 服务端证书与私钥（PEM）。两者必须同时提供。
	CertFile string
	KeyFile  string
	// MinVersion 最低 TLS 版本，0 = tls.VersionTLS13；低于 1.2 一律拒绝
	// （1.2 仅在 1809 回退部署里显式设置）。
	MinVersion uint16
	// RequireClientCert 要求客户端出示证书（**只要求出示，不做链校验**）。
	// P1 恒为 false，除非未来引入设备证书才有意义。
	RequireClientCert bool
	// HandshakeTimeout 首字节探测 + 握手的超时，0 = DefaultHandshakeTimeout。
	HandshakeTimeout time.Duration
	// OnReject 连接在握手前被拒（明文/超时）时的回调，用于落日志。
	// 由 app 注入，wire 自己不依赖 log 包（保持可离线单测）。
	OnReject func(remote net.Addr, reason error)
}

// HandshakeTimeoutOrDefault 返回生效的握手超时。
func (c TLSConfig) HandshakeTimeoutOrDefault() time.Duration {
	if c.HandshakeTimeout > 0 {
		return c.HandshakeTimeout
	}
	return DefaultHandshakeTimeout
}

// BuildServerTLSConfig 把 TLSConfig 变成 *tls.Config（唯一构造点，app 与测试共用）。
func BuildServerTLSConfig(cfg TLSConfig) (*tls.Config, error) {
	if cfg.CertFile == "" || cfg.KeyFile == "" {
		return nil, errors.New("wire: TLS 需要同时提供证书与私钥（--tls-cert / --tls-key）")
	}
	minVersion := cfg.MinVersion
	if minVersion == 0 {
		minVersion = tls.VersionTLS13
	}
	if minVersion < tls.VersionTLS12 {
		return nil, fmt.Errorf("wire: 最低 TLS 版本不得低于 1.2，拒绝 MinVersion=%s（1.0/1.1 不支持）", VersionName(minVersion))
	}
	pair, err := tls.LoadX509KeyPair(cfg.CertFile, cfg.KeyFile)
	if err != nil {
		return nil, fmt.Errorf("wire: 加载服务端证书失败（cert=%s key=%s）：%w", cfg.CertFile, cfg.KeyFile, err)
	}
	out := &tls.Config{
		Certificates: []tls.Certificate{pair},
		MinVersion:   minVersion,
		// 关闭 TLS 1.3 session ticket：Windows Schannel 客户端把握手后立即到达的
		// NewSessionTicket 当成 renegotiation，DecryptMessage 返回
		// SEC_E_DECRYPT_FAILURE / SEC_E_CONTEXT_EXPIRED，导致原生 host/client
		// （E7 --via-signaling）读不到 register/lookup 的回复。信令是一条长连接的
		// 一次建立，会话恢复没有收益；关闭 ticket 不降低任何安全性。
		SessionTicketsDisabled: true,
	}
	if cfg.RequireClientCert {
		// RequireAnyClientCert：只校验「出示了证书」，不校验签发者。
		// 若要真正做 mTLS 需配 ClientCAs，那会变成「给每台设备发一个信令账户」，
		// 与「无账号、配对码直连」的产品形态冲突（v1.1 §2 决策 7）。
		out.ClientAuth = tls.RequireAnyClientCert
	}
	return out, nil
}

// ServerCertPin 计算证书文件里**签发 CA（中间 CA）**的 SPKI 指纹 —— 客户端要钉的就是它。
//
// 启动日志与部署脚本都用这个值做人工核对，所以它必须与客户端校验的对象逐字节一致：
// 同一个 cert.pem，客户端钉的、日志里打的、install-signaling.sh 推导的，必须是同一个 pin。
// 文件里只有叶子（没有随链发中间 CA）时返回错误——这种部署在切换后连新客户端都过不了，
// 让它在启动日志里就暴露，比等运维从客户端那侧看到"连不上"要早得多。
func ServerCertPin(certFile string) (secure.Fingerprint, error) {
	raw, err := os.ReadFile(certFile)
	if err != nil {
		return secure.Fingerprint{}, fmt.Errorf("wire: 读证书失败 %s：%w", certFile, err)
	}
	chain, err := parsePEMCertificates(raw)
	if err != nil {
		return secure.Fingerprint{}, err
	}
	issuer, err := secure.IssuingCA(chain)
	if err != nil {
		return secure.Fingerprint{}, fmt.Errorf("wire: %s 里没有签发叶子的 CA：%w", certFile, err)
	}
	return secure.FingerprintCertificate(issuer)
}

// parsePEMCertificates 按顺序解析 PEM 文件里全部 CERTIFICATE 块。
// 顺序即服务端发送顺序：第一张是叶子，其余是签发链。
func parsePEMCertificates(raw []byte) ([]*x509.Certificate, error) {
	var chain []*x509.Certificate
	rest := raw
	for {
		var block *pem.Block
		block, rest = pem.Decode(rest)
		if block == nil {
			break
		}
		if block.Type != "CERTIFICATE" {
			continue
		}
		cert, err := x509.ParseCertificate(block.Bytes)
		if err != nil {
			return nil, fmt.Errorf("wire: 解析证书失败：%w", err)
		}
		chain = append(chain, cert)
	}
	if len(chain) == 0 {
		return nil, errors.New("wire: PEM 中没有 CERTIFICATE 块")
	}
	return chain, nil
}

// NewTLSListener 用给定配置包裹一个已监听套接字（P1-1 冻结签名）。
//
// 返回的 Listener 额外做两件事：
//   - 每条新连接的**首字节**做 TLS record 检查（见 firstByteGuard），明文直接关闭；
//   - 拒绝不影响 Accept 循环：一个扫描器连上来不会把服务打停（只记 OnReject）。
//
// 失败（证书缺失/MinVersion<1.2）在构造期返回错误：让 `--tls-min 1.1` 这类
// 误配置**在启动时**失败，而不是等到第一个客户端连进来才发现。
func NewTLSListener(inner net.Listener, cfg TLSConfig) (net.Listener, error) {
	if inner == nil {
		return nil, errors.New("wire: NewTLSListener 需要非 nil 的内层 Listener")
	}
	serverConfig, err := BuildServerTLSConfig(cfg)
	if err != nil {
		return nil, err
	}
	return &tlsListener{inner: inner, cfg: cfg, server: serverConfig}, nil
}

// tlsListener 见 NewTLSListener。
type tlsListener struct {
	inner  net.Listener
	cfg    TLSConfig
	server *tls.Config
}

func (l *tlsListener) Accept() (net.Conn, error) {
	raw, err := l.inner.Accept()
	if err != nil {
		return nil, err
	}
	guard := &firstByteGuard{
		Conn:    raw,
		reader:  bufio.NewReaderSize(raw, 512),
		timeout: l.cfg.HandshakeTimeoutOrDefault(),
		report:  l.cfg.OnReject,
	}
	// 注意：这里**不**立刻 handshake。握手是阻塞操作，放在 Accept 里会让
	// 一条挂起的连接堵住整个 accept 循环（经典 slowloris）。真正的握手由
	// app 的 per-connection goroutine 通过 Handshake() 带超时完成。
	return tls.Server(guard, l.server), nil
}

func (l *tlsListener) Close() error   { return l.inner.Close() }
func (l *tlsListener) Addr() net.Addr { return l.inner.Addr() }

// firstByteGuard 在第一次 Read（即 TLS 握手的第一步）时检查首字节。
//
// 为什么用 bufio 而不是 Peek 底层：net.Conn 没有 Peek；用 bufio 包一层后
// 消费掉的字节仍能从 reader 读出来，握手数据不会丢。
type firstByteGuard struct {
	net.Conn
	reader  *bufio.Reader
	timeout time.Duration
	report  func(remote net.Addr, reason error)

	once    sync.Once
	failure error
}

func (g *firstByteGuard) Read(p []byte) (int, error) {
	g.once.Do(g.inspect)
	if g.failure != nil {
		return 0, g.failure
	}
	return g.reader.Read(p)
}

// inspect 读第一个字节并判断是不是 TLS handshake record。
func (g *firstByteGuard) inspect() {
	if g.timeout > 0 {
		if err := g.Conn.SetReadDeadline(time.Now().Add(g.timeout)); err == nil {
			defer func() { _ = g.Conn.SetReadDeadline(time.Time{}) }()
		}
	}
	head, err := g.reader.Peek(1)
	if err != nil {
		g.failure = fmt.Errorf("wire: 读取首字节失败：%w", err)
	} else if head[0] != tlsRecordHandshake {
		g.failure = fmt.Errorf("%w：首字节 0x%02x", ErrPlaintext, head[0])
	}
	if g.failure != nil && g.report != nil {
		g.report(g.Conn.RemoteAddr(), g.failure)
	}
}

// Handshake 对（已被 NewTLSListener 包裹的）连接带超时完成握手。
//
// 非 TLS 连接是 no-op：app 的 per-connection 分支因此不需要区分两种模式，
// 也就不会有「明文模式下误调用 TLS 逻辑」的分支遗漏。
func Handshake(conn net.Conn, timeout time.Duration) error {
	tlsConn, ok := conn.(*tls.Conn)
	if !ok {
		return nil
	}
	if timeout <= 0 {
		timeout = DefaultHandshakeTimeout
	}
	if err := conn.SetDeadline(time.Now().Add(timeout)); err != nil {
		return fmt.Errorf("wire: 设置握手超时失败：%w", err)
	}
	defer func() {
		// 握手结束后必须清掉 deadline：否则业务阶段的读写会在这个时刻被动超时，
		// 表现为「连上 5s 后一切正常但下一条消息永远收不到」——极难排查。
		_ = conn.SetDeadline(time.Time{})
	}()
	return tlsConn.Handshake()
}

// DialTLS 建立一条 TLS 1.3 客户端连接（signtool / 测试夹具共用）。
//
// timeout 同时覆盖 TCP 建连与握手（tls.DialWithDialer 的语义），
// 这样「对面挂了」与「对面证书不对」都能在同一个超时内失败。
func DialTLS(addr string, cfg *tls.Config, timeout time.Duration) (net.Conn, error) {
	if cfg == nil {
		return nil, errors.New("wire: DialTLS 需要非 nil 的 tls.Config")
	}
	if timeout <= 0 {
		timeout = DefaultHandshakeTimeout
	}
	dialer := &net.Dialer{Timeout: timeout}
	conn, err := tls.DialWithDialer(dialer, "tcp", addr, cfg)
	if err != nil {
		return nil, StatusFromTLSError(err)
	}
	return conn, nil
}

// ConnectionVersionName 取一条已握手 TLS 连接的版本名（日志用）。
func ConnectionVersionName(conn net.Conn) string {
	if tlsConn, ok := conn.(*tls.Conn); ok {
		return VersionName(tlsConn.ConnectionState().Version)
	}
	return ""
}

// VersionName 把 tls.VersionXxx 转成 "1.2" / "1.3" 这类可读名。
func VersionName(version uint16) string {
	switch version {
	case tls.VersionTLS10:
		return "1.0"
	case tls.VersionTLS11:
		return "1.1"
	case tls.VersionTLS12:
		return "1.2"
	case tls.VersionTLS13:
		return "1.3"
	default:
		return fmt.Sprintf("0x%04x", version)
	}
}

// TLSFailure 握手失败的**可诊断**分类。
//
// 为什么不用裸 error：信令的四种 TLS 失败在运维眼里都是「连不上」，
// 但处置动作完全不同（升级客户端 / 换 pin / 换证书 / 查网络）。
// 抽出 Code 之后，日志与 signtool 的 JSON 输出可以用同一套字符串。
type TLSFailure struct {
	Code   string // TLS_PLAINTEXT_REJECTED | TLS_PIN_MISMATCH | TLS_VERSION_REJECTED | TLS_NO_PIN | TLS_HANDSHAKE_FAILED
	Detail string
	Err    error
}

// 失败分类码（与 reports/p1-1-tls.md 的表格逐字一致）。
const (
	FailurePlaintextRejected = "TLS_PLAINTEXT_REJECTED"
	FailurePinMismatch       = "TLS_PIN_MISMATCH"
	FailureVersionRejected   = "TLS_VERSION_REJECTED"
	FailureNoPin             = "TLS_NO_PIN"
	FailureHandshake         = "TLS_HANDSHAKE_FAILED"
	// FailureChainIncomplete 对端只发了叶子、没有随链发中间 CA（钉中间 CA 之后新增的失效模式）。
	// 单独一个码而不是并进 TLS_HANDSHAKE_FAILED：它的处置动作是"把服务端 cert.pem 补成
	// 叶子+中间"，与"连不上/版本不对/pin 不符"完全不同。Android 的 TlsPin 与 native 的
	// stderr 用同一个字符串，三端日志可以直接对照。
	FailureChainIncomplete = "TLS_CHAIN_INCOMPLETE"
)

func (f TLSFailure) Error() string {
	if f.Detail == "" {
		return f.Code
	}
	return f.Code + ": " + f.Detail
}

func (f TLSFailure) Unwrap() error { return f.Err }

// Is 让 `errors.Is(failure, ErrPlaintext)` 这类判断在包过 TLSFailure 之后仍然成立。
func (f TLSFailure) Is(target error) bool {
	if f.Err == nil {
		return false
	}
	return errors.Is(f.Err, target)
}

// StatusFromTLSError 把握手/拨号错误归类成 TLSFailure（分类只影响日志，不影响安全判定）。
func StatusFromTLSError(err error) TLSFailure {
	if err == nil {
		return TLSFailure{}
	}
	switch {
	case errors.Is(err, ErrPlaintext):
		return TLSFailure{Code: FailurePlaintextRejected, Detail: err.Error(), Err: err}
	case errors.Is(err, secure.ErrNoPin):
		return TLSFailure{Code: FailureNoPin, Detail: err.Error(), Err: err}
	case errors.Is(err, secure.ErrPinMismatch):
		return TLSFailure{Code: FailurePinMismatch, Detail: err.Error(), Err: err}
	case errors.Is(err, secure.ErrChainIncomplete):
		return TLSFailure{Code: FailureChainIncomplete, Detail: err.Error(), Err: err}
	case looksLikeVersionRejection(err):
		return TLSFailure{Code: FailureVersionRejected, Detail: err.Error(), Err: err}
	default:
		return TLSFailure{Code: FailureHandshake, Detail: err.Error(), Err: err}
	}
}

// looksLikeVersionRejection 识别"对端只支持低版本 TLS"这一类错误。
//
// 匹配字符串是**尽力而为**：crypto/tls 没有导出对应的哨兵错误，
// 客户端侧是服务端 alert（"protocol version not supported"），
// 服务端侧是 "client offered only unsupported versions: [...]"。
// 分类错了最坏情况是日志码不准，不会导致放行——因此可以接受字符串匹配。
func looksLikeVersionRejection(err error) bool {
	text := strings.ToLower(err.Error())
	return strings.Contains(text, "protocol version not supported") ||
		strings.Contains(text, "unsupported versions") ||
		strings.Contains(text, "no supported versions satisfy")
}

// ClientCertificateFingerprint 取一条已握手连接的**对端**叶子证书指纹（诊断用）。
//
// RequireClientCert=false 时返回零值 + false：这不是错误，只是对端没给证书。
func ClientCertificateFingerprint(conn net.Conn) (secure.Fingerprint, bool) {
	tlsConn, ok := conn.(*tls.Conn)
	if !ok {
		return secure.Fingerprint{}, false
	}
	state := tlsConn.ConnectionState()
	if len(state.PeerCertificates) == 0 {
		return secure.Fingerprint{}, false
	}
	fingerprint, err := secure.FingerprintCertificate(state.PeerCertificates[0])
	if err != nil {
		return secure.Fingerprint{}, false
	}
	return fingerprint, true
}
