package e2e

// 跨进程持久 TOFU 的验收（NYCD-31 的核心）。
//
// 为什么必须是两个真进程：进程内的复现证明不了这件事 —— 设备记录在心跳超时（≈9s）后
// 就被 sweepLocked 删掉，内存里根本没有"上周那把公钥"可以比。只有把信任记录放到进程之外
// （identity.Store 落到文件），「进程 A 绑定 → 进程 A 退出 → 进程 B 拒绝换钥」才可能成立。
//
// 断言链：
//  1. 进程 A（--identity-store 指到临时文件）注册 device 的公钥 A，日志出现 identity_bound + 指纹；
//  2. 进程 A 退出后存储文件仍在，且里面就是公钥 A；
//  3. 进程 B（同一个存储文件）用公钥 B 注册同一个 device_id → IDENTITY_CHANGED；
//  4. 进程 B 用公钥 A 注册 → 放行（拒绝的是"换钥"，不是"重启"）；
//  5. 被拒的那次没有改动存储里的旧公钥。

import (
	"bytes"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"nycdesk/signaling/internal/identity"
	"nycdesk/signaling/internal/protocol"
	"nycdesk/signaling/test/harness"
)

// registerOutcome 是一次 register 的结果：成功时说明注册成立（服务端不再回传配对码），失败时带错误码。
type registerOutcome struct {
	DeviceID string
	PairCode string
	Code     string
	Message  string
}

func registerWithKey(t *testing.T, addr, deviceID string, pubKey []byte) registerOutcome {
	t.Helper()
	client := harness.Dial(t, addr)
	client.Send(protocol.MsgSignalingRegister, protocol.SignalingRegister{
		DeviceID:     deviceID,
		PubKey:       pubKey,
		Candidates:   []protocol.Candidate{{Addr: "192.168.1.30", Port: 24801, Proto: "udp", Kind: "host", Priority: 5}},
		Capabilities: []string{"h264"},
		Profile:      "office",
		PairCode:     harness.PairCodeFor(deviceID),
	})
	envelope := client.Recv()
	client.Close()
	if envelope.ID == protocol.MsgSignalingError {
		body := harness.Decode[protocol.SignalingError](t, envelope)
		return registerOutcome{Code: body.Code, Message: body.Message}
	}
	reply := harness.Decode[protocol.SignalingRegisterReply](t, envelope)
	return registerOutcome{DeviceID: reply.DeviceID, PairCode: harness.PairCodeFor(deviceID)}
}

// stopRealServer 让子进程真正退出（Windows 上没有 SIGTERM，Kill = TerminateProcess）。
// 必须等到退出：下面要「重启同一个状态目录」，进程还没死就开下一段就不叫重启了。
func stopRealServer(t *testing.T, server *realServer) {
	t.Helper()
	if server.cmd.ProcessState != nil {
		return
	}
	if err := server.cmd.Process.Kill(); err != nil {
		t.Logf("结束子进程失败：%v", err)
	}
	_, _ = server.cmd.Process.Wait()
}

func TestTOFUStoreSurvivesServerRestart(t *testing.T) {
	storePath := filepath.Join(t.TempDir(), "device_identities.json")
	keyA := bytes.Repeat([]byte{0x3A}, 91)
	keyB := bytes.Repeat([]byte{0x3B}, 91)
	const deviceID = "e2e-tofu-dev"
	probeAt := time.Now().UTC()

	// --- 进程 A：首次信任 ---
	serverA := startRealServer(t, "-identity-store", storePath, "-sweep-interval", "20ms")
	pidA := serverA.cmd.Process.Pid
	if first := registerWithKey(t, serverA.addr, deviceID, keyA); first.Code != "" {
		t.Fatalf("进程 A 首次注册失败：%+v", first)
	}
	stopRealServer(t, serverA)
	logA := serverA.logText(t)
	t.Logf("进程 A 日志（pid=%d）：\n%s", pidA, logA)

	if !strings.Contains(logA, "identity_bound") {
		t.Fatalf("进程 A 没有 identity_bound 日志：\n%s", logA)
	}
	if !strings.Contains(logA, "fingerprint="+identity.Fingerprint(keyA)) {
		t.Fatalf("identity_bound 日志缺少指纹 %s：\n%s", identity.Fingerprint(keyA), logA)
	}

	// 存储文件必须存活，并且认的就是公钥 A。
	stored, err := identity.Open(storePath, 0)
	if err != nil {
		t.Fatalf("进程 A 退出后身份存储不可读：%v", err)
	}
	if stored.Len() != 1 {
		t.Fatalf("存储条目数 = %d，期望 1", stored.Len())
	}
	if outcome, err := stored.CheckAndBind(deviceID, keyA, probeAt); err != nil || outcome != identity.OutcomeMatched {
		t.Fatalf("存储里的公钥不是 A：outcome=%v err=%v", outcome, err)
	}

	// --- 进程 B：同一个存储文件，换一把公钥必须被拒 ---
	serverB := startRealServer(t, "-identity-store", storePath, "-sweep-interval", "20ms")
	pidB := serverB.cmd.Process.Pid
	rejected := registerWithKey(t, serverB.addr, deviceID, keyB)
	if rejected.Code != string(protocol.ErrorIdentityChanged) {
		t.Fatalf("换钥注册应返回 %s，实际 %+v", protocol.ErrorIdentityChanged, rejected)
	}
	// 同一进程里用原公钥注册必须放行：拒绝的是"换钥"，不是"重启后注册"。
	accepted := registerWithKey(t, serverB.addr, deviceID, keyA)
	if accepted.Code != "" || accepted.PairCode == "" {
		t.Fatalf("同钥注册应放行，实际 %+v", accepted)
	}
	stopRealServer(t, serverB)
	logB := serverB.logText(t)
	t.Logf("进程 B 日志（pid=%d）：\n%s", pidB, logB)

	if !strings.Contains(logB, "identity_rejected") {
		t.Fatalf("进程 B 没有 identity_rejected 日志：\n%s", logB)
	}
	if strings.Contains(logB, "identity_bound") {
		t.Fatalf("进程 B 不应产生新的绑定（说明比较没生效）：\n%s", logB)
	}

	// 被拒的那次没有改写旧公钥。
	after, err := identity.Open(storePath, 0)
	if err != nil {
		t.Fatalf("进程 B 退出后身份存储不可读：%v", err)
	}
	if outcome, err := after.CheckAndBind(deviceID, keyA, probeAt); err != nil || outcome != identity.OutcomeMatched {
		t.Fatalf("换钥被拒之后旧公钥应原样保留：outcome=%v err=%v", outcome, err)
	}
	if outcome, err := after.CheckAndBind(deviceID, keyB, probeAt); err != nil || outcome != identity.OutcomeChanged {
		t.Fatalf("存储里不该出现公钥 B：outcome=%v err=%v", outcome, err)
	}
	if _, statErr := os.Stat(storePath); statErr != nil {
		t.Fatalf("状态目录里的存储文件应保留：%v", statErr)
	}
}
