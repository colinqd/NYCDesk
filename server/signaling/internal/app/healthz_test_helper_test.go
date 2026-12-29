package app_test

// 健康检查 hook 的共用取数：conncap_test.go（超限时 /healthz 仍可用）与
// w16_test.go（--hook-addr 不是装饰）都要等 hook 就绪、GET /healthz 并解码。
// 两份骨架逐行相同，抽成一处（dup 门禁按 token 计）。

import (
	"encoding/json"
	"log"
	"net"
	"net/http"
	"testing"
	"time"

	"nycdesk/signaling/internal/app"
	"nycdesk/signaling/test/harness"
)

type healthzPayload struct {
	Status   string `json:"status"`
	Devices  int    `json:"devices"`
	Sessions int    `json:"sessions"`
}

// startLogCaptureServer 起一个把日志收进 lockedLogBuffer 的真服务端（日志断言类用例共用）。
//
// 为什么抽出来：conncap_test 与 server_test 的几条日志用例都逐行写一遍
// 「StartServer + cfg.Logger = log.New(&logs, ...)」，dup 门禁把它们算成重复块。
func startLogCaptureServer(t *testing.T, logs *lockedLogBuffer, mutate func(*app.Config)) string {
	t.Helper()
	addr, _ := harness.StartServer(t, func(cfg *app.Config) {
		cfg.Logger = log.New(logs, "", 0)
		if mutate != nil {
			mutate(cfg)
		}
	})
	return addr
}

func waitHookAndFetchHealthz(t *testing.T, hookReady <-chan net.Addr) healthzPayload {
	t.Helper()
	var hookAddr net.Addr
	select {
	case hookAddr = <-hookReady:
	case <-time.After(3 * time.Second):
		t.Fatal("hook 监听 3s 内没有就绪")
	}
	resp, err := http.Get("http://" + hookAddr.String() + "/healthz")
	if err != nil {
		t.Fatalf("GET /healthz 失败：%v", err)
	}
	defer func() { _ = resp.Body.Close() }()
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("/healthz 状态码 = %d，期望 200", resp.StatusCode)
	}
	var payload healthzPayload
	if err := json.NewDecoder(resp.Body).Decode(&payload); err != nil {
		t.Fatalf("/healthz 不是合法 JSON：%v", err)
	}
	return payload
}
