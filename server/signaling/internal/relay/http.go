// 中继的健康检查与指标出口。
//
// 为什么自己写而不是引入 prometheus/client_golang：本项目对第三方依赖的态度是
// 「中继只做字节转发」，为此拉进一整棵指标库的依赖树（以及它的版本/许可审计）
// 换不来什么 —— 需要的只是六行文本与一个 JSON。
//
// 两个端点分工：
//   - /healthz：给人/编排系统看的 JSON（活着的判据 = 能应答，且 active/pending 可读）；
//   - /metrics：给抓取器看的文本格式（`name{label="x"} value`，与 Prometheus 文本协议
//     兼容，但不是必须用 Prometheus 才能读）。
package relay

import (
	"encoding/json"
	"fmt"
	"net"
	"net/http"
	"sort"
	"time"
)

type httpServer struct {
	addr     net.Addr
	server   *http.Server
	listener net.Listener
}

func (h *httpServer) Close() error {
	// 用 Close 而不是 Shutdown：中继退出时没有必要等指标抓取请求做完，
	// 而且 Shutdown 在 ctx 已取消的场景里更容易拖住退出路径。
	_ = h.server.Close()
	return h.listener.Close()
}

func startHTTP(addr string, s *Server) (*httpServer, error) {
	listener, err := net.Listen("tcp", addr)
	if err != nil {
		return nil, fmt.Errorf("relay: 健康检查监听 %s 失败：%w", addr, err)
	}
	mux := http.NewServeMux()
	mux.HandleFunc("/healthz", func(w http.ResponseWriter, _ *http.Request) {
		stats := s.Stats()
		w.Header().Set("Content-Type", "application/json")
		_ = json.NewEncoder(w).Encode(map[string]any{
			"status":          "ok",
			"active_sessions": stats.ActiveSessions,
			"pending_waiters": stats.PendingWaiters,
			"accepted":        stats.Accepted,
			"rejected":        stats.Rejected,
			"sessions":        stats.Sessions,
			"bytes_h2v":       stats.BytesHostToViewer,
			"bytes_v2h":       stats.BytesViewerToHost,
			"tokens_used":     stats.TokensUsed,
			"superseded":      stats.Superseded,
			"now_ms":          time.Now().UnixMilli(),
		})
	})
	mux.HandleFunc("/metrics", func(w http.ResponseWriter, _ *http.Request) {
		stats := s.Stats()
		w.Header().Set("Content-Type", "text/plain; version=0.0.4")
		fmt.Fprintf(w, "relay_conns_accepted_total %d\n", stats.Accepted)
		fmt.Fprintf(w, "relay_conns_rejected_total %d\n", stats.Rejected)
		fmt.Fprintf(w, "relay_sessions_total %d\n", stats.Sessions)
		fmt.Fprintf(w, "relay_active_sessions %d\n", stats.ActiveSessions)
		fmt.Fprintf(w, "relay_pending_waiters %d\n", stats.PendingWaiters)
		fmt.Fprintf(w, "relay_tokens_used %d\n", stats.TokensUsed)
		fmt.Fprintf(w, "relay_superseded_total %d\n", stats.Superseded)
		fmt.Fprintf(w, "relay_bytes_total{direction=\"host_to_viewer\"} %d\n", stats.BytesHostToViewer)
		fmt.Fprintf(w, "relay_bytes_total{direction=\"viewer_to_host\"} %d\n", stats.BytesViewerToHost)
		writeLabelled(w, "relay_rejected_by_reason_total", stats.RejectedByReason)
		writeLabelled(w, "relay_closed_by_reason_total", stats.ClosedByReason)
	})
	created := &httpServer{addr: listener.Addr(), listener: listener}
	created.server = &http.Server{Handler: mux, ReadHeaderTimeout: 5 * time.Second}
	go func() { _ = created.server.Serve(listener) }()
	return created, nil
}

// writeLabelled 输出带 reason 标签的计数。排序是为了让同一份指标两次抓取逐字可比
// （否则 diff 全是行序变化）。
func writeLabelled(w http.ResponseWriter, name string, values map[string]uint64) {
	keys := make([]string, 0, len(values))
	for key := range values {
		keys = append(keys, key)
	}
	sort.Strings(keys)
	for _, key := range keys {
		fmt.Fprintf(w, "%s{reason=%q} %d\n", name, key, values[key])
	}
}
