package registry

// 服务端持久 TOFU 的语义验收（NYCD-31）。
//
// 这里测的是**跨会话**的身份：身份记录必须活在 registry 之外（`identity.Store`），
// 所以每个用例都先开一个临时存储，再把它注入 Options。内存 registry 的 9 秒心跳过期
// 不影响这些断言——它们证明的正是"设备记录消失之后信任还在"。

import (
	"bytes"
	"context"
	"errors"
	"fmt"
	"path/filepath"
	"strings"
	"sync"
	"testing"

	"nycdesk/signaling/internal/identity"
	"nycdesk/signaling/internal/protocol"
)

// logSink 收集身份事件日志（identity_bound / identity_skipped）。
type logSink struct {
	mu    sync.Mutex
	lines []string
}

func (s *logSink) logf(format string, args ...any) {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.lines = append(s.lines, fmt.Sprintf(format, args...))
}

func (s *logSink) text() string {
	s.mu.Lock()
	defer s.mu.Unlock()
	return strings.Join(s.lines, "\n")
}

func (s *logSink) count(substr string) int {
	s.mu.Lock()
	defer s.mu.Unlock()
	n := 0
	for _, line := range s.lines {
		if strings.Contains(line, substr) {
			n++
		}
	}
	return n
}

type tofuFixture struct {
	reg    Registry
	store  *identity.Store
	sink   *logSink
	path   string
	closed bool
}

func newTOFUFixture(t *testing.T, maxEntries int) *tofuFixture {
	t.Helper()
	path := filepath.Join(t.TempDir(), "device_identities.json")
	store, err := identity.Open(path, maxEntries)
	if err != nil {
		t.Fatalf("打开身份存储失败：%v", err)
	}
	sink := &logSink{}
	reg, _ := newTestRegistry(t, func(o *Options) {
		o.Identity = store
		o.Logf = sink.logf
	})
	return &tofuFixture{reg: reg, store: store, sink: sink, path: path}
}

// reopenIdentity 模拟服务端重启：关掉旧 registry，用**同一个文件**重新打开存储与新 registry。
func (f *tofuFixture) restart(t *testing.T, maxEntries int) *tofuFixture {
	t.Helper()
	if err := f.reg.Close(); err != nil {
		t.Fatalf("关闭旧 registry 失败：%v", err)
	}
	store, err := identity.Open(f.path, maxEntries)
	if err != nil {
		t.Fatalf("重开身份存储失败：%v", err)
	}
	sink := &logSink{}
	reg, _ := newTestRegistry(t, func(o *Options) {
		o.Identity = store
		o.Logf = sink.logf
	})
	return &tofuFixture{reg: reg, store: store, sink: sink, path: f.path}
}

func (f *tofuFixture) register(t *testing.T, id DeviceID, pubKey []byte) (RegisterReply, error) {
	t.Helper()
	return f.reg.Register(context.Background(), RegisterRequest{
		DeviceID:   id,
		PubKey:     pubKey,
		Profile:    "office",
		PairCode:   testPairCode(id),
		Candidates: []Candidate{{Addr: "192.168.1.10", Port: 24801, Proto: "udp", Kind: "host", Priority: 10}},
	})
}

var (
	tofuKeyA = bytes.Repeat([]byte{0x4A}, 91)
	tofuKeyB = bytes.Repeat([]byte{0x4B}, 91)
)

// 1) 首次注册 = 首次信任：落盘 + 一行 identity_bound（含指纹前 8 字节）。
func TestRegisterBindsIdentityFirstTime(t *testing.T) {
	f := newTOFUFixture(t, 0)
	if _, err := f.register(t, "dev-a", tofuKeyA); err != nil {
		t.Fatalf("首次注册失败：%v", err)
	}
	if f.store.Len() != 1 {
		t.Fatalf("首次注册后身份记录数 = %d，期望 1", f.store.Len())
	}
	logged := f.sink.text()
	if !strings.Contains(logged, "identity_bound") {
		t.Fatalf("缺少 identity_bound 日志：%q", logged)
	}
	if !strings.Contains(logged, "fingerprint="+identity.Fingerprint(tofuKeyA)) {
		t.Fatalf("identity_bound 日志没带指纹前 8 字节（%s）：%q", identity.Fingerprint(tofuKeyA), logged)
	}
}

// 2) 一致放行：同一把公钥重复注册不产生第二次绑定事件。
func TestRegisterSameKeyIsMatched(t *testing.T) {
	f := newTOFUFixture(t, 0)
	if _, err := f.register(t, "dev-a", tofuKeyA); err != nil {
		t.Fatalf("首次注册失败：%v", err)
	}
	for i := 0; i < 3; i++ {
		if _, err := f.register(t, "dev-a", tofuKeyA); err != nil {
			t.Fatalf("第 %d 次同钥注册被拒：%v", i+2, err)
		}
	}
	if n := f.sink.count("identity_bound"); n != 1 {
		t.Fatalf("identity_bound 出现 %d 次，期望 1（只有首次算绑定）", n)
	}
	if f.store.Len() != 1 {
		t.Fatalf("身份记录数 = %d，期望 1", f.store.Len())
	}
}

// mustRegister 注册并断言成功：多个用例共用的前置，避免每处重复同一段断言。
func (f *tofuFixture) mustRegister(t *testing.T, id DeviceID, pubKey []byte) {
	t.Helper()
	if _, err := f.register(t, id, pubKey); err != nil {
		t.Fatalf("注册 %s 失败：%v", id, err)
	}
}

// 3) 不一致拒绝：错误码必须是一等错误码 IDENTITY_CHANGED，且旧记录与旧配对码原样保留。
//
// 为什么连配对码一起断言：如果实现把身份检查放在"撤销旧码/覆盖记录"之后，
// 攻击者只要拿一个换过钥的 device_id 注册一次，就能把合法设备的配对码打掉。
func TestRegisterRejectsChangedIdentity(t *testing.T) {
	f := newTOFUFixture(t, 0)
	if _, err := f.register(t, "dev-a", tofuKeyA); err != nil {
		t.Fatalf("首次注册失败：%v", err)
	}

	_, err := f.register(t, "dev-a", tofuKeyB)
	if !errors.Is(err, protocol.ErrorIdentityChanged) {
		t.Fatalf("换钥注册应返回 IDENTITY_CHANGED，实际 %v", err)
	}
	var regErr *Error
	if !errors.As(err, &regErr) || regErr.Code != protocol.ErrorIdentityChanged {
		t.Fatalf("错误码应为 %s，实际 %v", protocol.ErrorIdentityChanged, err)
	}

	// 旧码仍然有效，且解析出来的公钥还是 A（记录没被覆盖）。
	reply, lookupErr := f.reg.Lookup(context.Background(), LookupRequest{
		Code: testPairCode("dev-a"), RemoteAddr: "203.0.113.7:9000",
	})
	if lookupErr != nil {
		t.Fatalf("拒绝之后旧配对码应仍有效，实际 %v", lookupErr)
	}
	if !bytes.Equal(reply.Device.PubKey, tofuKeyA) {
		t.Fatalf("被拒的注册覆盖了内存记录：%x", reply.Device.PubKey)
	}
	if f.store.Len() != 1 {
		t.Fatalf("被拒的注册改动了身份存储：%d 条", f.store.Len())
	}
}

// 4) 跨重启仍然拒绝 —— 这正是内存 registry 做不到的事（9s 后旧记录就没了）。
func TestRegisterRejectsChangedIdentityAfterRestart(t *testing.T) {
	f := newTOFUFixture(t, 0)
	if _, err := f.register(t, "dev-a", tofuKeyA); err != nil {
		t.Fatalf("首次注册失败：%v", err)
	}

	restarted := f.restart(t, 0)
	// 新进程里没有任何内存记录：先确认设备确实"从未注册过"。
	if _, err := restarted.reg.Lookup(context.Background(), LookupRequest{Code: "000000", RemoteAddr: "203.0.113.8:9000"}); err == nil {
		t.Fatal("新 registry 不该有任何设备记录")
	}
	if _, err := restarted.register(t, "dev-a", tofuKeyA); err != nil {
		t.Fatalf("重启后同钥注册应放行：%v", err)
	}
	if _, err := restarted.register(t, "dev-a", tofuKeyB); !errors.Is(err, protocol.ErrorIdentityChanged) {
		t.Fatalf("重启后换钥注册应返回 IDENTITY_CHANGED，实际 %v", err)
	}
}

// 5) 无公钥兼容：老客户端不带 pub_key —— 不绑定、不校验。
func TestRegisterWithoutPubKeySkipsBinding(t *testing.T) {
	f := newTOFUFixture(t, 0)
	if _, err := f.register(t, "dev-legacy", nil); err != nil {
		t.Fatalf("不带公钥的注册必须照常成功：%v", err)
	}
	if f.store.Len() != 0 {
		t.Fatalf("不带公钥不应产生身份记录：%d 条", f.store.Len())
	}
	// 同一个 device_id 再带公钥注册 = 首次信任（此前没有记录）。
	if _, err := f.register(t, "dev-legacy", tofuKeyA); err != nil {
		t.Fatalf("同 id 首次带公钥注册应成功：%v", err)
	}
	if f.store.Len() != 1 {
		t.Fatalf("首次带公钥后记录数 = %d，期望 1", f.store.Len())
	}
}

// 6) 占位串不是身份：身份不可用的 host 写 "nycdesk-dev"，不能把它绑成信任记录。
//
// 不这么做的后果：一台降级运行的 host（身份模块不可用）会被永久钉死在一个假公钥上，
// 等它的真实身份恢复后要求运维 reset —— 一个"降级导致的拒绝"。
func TestRegisterPlaceholderPubKeyDoesNotBind(t *testing.T) {
	f := newTOFUFixture(t, 0)
	placeholder := []byte("nycdesk-dev")
	if _, err := f.register(t, "dev-host", placeholder); err != nil {
		t.Fatalf("占位公钥的注册必须照常成功：%v", err)
	}
	if f.store.Len() != 0 {
		t.Fatalf("占位串不该进身份存储：%d 条", f.store.Len())
	}
	if !strings.Contains(f.sink.text(), "identity_skipped") {
		t.Fatalf("应留下 identity_skipped 日志：%q", f.sink.text())
	}
	// 身份恢复后带真公钥注册 = 首次信任。
	if _, err := f.register(t, "dev-host", tofuKeyA); err != nil {
		t.Fatalf("真公钥注册应成功：%v", err)
	}
}

// 7) 上限：满了拒绝新绑定，明确报错，已绑定的设备不受影响。
func TestRegisterStoreFullRefusesNewDevice(t *testing.T) {
	f := newTOFUFixture(t, 1)
	if _, err := f.register(t, "dev-a", tofuKeyA); err != nil {
		t.Fatalf("首次注册失败：%v", err)
	}
	_, err := f.register(t, "dev-b", tofuKeyB)
	if err == nil {
		t.Fatal("超过身份记录上限必须拒绝新绑定")
	}
	if !strings.Contains(err.Error(), "已满") {
		t.Fatalf("错误信息应说明存储已满，实际 %v", err)
	}
	if _, again := f.register(t, "dev-a", tofuKeyA); again != nil {
		t.Fatalf("存储满不应影响已绑定设备：%v", again)
	}
}

// 8) connect 侧的不一致也升级为一等错误码（原来只是 AUTH_FAILED 文案里的标记）。
func TestConnectRejectsChangedPubKeyWithIdentityChanged(t *testing.T) {
	f := newTOFUFixture(t, 0)
	ctx := context.Background()
	if _, err := f.register(t, "dev-host", tofuKeyA); err != nil {
		t.Fatalf("host 注册失败：%v", err)
	}
	viewerReply, err := f.register(t, "dev-viewer", tofuKeyA)
	if err != nil {
		t.Fatalf("viewer 注册失败：%v", err)
	}
	_ = viewerReply

	viewerPeer := Peer{ID: "p-view", Device: "dev-viewer"}
	err = f.reg.ConnectWithPeer(ctx, ConnectRequest{
		SessionID: "sess-bad", Target: "dev-host",
		Requester: viewerPeer, RequesterPubKey: tofuKeyB,
	})
	if !errors.Is(err, protocol.ErrorIdentityChanged) {
		t.Fatalf("connect 换钥应返回 IDENTITY_CHANGED，实际 %v", err)
	}
	if err := f.reg.ConnectWithPeer(ctx, ConnectRequest{
		SessionID: "sess-ok", Target: "dev-host",
		Requester: viewerPeer, RequesterPubKey: tofuKeyA,
	}); err != nil {
		t.Fatalf("connect 同钥应放行：%v", err)
	}
}
