package e2e

import (
	"encoding/hex"
	"io"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strconv"
	"strings"
	"sync"
	"testing"
	"time"

	"nycdesk/signaling/internal/protocol"
	"nycdesk/signaling/test/harness"
)

// 真实二进制的端到端（QA F4）。
//
// 为什么非要有这一层：`harness.StartServer` 是在**测试进程内**调 app.Run，
// 它证明的是「代码路径通」；证明不了「flag 有没有接进 Config」「--transport ws 到没到
// Run 的日志里」「真 socket 上的握手在 Windows 上能不能过」。
// QA 的 B-P2-3 恰恰是因为这三件事没人验，把另外两个缺陷（F2/F3）一起掩盖了：
// 进程内测试永远走不到真实握手失败/关闭的路径。
//
// 纪律：这里的流程**复用** driveMainPath（同一份断言），不复制一套。
// 复制一套的后果是「进程内的 6 项断言」和「子进程的 6 项断言」迟早漂移，
// 而跑得慢的那份会被悄悄删掉。

// buildOnce / serverBinaryPath 让整个包只构建一次二进制（go build 约 1s，两个用例共用）。
var (
	buildOnce        sync.Once
	serverBinaryPath string
	buildFailure     string
)

// serverBinary 构建（或复用）信令二进制，返回绝对路径。
func serverBinary(t *testing.T) string {
	t.Helper()
	buildOnce.Do(func() {
		dir, err := os.MkdirTemp("", "nycdesk-e2e-bin")
		if err != nil {
			buildFailure = "创建临时目录失败：" + err.Error()
			return
		}
		suffix := ""
		if runtime.GOOS == "windows" {
			suffix = ".exe"
		}
		out := filepath.Join(dir, "signaling"+suffix)
		build := exec.Command("go", "build", "-o", out, "./cmd/signaling-windows")
		// 测试的工作目录是包目录（server/signaling/test/e2e），模块根在上两级。
		build.Dir = filepath.Join("..", "..")
		if output, buildErr := build.CombinedOutput(); buildErr != nil {
			buildFailure = "go build 失败：" + buildErr.Error() + "\n" + string(output)
			return
		}
		serverBinaryPath = out
	})
	if buildFailure != "" {
		t.Fatalf("%s", buildFailure)
	}
	return serverBinaryPath
}

// realServer 一个真的子进程（含日志文件，失败时整份打出来）。
type realServer struct {
	cmd     *exec.Cmd
	addr    string
	logPath string
}

// startRealServer 起一个真实信令进程，等到 listen= 日志出现后返回。
//
// 额外参数原样透传（-transport / -heartbeat-timeout / -sweep-interval …）：
// 这里刻意不封装成结构体——参数就是被验收的东西（flag 名写错的回归代价最小化）。
func startRealServer(t *testing.T, extraArgs ...string) *realServer {
	t.Helper()
	logPath := filepath.Join(t.TempDir(), "server.log")
	logFile, err := os.Create(logPath)
	if err != nil {
		t.Fatalf("创建日志文件失败：%v", err)
	}
	// 身份信任记录一律落到临时目录：子进程测试不能往真实用户的配置目录里写绑定
	// （那会让下一次运行"换了一把公钥"被 IDENTITY_CHANGED 拒掉，测试莫名变红）。
	args := []string{"-listen", "127.0.0.1:0"}
	if !hasArg(extraArgs, "-identity-store") {
		args = append(args, "-identity-store", filepath.Join(t.TempDir(), "device_identities.json"))
	}
	// 中继授权（W2.3）：主链路里的 relay(105) 那一步要服务器真的配了中继。
	// 密钥只走环境变量 —— 与生产同一条规则（flag 会留在进程列表里）。
	if !hasArg(extraArgs, "-relay-addr") {
		args = append(args, "-relay-addr", testRelayAddr, "-relay-port",
			strconv.Itoa(testRelayPort), "-relay-ttl", "60s")
	}
	args = append(args, extraArgs...)
	cmd := exec.Command(serverBinary(t), args...)
	cmd.Env = append(os.Environ(), "NYCDESK_RELAY_SECRET="+testRelaySecretHex())
	cmd.Stdout = logFile
	cmd.Stderr = logFile
	if err := cmd.Start(); err != nil {
		_ = logFile.Close()
		t.Fatalf("启动信令进程失败：%v", err)
	}
	t.Cleanup(func() {
		// Windows 没有 SIGTERM：Kill = TerminateProcess。退出码因此不做断言
		// （「优雅退出」由冒烟脚本与 internal/app 的 TestRunStopsOnCtxCancel 负责验证）。
		_ = cmd.Process.Kill()
		_, _ = cmd.Process.Wait()
		_ = logFile.Close()
	})

	server := &realServer{cmd: cmd, logPath: logPath}
	server.addr = waitForListen(t, server)
	return server
}

// testRelaySecretHex 把测试密钥编码成 hex：中继密钥的三种可接受形态里 hex 最没有歧义。
func testRelaySecretHex() string { return hex.EncodeToString(relayTestSecret) }

// hasArg 判断参数表里是否已经带了某个 flag（避免同一 flag 传两次、后者静默覆盖前者）。
func hasArg(args []string, name string) bool {
	for _, arg := range args {
		if arg == name || strings.HasPrefix(arg, name+"=") {
			return true
		}
	}
	return false
}

// waitForListen 轮询日志文件直到出现 `listen=<addr>`；进程提前退出即失败。
func waitForListen(t *testing.T, server *realServer) string {
	t.Helper()
	deadline := time.Now().Add(10 * time.Second)
	for time.Now().Before(deadline) {
		for _, line := range strings.Split(server.logText(t), "\n") {
			index := strings.Index(line, "listen=")
			if index < 0 {
				continue
			}
			fields := strings.Fields(line[index+len("listen="):])
			if len(fields) == 0 {
				continue
			}
			return fields[0]
		}
		// 进程已经退出还等不到 listen=，说明启动就失败了（端口被占/参数非法）。
		if server.cmd.ProcessState != nil {
			break
		}
		time.Sleep(20 * time.Millisecond)
	}
	t.Fatalf("10s 内没等到 listen= 日志，进程日志：\n%s", server.logText(t))
	return ""
}

// logText 读日志文件（进程还在写，读失败按空处理，不打乱断言）。
func (s *realServer) logText(t *testing.T) string {
	t.Helper()
	raw, err := os.ReadFile(s.logPath)
	if err != nil && !os.IsNotExist(err) {
		t.Logf("读日志失败：%v", err)
	}
	return string(raw)
}

// TestWebSocketTransportOnRealProcess 是 F4 的核心验收：
// 真子进程 + `-transport ws` + 与进程内完全相同的主链路断言。
func TestWebSocketTransportOnRealProcess(t *testing.T) {
	server := startRealServer(t, "-transport", "ws", "-heartbeat-timeout", "30s", "-sweep-interval", "200ms")
	t.Logf("real_server pid=%d addr=%s", server.cmd.Process.Pid, server.addr)

	// 第一件要验的不是业务，而是「flag 真的到了 Run」：只有日志能证明这一点。
	// 若 --transport 没接线（第一版的缺陷），这里会是 transport=ndjson，
	// ws 客户端连上去的握手会直接超时/被当成非法 NDJSON。
	if !strings.Contains(server.logText(t), "transport=ws") {
		t.Fatalf("-transport ws 没有生效，日志：\n%s", server.logText(t))
	}

	driveMainPath(t, server.addr, transport{name: "ws-real", dial: harness.DialWS})
}

// TestRealProcessPlaintextWSHandshakeTimeout：明文 WS 下 --tls-handshake-timeout 必须生效。
//
// 为什么单列一条：进程内的 TestWebSocketHandshakeTimesOut 直接改 cfg.HandshakeTimeout，
// 证明不了 flag 有没有接进 Config。这里用真子进程 + 半截 WS 握手，超时设 100ms，
// 读 deadline 2s：没接线时默认 5s 会先撞上读超时（测试红），接线后连接在 ~100ms 被关。
func TestRealProcessPlaintextWSHandshakeTimeout(t *testing.T) {
	server := startRealServer(t, "-transport", "ws", "-tls-handshake-timeout", "100ms")
	raw, err := net.Dial("tcp", server.addr)
	if err != nil {
		t.Fatalf("连接失败：%v", err)
	}
	defer raw.Close()
	if _, err := io.WriteString(raw, "GET /signaling HTTP/1.1\r\nHost: x\r\n"); err != nil {
		t.Fatalf("写半截握手失败：%v", err)
	}
	_ = raw.SetReadDeadline(time.Now().Add(2 * time.Second))
	if _, err := raw.Read(make([]byte, 1)); err == nil {
		t.Fatal("半截 WS 握手没有被关闭")
	} else if netErr, ok := err.(net.Error); ok && netErr.Timeout() {
		t.Fatalf("半截 WS 握手在 2s 内没有被关闭（--tls-handshake-timeout 未生效？）：%v", err)
	}
}

// TestRealProcessHeartbeatAndBye 在真实进程上验证两条恢复路径：
//   - 心跳超时清理（register 后不再 ping → Sweep 清掉 → connect 得 DEVICE_OFFLINE）；
//   - bye（半关闭 → 服务端必须回关，客户端读到 EOF 而不是挂住）。
func TestRealProcessHeartbeatAndBye(t *testing.T) {
	server := startRealServer(t, "-transport", "ws", "-heartbeat-timeout", "200ms", "-sweep-interval", "30ms")

	// --- 心跳超时清理 ---
	ghost := harness.DialWS(t, server.addr)
	ghost.Send(protocol.MsgSignalingRegister, harness.RegisterRequest("e2e-real-ghost"))
	harness.AssertWireKeys(t, ghost.Recv(), &protocol.SignalingRegisterReply{})

	cleaned := false
	deadline := time.Now().Add(6 * time.Second)
	for time.Now().Before(deadline) {
		probe := harness.DialWS(t, server.addr)
		probe.Send(protocol.MsgSignalingConnect, protocol.SignalingConnect{SessionID: "sess-real-ghost", DeviceID: "e2e-real-ghost"})
		envelope := probe.Recv()
		if envelope.ID == protocol.MsgSignalingError {
			body := harness.Decode[protocol.SignalingError](t, envelope)
			if body.Code == string(protocol.ErrorDeviceOffline) {
				cleaned = true
				probe.Close()
				break
			}
		}
		probe.Close()
		time.Sleep(20 * time.Millisecond)
	}
	if !cleaned {
		t.Fatalf("6s 内 e2e-real-ghost 没有被心跳超时清理，日志：\n%s", server.logText(t))
	}
	t.Logf("heartbeat_timeout_cleaned device=e2e-real-ghost code=%s transport=ws", protocol.ErrorDeviceOffline)

	// --- bye：半关闭后服务端必须回关 ---
	client := harness.DialWS(t, server.addr)
	client.Send(protocol.MsgSignalingRegister, harness.RegisterRequest("e2e-real-bye"))
	harness.AssertWireKeys(t, client.Recv(), &protocol.SignalingRegisterReply{})
	client.Send(protocol.MsgSignalingPing, protocol.SignalingPing{Nonce: 7})
	if envelope := client.Recv(); envelope.ID != protocol.MsgSignalingPingReply {
		t.Fatalf("bye 之前的心跳应收到 ping_reply(%d)，实际 %d", protocol.MsgSignalingPingReply, envelope.ID)
	}

	assertServerClosedAfterHalfClose(t, client)
	t.Logf("bye_ok transport=ws-real server_closed=true")
}
