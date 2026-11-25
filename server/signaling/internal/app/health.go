package app

import (
	"encoding/json"
	"net"
	"net/http"
	"time"

	"nycdesk/signaling/internal/registry"
)

// hookServer 是 --hook-addr 的真实实现（W1.6）。
//
// 之前这个参数只被回显到启动日志里——脚本能读到 hook=... 却连不上，属于假接口。
// 现在它要么真的监听并给出 /healthz，要么在**监听阶段**就把错误返回给 Run
// （不用异步 goroutine 启动，避免"进程起来了但钩子没起来"的窗口）。
type hookServer struct {
	listener net.Listener
	server   *http.Server
}

// startHookServer 先 Listen 再 Serve：绑定失败直接返回错误。
func startHookServer(addr string, reg registry.Registry) (*hookServer, error) {
	listener, err := net.Listen("tcp", addr)
	if err != nil {
		return nil, err
	}
	mux := http.NewServeMux()
	mux.HandleFunc("/healthz", func(w http.ResponseWriter, r *http.Request) {
		if r.Method != http.MethodGet {
			w.Header().Set("Allow", http.MethodGet)
			http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
			return
		}
		stats := reg.Stats()
		w.Header().Set("Content-Type", "application/json; charset=utf-8")
		w.WriteHeader(http.StatusOK)
		_ = json.NewEncoder(w).Encode(map[string]any{
			"status":   "ok",
			"devices":  stats.Devices,
			"sessions": stats.Sessions,
		})
	})
	server := &http.Server{
		Handler:           mux,
		ReadHeaderTimeout: 5 * time.Second,
	}
	go func() { _ = server.Serve(listener) }()
	return &hookServer{listener: listener, server: server}, nil
}

func (h *hookServer) Addr() net.Addr { return h.listener.Addr() }

func (h *hookServer) Close() error {
	if h == nil {
		return nil
	}
	if h.server != nil {
		_ = h.server.Close()
	}
	if h.listener != nil {
		return h.listener.Close()
	}
	return nil
}
