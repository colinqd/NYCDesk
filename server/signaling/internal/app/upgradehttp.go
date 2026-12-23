package app

import (
	"bufio"
	"io"
	"net"
	"net/http"
	"os"
	"path"
	"path/filepath"
	"strings"
	"sync"
	"time"
)

// 升级清单与产物由**信令进程**托管，不是入口分流器：muxd 不终止 TLS（它只搬字节），
// 所以 https://<入口>/upgrade/… 的握手发生在信令这一端。把静态托管放在这里，
// 客户端拿到的就是一条真正的 TLS 连接，与"清单必须 https"这条契约对得上。
//
// 分流方式：TLS 握手之后窥探首字节。`GET `/`HEAD ` 当 HTTP 处理，其余原样交回
// ndjson 信令解析。只对 ndjson transport 生效 —— WS transport 的握手本身就是
// `GET /… Upgrade: websocket`，在这里抢会让 WS 部署整体不可用。
const (
	upgradePathPrefix = "/upgrade/"
	upgradePeekBytes  = 5
	// upgradeWriteTimeout 是响应体单次 Write 的续期上限（不是整条响应的总时长）：
	// 大 tarball 在慢链路上可以下载几分钟，只要每次写都有进展就不该被截断（S-04）。
	upgradeWriteTimeout = 30 * time.Second
)

func isUpgradeHTTPPrefix(prefix []byte) bool {
	text := string(prefix)
	return strings.HasPrefix(text, "GET ") || strings.HasPrefix(text, "HEAD ")
}

// replayConn 把已经读进 bufio 的字节还给上层：窥探不能丢掉连接开头，
// 否则 ndjson 解析会从半条消息中间开始（表现是"第一次请求就非法"）。
type replayConn struct {
	net.Conn
	reader *bufio.Reader
}

func (c *replayConn) Read(b []byte) (int, error) { return c.reader.Read(b) }

// upgradeHandler 是 /upgrade/ 的静态服务。安全边界与 muxd 那份一致，只是换成
// net/http 的写法：只 GET/HEAD、只发 root 里的普通文件、防穿越与符号链接逃逸。
type upgradeHandler struct {
	root         string
	rootResolved string
	logger       Logger
}

func newUpgradeHandler(dir string, logger Logger) (*upgradeHandler, error) {
	resolved, err := filepath.EvalSymlinks(dir)
	if err != nil {
		return nil, err
	}
	info, err := os.Stat(resolved)
	if err != nil || !info.IsDir() {
		return nil, errNotDirectory
	}
	return &upgradeHandler{root: dir, rootResolved: resolved, logger: logger}, nil
}

func (h *upgradeHandler) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodGet && r.Method != http.MethodHead {
		w.Header().Set("Allow", "GET, HEAD")
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}
	file, status, reason := h.resolve(r.URL.Path)
	if status != 0 {
		http.Error(w, http.StatusText(status), status)
		if h.logger != nil {
			h.logger.Printf("event=upgrade_http_reject method=%s path=%q status=%d reason=%s",
				r.Method, r.URL.Path, status, reason)
		}
		return
	}
	handle, err := os.Open(file)
	if err != nil {
		http.Error(w, "not found", http.StatusNotFound)
		return
	}
	defer handle.Close()
	info, err := handle.Stat()
	if err != nil || !info.Mode().IsRegular() {
		http.Error(w, "not found", http.StatusNotFound)
		return
	}
	if h.logger != nil {
		h.logger.Printf("event=upgrade_http_get method=%s path=%q bytes=%d", r.Method, r.URL.Path, info.Size())
	}
	w.Header().Set("Content-Type", contentTypeFor(nameOf(file)))
	if strings.HasSuffix(nameOf(file), "manifest.json") {
		// 清单是"要不要升级"的唯一依据：缓存一份旧的会让检查结果与发布状态不一致。
		w.Header().Set("Cache-Control", "no-store")
	}
	http.ServeContent(w, r, nameOf(file), info.ModTime(), handle)
}

func nameOf(file string) string { return filepath.Base(file) }

// resolve 把 URL 路径翻成一个确认在 root 里的文件。
//
// 两套清理都要做：先按 URL 语义看 `..` 与编码，再按文件系统语义用 EvalSymlinks
// 确认解析后的真实路径仍在 root 里（符号链接/目录联接逃逸只有后者挡得住）。
func (h *upgradeHandler) resolve(requestPath string) (string, int, string) {
	if strings.ContainsRune(requestPath, 0) {
		return "", http.StatusBadRequest, "nul_byte"
	}
	if !strings.HasPrefix(requestPath, upgradePathPrefix) {
		return "", http.StatusNotFound, "not_upgrade_path"
	}
	relative := strings.TrimPrefix(requestPath, upgradePathPrefix)
	if relative == "" || relative == "." {
		return "", http.StatusNotFound, "not_a_file"
	}
	if path.IsAbs(relative) || strings.Contains(relative, "..") || strings.Contains(relative, "\\") {
		return "", http.StatusBadRequest, "traversal"
	}
	candidate := filepath.Join(h.root, filepath.FromSlash(relative))
	resolved, err := filepath.EvalSymlinks(candidate)
	if err != nil {
		return "", http.StatusNotFound, "not_found"
	}
	rootWithSeparator := h.rootResolved + string(filepath.Separator)
	if resolved != h.rootResolved && !strings.HasPrefix(resolved, rootWithSeparator) {
		return "", http.StatusForbidden, "symlink_escape"
	}
	return resolved, 0, ""
}

// writeDeadlineWriter 在每次 Write 前把写 deadline 续到 now+timeout。
//
// 为什么不用整条连接的 SetDeadline：那会把 TLS 握手超时（默认 5s）变成整个响应体的
// 绝对截止时间，大于 5s 的 tarball 下载必然被截断（S-04）。按块续期既能挡住完全
// 不读数据的僵死客户端，又不会误杀慢但持续有进展的下载。
type writeDeadlineWriter struct {
	http.ResponseWriter
	controller *http.ResponseController
	timeout    time.Duration
}

func (w *writeDeadlineWriter) Write(p []byte) (int, error) {
	if w.controller != nil && w.timeout > 0 {
		_ = w.controller.SetWriteDeadline(time.Now().Add(w.timeout))
	}
	return w.ResponseWriter.Write(p)
}

// serveUpgradeConn 把一条已完成 TLS 握手的连接当 HTTP 处理。
//
// 用 http.Serve + 单连接 listener 而不是自己写响应：HEAD 的语义（有头无体）、
// Range、条件请求这些细节都由标准库负责，手写只会漏掉其中一条。
//
// headerTimeout 只约束读请求头（ReadHeaderTimeout）；响应体写方向由 writeTimeout
// 按块续期。整条连接不再设绝对 deadline。
func serveUpgradeConn(conn net.Conn, reader *bufio.Reader, handler *upgradeHandler, headerTimeout, writeTimeout time.Duration) {
	listener := &singleConnListener{conn: &replayConn{Conn: conn, reader: reader}, done: make(chan struct{})}
	server := &http.Server{
		Handler: http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			handler.ServeHTTP(&writeDeadlineWriter{
				ResponseWriter: w,
				controller:     http.NewResponseController(w),
				timeout:        writeTimeout,
			}, r)
		}),
		ReadHeaderTimeout: headerTimeout,
		// Serve 把连接交给自己的 goroutine 之后立刻返回，而调用方紧接着就 Close 了底层连接
		// —— 响应还没写完就被关掉，客户端看到的是 `unexpected EOF`。所以这里必须等到
		// 这条连接真的结束（Closed/Hijacked）才让 Accept 返回，Serve 才能收工。
		ConnState: func(_ net.Conn, state http.ConnState) {
			if state == http.StateClosed || state == http.StateHijacked {
				listener.finish()
			}
		},
	}
	_ = server.Serve(listener)
}

// singleConnListener 只交出唯一一条连接，随后 EOF：一条 TLS 连接上只处理一个 HTTP 请求
// （升级下载是一次性请求，keep-alive 没有收益，还会让连接生命周期变复杂）。
type singleConnListener struct {
	conn  net.Conn
	done  chan struct{}
	once  sync.Once
	first bool
}

func (l *singleConnListener) Accept() (net.Conn, error) {
	if !l.first {
		l.first = true
		return l.conn, nil
	}
	<-l.done
	return nil, io.EOF
}

func (l *singleConnListener) finish() { l.once.Do(func() { close(l.done) }) }

func (l *singleConnListener) Close() error   { return nil }
func (l *singleConnListener) Addr() net.Addr { return l.conn.LocalAddr() }

func contentTypeFor(name string) string {
	lower := strings.ToLower(name)
	switch {
	case strings.HasSuffix(lower, ".json"):
		return "application/json"
	case strings.HasSuffix(lower, ".tar.gz"), strings.HasSuffix(lower, ".tgz"):
		return "application/gzip"
	case strings.HasSuffix(lower, ".apk"):
		return "application/vnd.android.package-archive"
	case strings.HasSuffix(lower, ".sha256"), strings.HasSuffix(lower, ".txt"):
		return "text/plain; charset=utf-8"
	default:
		return "application/octet-stream"
	}
}

var errNotDirectory = &upgradeConfigError{"-upgrade-dir 不是目录"}

type upgradeConfigError struct{ message string }

func (e *upgradeConfigError) Error() string { return e.message }
