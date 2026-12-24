package app

// 升级托管在**信令**这一端：入口 muxd 不终止 TLS，把静态文件挂在它上面只能以明文提供，
// 与"清单必须 https"直接冲突（NYCD-162 第三轮缺陷 1）。
// 这里测的是"TLS 握手之后看到的是一个 HTTP 请求"这条分流，以及托管本身的安全边界。
// 用白盒（package app）是因为 handler 与分流判据刻意不导出：外部不该知道托管细节。

import (
	"bufio"
	"bytes"
	"context"
	"io"
	"log"
	"net"
	"net/http"
	"net/http/httptest"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strings"
	"testing"
	"time"
)

func upgradeFixture(t *testing.T) string {
	t.Helper()
	root := t.TempDir()
	if err := os.WriteFile(filepath.Join(root, "manifest.json"), []byte(`{"schema":1}`), 0o644); err != nil {
		t.Fatalf("写清单失败：%v", err)
	}
	if err := os.WriteFile(filepath.Join(root, "server.tar.gz"), []byte("gz"), 0o644); err != nil {
		t.Fatalf("写产物失败：%v", err)
	}
	if err := os.MkdirAll(filepath.Join(root, "sub"), 0o755); err != nil {
		t.Fatalf("建子目录失败：%v", err)
	}
	return root
}

func mustUpgradeHandler(t *testing.T, root string) *upgradeHandler {
	t.Helper()
	handler, err := newUpgradeHandler(root, log.New(io.Discard, "", 0))
	if err != nil {
		t.Fatalf("构造 handler 失败：%v", err)
	}
	return handler
}

func TestUpgradeHandlerServesManifestUncached(t *testing.T) {
	handler := mustUpgradeHandler(t, upgradeFixture(t))
	recorder := httptest.NewRecorder()
	handler.ServeHTTP(recorder, httptest.NewRequest(http.MethodGet, "/upgrade/manifest.json", nil))
	if recorder.Code != http.StatusOK {
		t.Fatalf("应 200，实际 %d", recorder.Code)
	}
	if got := recorder.Header().Get("Cache-Control"); got != "no-store" {
		t.Fatalf("清单必须 no-store，实际 %q", got)
	}
	if got := recorder.Header().Get("Content-Type"); !strings.Contains(got, "application/json") {
		t.Fatalf("内容类型不对：%q", got)
	}
	if recorder.Body.String() != `{"schema":1}` {
		t.Fatalf("响应体不对：%q", recorder.Body.String())
	}

	// 产物本身不变（tar.gz 是不可变的：靠 manifest 里的哈希换版本，不靠缓存策略）。
	recorder = httptest.NewRecorder()
	handler.ServeHTTP(recorder, httptest.NewRequest(http.MethodGet, "/upgrade/server.tar.gz", nil))
	if recorder.Code != http.StatusOK || recorder.Header().Get("Cache-Control") == "no-store" {
		t.Fatalf("产物应可缓存 200，实际 %d cache=%q", recorder.Code, recorder.Header().Get("Cache-Control"))
	}
}

func TestUpgradeHandlerHeadHasNoBody(t *testing.T) {
	handler := mustUpgradeHandler(t, upgradeFixture(t))
	recorder := httptest.NewRecorder()
	handler.ServeHTTP(recorder, httptest.NewRequest(http.MethodHead, "/upgrade/manifest.json", nil))
	if recorder.Code != http.StatusOK {
		t.Fatalf("HEAD 应 200，实际 %d", recorder.Code)
	}
	if recorder.Body.Len() != 0 {
		t.Fatalf("HEAD 不该有响应体：%q", recorder.Body.String())
	}
	if recorder.Header().Get("Content-Length") == "" {
		t.Fatal("HEAD 仍应给出 Content-Length（客户端靠它决定下不下载）")
	}
}

func TestUpgradeHandlerRejectsTraversalAndMethods(t *testing.T) {
	handler := mustUpgradeHandler(t, upgradeFixture(t))
	cases := []struct {
		method, path string
		want         int
	}{
		{http.MethodGet, "/upgrade/../manifest.json", 400},
		{http.MethodGet, "/upgrade//manifest.json", 400},
		{http.MethodGet, "/manifest.json", 404},
		{http.MethodGet, "/upgrade/", 404},
		{http.MethodGet, "/upgrade/sub", 404},
		{http.MethodGet, "/upgrade/nope.json", 404},
		{http.MethodPost, "/upgrade/manifest.json", 405},
	}
	for _, item := range cases {
		recorder := httptest.NewRecorder()
		handler.ServeHTTP(recorder, httptest.NewRequest(item.method, item.path, nil))
		if recorder.Code != item.want {
			t.Fatalf("%s %s：期望 %d，实际 %d", item.method, item.path, item.want, recorder.Code)
		}
	}
}

func TestUpgradeHandlerRejectsSymlinkEscape(t *testing.T) {
	root := upgradeFixture(t)
	outside := t.TempDir()
	if err := os.WriteFile(filepath.Join(outside, "secret.json"), []byte("secret"), 0o644); err != nil {
		t.Fatalf("写外部文件失败：%v", err)
	}
	link := filepath.Join(root, "leak")
	if err := os.Symlink(outside, link); err != nil {
		if runtime.GOOS != "windows" {
			t.Skipf("这台机器不允许创建符号链接：%v", err)
		}
		// Windows 上建不了符号链接（要开发者模式/管理员），用目录联接做同一个逃逸。
		if output, err := exec.Command("cmd", "/c", "mklink", "/J", link, outside).CombinedOutput(); err != nil {
			t.Skipf("建不了目录联接（%v）：%s", err, output)
		}
	}
	handler := mustUpgradeHandler(t, root)
	recorder := httptest.NewRecorder()
	handler.ServeHTTP(recorder, httptest.NewRequest(http.MethodGet, "/upgrade/leak/secret.json", nil))
	if recorder.Code != http.StatusForbidden {
		t.Fatalf("链接逃逸必须 403，实际 %d", recorder.Code)
	}
}

func TestUpgradeHandlerRequiresDirectory(t *testing.T) {
	file := filepath.Join(t.TempDir(), "not-a-dir")
	if err := os.WriteFile(file, []byte("x"), 0o644); err != nil {
		t.Fatalf("写文件失败：%v", err)
	}
	if _, err := newUpgradeHandler(file, nil); err == nil {
		t.Fatal("-upgrade-dir 指到普通文件时必须报错，不能静默起来")
	}
	if _, err := newUpgradeHandler(filepath.Join(t.TempDir(), "missing"), nil); err == nil {
		t.Fatal("-upgrade-dir 不存在时必须报错")
	}
}

// 真监听路径：证明 Run 在 TLS 之后真的把 HTTP 请求接走了（只有 handler 能用是不够的）。
func TestRunServesUpgradeOverListener(t *testing.T) {
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	ready := make(chan net.Addr, 1)
	go func() {
		_ = Run(ctx, Config{
			Listen:        "127.0.0.1:0",
			SweepInterval: time.Hour,
			UpgradeDir:    upgradeFixture(t),
			Logger:        log.New(io.Discard, "", 0),
			Ready:         func(addr net.Addr) { ready <- addr },
		})
	}()
	var addr net.Addr
	select {
	case addr = <-ready:
	case <-time.After(3 * time.Second):
		t.Fatal("服务端未在 3s 内就绪")
	}
	conn, err := net.Dial("tcp", addr.String())
	if err != nil {
		t.Fatalf("连接失败：%v", err)
	}
	defer conn.Close()
	if _, err := io.WriteString(conn, "GET /upgrade/manifest.json HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n"); err != nil {
		t.Fatalf("写请求失败：%v", err)
	}
	_ = conn.SetReadDeadline(time.Now().Add(5 * time.Second))
	response, err := http.ReadResponse(bufio.NewReader(conn), nil)
	if err != nil {
		t.Fatalf("读响应失败：%v", err)
	}
	defer response.Body.Close()
	if response.StatusCode != http.StatusOK {
		t.Fatalf("状态码不对：%d", response.StatusCode)
	}
	if response.Header.Get("Cache-Control") != "no-store" {
		t.Fatalf("清单必须 no-store：%q", response.Header.Get("Cache-Control"))
	}
}

// slowWriteConn 在每次写之前睡 delay：模拟慢链路下响应体耗时超过握手超时的情形。
type slowWriteConn struct {
	net.Conn
	delay time.Duration
}

func (c *slowWriteConn) Write(p []byte) (int, error) {
	time.Sleep(c.delay)
	return c.Conn.Write(p)
}

// S-04：响应体总耗时超过 headerTimeout（原实现里就是 5s 握手超时）仍必须完整下载。
func TestUpgradeDownloadSurvivesSlowBody(t *testing.T) {
	root := upgradeFixture(t)
	payload := bytes.Repeat([]byte("0123456789abcdef"), 4096) // 64 KiB
	if err := os.WriteFile(filepath.Join(root, "big.bin"), payload, 0o644); err != nil {
		t.Fatalf("写大文件失败：%v", err)
	}
	handler := mustUpgradeHandler(t, root)
	client, server := net.Pipe()
	defer client.Close()
	slow := &slowWriteConn{Conn: server, delay: 80 * time.Millisecond}
	done := make(chan struct{})
	go func() {
		defer close(done)
		serveUpgradeConn(slow, bufio.NewReader(slow), handler, 40*time.Millisecond, 5*time.Second)
		_ = server.Close()
	}()
	if _, err := io.WriteString(client, "GET /upgrade/big.bin HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n"); err != nil {
		t.Fatalf("写请求失败：%v", err)
	}
	_ = client.SetReadDeadline(time.Now().Add(5 * time.Second))
	response, err := http.ReadResponse(bufio.NewReader(client), nil)
	if err != nil {
		t.Fatalf("读响应失败：%v", err)
	}
	body, err := io.ReadAll(response.Body)
	_ = response.Body.Close()
	if err != nil {
		t.Fatalf("读响应体失败（被绝对 deadline 截断？）：%v", err)
	}
	if !bytes.Equal(body, payload) {
		t.Fatalf("响应体不完整：got %d want %d", len(body), len(payload))
	}
	select {
	case <-done:
	case <-time.After(3 * time.Second):
		t.Fatal("serveUpgradeConn 未收尾")
	}
}

// S-04：完全不读数据的客户端仍必须在写超时内被切断，不能永久占住 goroutine。
func TestUpgradeWriteDeadlineCutsStalledClient(t *testing.T) {
	root := upgradeFixture(t)
	if err := os.WriteFile(filepath.Join(root, "big.bin"), bytes.Repeat([]byte("x"), 1<<20), 0o644); err != nil {
		t.Fatalf("写大文件失败：%v", err)
	}
	handler := mustUpgradeHandler(t, root)
	client, server := net.Pipe()
	defer client.Close()
	done := make(chan struct{})
	go func() {
		defer close(done)
		serveUpgradeConn(server, bufio.NewReader(server), handler, 200*time.Millisecond, 50*time.Millisecond)
		_ = server.Close()
	}()
	if _, err := io.WriteString(client, "GET /upgrade/big.bin HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n"); err != nil {
		t.Fatalf("写请求失败：%v", err)
	}
	// 不读响应：写端必须在 writeTimeout 内超时收尾。
	select {
	case <-done:
	case <-time.After(3 * time.Second):
		t.Fatal("慢读客户端没有被写超时切断")
	}
}

// 同一台服务上，ndjson 信令不能被这条分流抢走：既不能把信令帧当 HTTP，
// 也不能把非 GET/HEAD 的 HTTP 当信令（判据只认 GET/HEAD 前缀）。
func TestUpgradePrefixSniffIsNarrow(t *testing.T) {
	for _, prefix := range [][]byte{
		[]byte(`{"id"`), []byte("NYCDESK-RELAY/1"), []byte("POST "), []byte("GETX"), []byte("HEAD"),
	} {
		if isUpgradeHTTPPrefix(prefix) {
			t.Fatalf("%q 不该被当成升级 HTTP 请求", prefix)
		}
	}
	for _, prefix := range [][]byte{[]byte("GET /"), []byte("HEAD /")} {
		if !isUpgradeHTTPPrefix(prefix) {
			t.Fatalf("%q 应当是升级 HTTP 请求", prefix)
		}
	}
}

// S-15①：--transport ws 下 /upgrade/ 分流不生效，启动日志必须明确说 upgrade 被禁用，
// 不能打出 upgrade_dir=… path=/upgrade/ 误导运维；ndjson 下仍必须打出那行（正对照）。
func TestUpgradeDirLogMatchesTransport(t *testing.T) {
	run := func(transport string) string {
		var buf bytes.Buffer
		ctx, cancel := context.WithCancel(context.Background())
		ready := make(chan net.Addr, 1)
		done := make(chan struct{})
		go func() {
			defer close(done)
			_ = Run(ctx, Config{
				Listen:        "127.0.0.1:0",
				Transport:     transport,
				SweepInterval: time.Hour,
				UpgradeDir:    upgradeFixture(t),
				Logger:        log.New(&buf, "", 0),
				Ready:         func(addr net.Addr) { ready <- addr },
			})
		}()
		select {
		case <-ready:
		case <-time.After(3 * time.Second):
			cancel()
			t.Fatal("服务端未在 3s 内就绪")
		}
		cancel()
		select {
		case <-done:
		case <-time.After(3 * time.Second):
			t.Fatal("Run 未在 3s 内退出")
		}
		return buf.String()
	}
	ndjsonLog := run(TransportNDJSON)
	if !strings.Contains(ndjsonLog, "upgrade_dir=") || !strings.Contains(ndjsonLog, "path=/upgrade/") {
		t.Fatalf("ndjson 下应打印 upgrade_dir=… path=/upgrade/，实际日志：%s", ndjsonLog)
	}
	wsLog := run(TransportWS)
	if !strings.Contains(wsLog, "upgrade_disabled") {
		t.Fatalf("ws 下应打印 upgrade_disabled，实际日志：%s", wsLog)
	}
	if strings.Contains(wsLog, "path=/upgrade/") {
		t.Fatalf("ws 下不应打印 path=/upgrade/（实际不可用），实际日志：%s", wsLog)
	}
}
