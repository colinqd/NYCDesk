package muxd

import (
	"bufio"
	"fmt"
	"io"
	"log"
	"net"
	"net/url"
	"os"
	"path"
	"path/filepath"
	"strconv"
	"strings"
	"time"
)

// 升级清单与产物就从入口 8443 的同一个端口发：发布动作是"把文件丢进目录"，
// 不需要 nginx、不需要新端口、不需要另一套证书。
//
// 它挂在**未命中传输前导**的那条分支上：中继前导是 `NYCDESK-RELAY/1 …`，
// 而 HTTP 请求以 `GET ` 开头 —— 两者首字节都不是 0x16，所以分流规则不变，
// 只在"确认是中继流量"之后多问一句"它是不是一个 HTTP 请求"。
const (
	upgradePathPrefix = "/upgrade/"
	maxRequestBytes   = 8 << 10
)

// isHTTPRequest 只认方法名 + 空格。不做通用 HTTP 解析：这里是分流器，
// 判错方向的代价是一条中继连接被当成 HTTP 而丢掉。
func isHTTPRequest(head []byte) bool {
	for _, method := range []string{"GET ", "HEAD ", "POST ", "PUT ", "DELETE ", "OPTIONS ", "PATCH "} {
		if len(head) >= len(method) && strings.HasPrefix(string(head), method) {
			return true
		}
	}
	return false
}

// ServeUpgrade 把一条连接当成 HTTP 请求处理：只服务 GET，只服务 root 目录里的普通文件。
//
// 安全边界（每一条都有测试）：
//   - 只允许 GET（HEAD 也拒：调用方要的是"能下载",不是元数据）；
//   - 路径必须落在 /upgrade/ 下，`..`、绝对路径、编码后的 `..` 一律拒；
//   - 符号链接逃逸拒：解析后再确认仍在 root 里（root 自己在启动时已解析）；
//   - 只发普通文件，不发目录列表。
func ServeUpgrade(conn net.Conn, head []byte, root, rootResolved string, logger *log.Logger) {
	if timeout := 5 * time.Second; timeout > 0 {
		_ = conn.SetDeadline(time.Now().Add(timeout))
		defer conn.SetDeadline(time.Time{})
	}
	request, err := readRequest(conn, head)
	if err != nil {
		writeStatus(conn, 400, "Bad Request")
		logger.Printf("event=muxd_upgrade_reject reason=bad_request error=%q", err)
		return
	}
	method, target := request.method, request.target
	if method != "GET" {
		writeStatus(conn, 405, "Method Not Allowed")
		logger.Printf("event=muxd_upgrade_reject reason=method method=%s target=%q", method, target)
		return
	}
	rel, status, reason := resolveUpgradePath(target, root, rootResolved)
	if status != 0 {
		writeStatus(conn, status, httpStatusText(status))
		logger.Printf("event=muxd_upgrade_reject reason=%s target=%q", reason, target)
		return
	}
	file, err := os.Open(rel.fullPath)
	if err != nil {
		writeStatus(conn, 404, "Not Found")
		logger.Printf("event=muxd_upgrade_reject reason=open target=%q error=%q", target, err)
		return
	}
	defer file.Close()
	info, err := file.Stat()
	if err != nil || !info.Mode().IsRegular() {
		writeStatus(conn, 404, "Not Found")
		logger.Printf("event=muxd_upgrade_reject reason=not_regular target=%q", target)
		return
	}
	header := "HTTP/1.1 200 OK\r\n" +
		"Content-Type: " + contentTypeFor(rel.name) + "\r\n" +
		"Content-Length: " + strconv.FormatInt(info.Size(), 10) + "\r\n" +
		"Connection: close\r\n"
	if strings.HasSuffix(rel.name, "manifest.json") {
		// 清单是"这次要不要升级"的唯一依据：缓存一份旧的会让检查结果与发布状态不一致。
		header += "Cache-Control: no-store\r\n"
	}
	header += "\r\n"
	if _, err := io.WriteString(conn, header); err != nil {
		logger.Printf("event=muxd_upgrade_error target=%q error=%q", target, err)
		return
	}
	if _, err := io.Copy(conn, file); err != nil {
		logger.Printf("event=muxd_upgrade_error target=%q error=%q", target, err)
		return
	}
	logger.Printf("event=muxd_upgrade_get target=%q bytes=%d", target, info.Size())
}

type upgradeRequest struct {
	method string
	target string
}

// readRequest 只读请求行与头部，且只读到空行为止：分流器不需要请求体。
func readRequest(conn net.Conn, head []byte) (upgradeRequest, error) {
	buffer := append([]byte(nil), head...)
	reader := bufio.NewReaderSize(conn, maxRequestBytes)
	for !strings.Contains(string(buffer), "\r\n\r\n") && !strings.Contains(string(buffer), "\n\n") {
		if len(buffer) >= maxRequestBytes {
			return upgradeRequest{}, fmt.Errorf("请求头超过 %d 字节", maxRequestBytes)
		}
		chunk := make([]byte, 1024)
		read, err := reader.Read(chunk)
		if read > 0 {
			buffer = append(buffer, chunk[:read]...)
		}
		if err != nil {
			if len(buffer) == 0 {
				return upgradeRequest{}, err
			}
			break
		}
	}
	line := string(buffer)
	if index := strings.IndexAny(line, "\r\n"); index >= 0 {
		line = line[:index]
	}
	fields := strings.Fields(line)
	if len(fields) != 3 {
		return upgradeRequest{}, fmt.Errorf("请求行不完整：%q", line)
	}
	return upgradeRequest{method: fields[0], target: fields[1]}, nil
}

type upgradeFile struct {
	fullPath string
	name     string
}

// resolveUpgradePath 把 URL 路径翻成一个**确认在 root 里**的文件。
func resolveUpgradePath(target, root, rootResolved string) (upgradeFile, int, string) {
	if strings.ContainsAny(target, "\x00") {
		return upgradeFile{}, 400, "nul_byte"
	}
	decoded, err := url.PathUnescape(target)
	if err != nil {
		return upgradeFile{}, 400, "bad_escape"
	}
	if index := strings.IndexByte(decoded, '?'); index >= 0 {
		decoded = decoded[:index]
	}
	if !strings.HasPrefix(decoded, upgradePathPrefix) {
		return upgradeFile{}, 404, "not_upgrade_path"
	}
	relative := strings.TrimPrefix(decoded, upgradePathPrefix)
	if relative == "" || relative == "." {
		return upgradeFile{}, 404, "not_a_file"
	}
	// 先按 URL 语义清理，再按文件系统语义检查：两套清理的差异（\ 与 ..）正是逃逸的入口。
	if path.IsAbs(relative) || strings.Contains(relative, "..") || strings.Contains(relative, "\\") {
		return upgradeFile{}, 400, "traversal"
	}
	candidate := filepath.Join(root, filepath.FromSlash(relative))
	resolved, err := filepath.EvalSymlinks(candidate)
	if err != nil {
		return upgradeFile{}, 404, "not_found"
	}
	rootWithSeparator := rootResolved + string(filepath.Separator)
	if resolved != rootResolved && !strings.HasPrefix(resolved, rootWithSeparator) {
		return upgradeFile{}, 403, "symlink_escape"
	}
	return upgradeFile{fullPath: resolved, name: path.Base(relative)}, 0, ""
}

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

func writeStatus(conn net.Conn, status int, text string) {
	body := text + "\n"
	_, _ = fmt.Fprintf(conn, "HTTP/1.1 %d %s\r\nContent-Type: text/plain; charset=utf-8\r\n"+
		"Content-Length: %d\r\nConnection: close\r\n\r\n%s", status, text, len(body), body)
}

func httpStatusText(status int) string {
	switch status {
	case 400:
		return "Bad Request"
	case 403:
		return "Forbidden"
	case 404:
		return "Not Found"
	case 405:
		return "Method Not Allowed"
	default:
		return "Error"
	}
}
