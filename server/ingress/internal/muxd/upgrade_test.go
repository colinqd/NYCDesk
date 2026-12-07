package muxd

import (
	"bufio"
	"context"
	"io"
	"log"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strings"
	"testing"
	"time"
)

// serveOnce 在一条 net.Pipe 上跑一次 ServeUpgrade，返回完整响应。
func serveOnce(t *testing.T, root, request string) string {
	t.Helper()
	resolved, err := filepath.EvalSymlinks(root)
	if err != nil {
		t.Fatalf("解析 root 失败：%v", err)
	}
	client, server := net.Pipe()
	done := make(chan struct{})
	go func() {
		defer close(done)
		ServeUpgrade(server, nil, root, resolved, log.New(io.Discard, "", 0))
		_ = server.Close()
	}()
	if _, err := io.WriteString(client, request); err != nil {
		t.Fatalf("写请求失败：%v", err)
	}
	_ = client.SetReadDeadline(time.Now().Add(5 * time.Second))
	response, err := io.ReadAll(client)
	if err != nil {
		t.Fatalf("读响应失败：%v", err)
	}
	<-done
	return string(response)
}

func newUpgradeRoot(t *testing.T) string {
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

func TestUpgradeServesManifestUncached(t *testing.T) {
	root := newUpgradeRoot(t)
	response := serveOnce(t, root, "GET /upgrade/manifest.json HTTP/1.1\r\nHost: x\r\n\r\n")
	if !strings.HasPrefix(response, "HTTP/1.1 200") {
		t.Fatalf("应返回 200：%q", response)
	}
	if !strings.Contains(response, "Cache-Control: no-store") {
		t.Fatalf("清单必须 no-store：%q", response)
	}
	if !strings.Contains(response, "application/json") {
		t.Fatalf("内容类型不对：%q", response)
	}
	if !strings.HasSuffix(response, `{"schema":1}`) {
		t.Fatalf("响应体不对：%q", response)
	}
}

func TestUpgradeServesTarballWithGzipType(t *testing.T) {
	root := newUpgradeRoot(t)
	response := serveOnce(t, root, "GET /upgrade/server.tar.gz HTTP/1.1\r\n\r\n")
	if !strings.HasPrefix(response, "HTTP/1.1 200") || !strings.Contains(response, "application/gzip") {
		t.Fatalf("tar.gz 的响应不对：%q", response)
	}
}

func TestUpgradeRejectsTraversalAndMethods(t *testing.T) {
	root := newUpgradeRoot(t)
	cases := map[string]string{
		"plain traversal":   "GET /upgrade/../manifest.json HTTP/1.1\r\n\r\n",
		"encoded traversal": "GET /upgrade/%2e%2e/manifest.json HTTP/1.1\r\n\r\n",
		"absolute":          "GET /upgrade//etc/passwd HTTP/1.1\r\n\r\n",
		"outside prefix":    "GET /manifest.json HTTP/1.1\r\n\r\n",
		"directory":         "GET /upgrade/sub HTTP/1.1\r\n\r\n",
		"missing":           "GET /upgrade/nope.json HTTP/1.1\r\n\r\n",
		"post":              "POST /upgrade/manifest.json HTTP/1.1\r\nContent-Length: 0\r\n\r\n",
		"head":              "HEAD /upgrade/manifest.json HTTP/1.1\r\n\r\n",
	}
	codes := map[string]string{
		"plain traversal": "400", "encoded traversal": "400", "absolute": "400",
		"outside prefix": "404", "directory": "404", "missing": "404",
		"post": "405", "head": "405",
	}
	for name, request := range cases {
		response := serveOnce(t, root, request)
		if !strings.HasPrefix(response, "HTTP/1.1 "+codes[name]) {
			t.Fatalf("%s：期望 %s，实际：%q", name, codes[name], response)
		}
	}
}

func TestUpgradeRejectsSymlinkEscape(t *testing.T) {
	root := newUpgradeRoot(t)
	outsideDir := t.TempDir()
	if err := os.WriteFile(filepath.Join(outsideDir, "secret.json"), []byte("secret"), 0o644); err != nil {
		t.Fatalf("写外部文件失败：%v", err)
	}
	// Windows 上普通用户建不了符号链接，但能建目录联接（mklink /J）。
	// 逃逸检查用的是 EvalSymlinks，两种链接都会走到同一条判定。
	link := filepath.Join(root, "leak")
	if err := os.Symlink(outsideDir, link); err != nil {
		if runtime.GOOS != "windows" {
			t.Skipf("这台机器不允许创建符号链接：%v", err)
		}
		command := exec.Command("cmd", "/c", "mklink", "/J", link, outsideDir)
		if output, err := command.CombinedOutput(); err != nil {
			t.Skipf("建不了目录联接（%v）：%s", err, output)
		}
	}
	response := serveOnce(t, root, "GET /upgrade/leak/secret.json HTTP/1.1\r\n\r\n")
	if !strings.HasPrefix(response, "HTTP/1.1 403") {
		t.Fatalf("链接逃逸必须拒绝：%q", response)
	}
}

func TestIsHTTPRequestDoesNotSwallowRelayPrelude(t *testing.T) {
	if isHTTPRequest([]byte("NYCDESK-RELAY/1 host sid token\n")) {
		t.Fatal("中继前导被当成了 HTTP：这条连接会被发错东西")
	}
	if !isHTTPRequest([]byte("GET /upgrade/manifest.json HTTP/1.1\r\n")) {
		t.Fatal("HTTP GET 没被识别")
	}
}

// 入口的分流顺序不能被这次改动碰到：TLS 仍走信令，中继前导仍走中继。
func TestUpgradeServingDoesNotChangeRouting(t *testing.T) {
	if decision, ok := ChooseByFirstByte([]byte("GET /upgrade/manifest.json HTTP/1.1\r\n")); !ok || decision.Route != RouteRelay {
		t.Fatalf("HTTP 请求仍应先落到中继分支（再由 upgrade 分支接走）：%+v", decision)
	}
	if decision, ok := ChooseByFirstByte([]byte{0x16, 0x03}); ok || decision.Route != "" {
		t.Fatalf("TLS 首字节不该被 HTTP 分支影响：%+v", decision)
	}
}

// 真实监听路径：确认 handle() 里那条 HTTP 例外真的接上了（不是只有 ServeUpgrade 能用）。
func TestServerServesUpgradeOverListener(t *testing.T) {
	root := newUpgradeRoot(t)
	server, err := New(Config{
		Listen: "127.0.0.1:0", Signaling: "127.0.0.1:1", Relay: "127.0.0.1:1",
		UpgradeDir: root, SniffTimeout: 2 * time.Second, DialTimeout: time.Second,
		Logger: log.New(io.Discard, "", 0),
	})
	if err != nil {
		t.Fatalf("启动失败：%v", err)
	}
	defer server.listener.Close()
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	go func() { _ = server.Run(ctx) }()

	conn, err := net.Dial("tcp", server.Addr().String())
	if err != nil {
		t.Fatalf("连接失败：%v", err)
	}
	defer conn.Close()
	if _, err := io.WriteString(conn, "GET /upgrade/manifest.json HTTP/1.1\r\nHost: x\r\n\r\n"); err != nil {
		t.Fatalf("写请求失败：%v", err)
	}
	_ = conn.SetReadDeadline(time.Now().Add(5 * time.Second))
	line, err := bufio.NewReader(conn).ReadString('\n')
	if err != nil {
		t.Fatalf("读状态行失败：%v", err)
	}
	if !strings.HasPrefix(line, "HTTP/1.1 200") {
		t.Fatalf("状态行不对：%q", line)
	}
}
