package registry

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"math/rand"
	"os"
	"strings"
	"testing"
	"time"

	"nycdesk/signaling/internal/protocol"
)

// deterministicReader 返回可复现的随机字节流（固定种子），让中继令牌用例稳定。
func deterministicReader(seed int64) io.Reader {
	return rand.New(rand.NewSource(seed))
}

// failingReader 模拟随机源故障。
type failingReader struct{}

func (failingReader) Read([]byte) (int, error) { return 0, errors.New("随机源故障") }

// pairCodeFixture 是 tests/fixtures/paircode_vectors.json 的结构。
//
// C++ 侧（tests/native/pair_code_test.cpp）读的是**同一份**文件：三种语言各写一份实现
// 是必然的，但"怎么规范化"只能有一个来源。
type pairCodeFixture struct {
	Alphabet     string `json:"alphabet"`
	NewLength    int    `json:"new_length"`
	LegacyLength int    `json:"legacy_length"`
	Vectors      []struct {
		Input      string `json:"input"`
		Normalized string `json:"normalized"`
		Valid      bool   `json:"valid"`
		Why        string `json:"why"`
	} `json:"vectors"`
}

func loadPairCodeFixture(t *testing.T) pairCodeFixture {
	t.Helper()
	const path = "../../../../tests/fixtures/paircode_vectors.json"
	raw, err := os.ReadFile(path)
	if err != nil {
		t.Fatalf("读共享向量 %s 失败：%v", path, err)
	}
	var fixture pairCodeFixture
	if err := json.Unmarshal(raw, &fixture); err != nil {
		t.Fatalf("共享向量不是合法 JSON：%v", err)
	}
	return fixture
}

// TestPairCodeVectorsMatchSharedFixture 是规范化契约的 Go 一端。
//
// 断言三件事：① 本端常量与共享文件里写的字符表/长度一致（三端漂移在这里第一次能被看见）；
// ② 每条向量规范化后的**值**等于文件里写的值（不只是"合法/不合法"——值不同同样配对失败）；
// ③ 规范形式过 ValidPairCode，非法输入的规范形式是空串。
func TestPairCodeVectorsMatchSharedFixture(t *testing.T) {
	fixture := loadPairCodeFixture(t)
	if fixture.Alphabet != PairCodeAlphabet {
		t.Fatalf("字符表漂移：共享文件 %q，Go 侧 %q", fixture.Alphabet, PairCodeAlphabet)
	}
	if fixture.NewLength != PairCodeLength || fixture.LegacyLength != LegacyPairCodeDigits {
		t.Fatalf("长度漂移：共享文件 new=%d legacy=%d，Go 侧 %d/%d",
			fixture.NewLength, fixture.LegacyLength, PairCodeLength, LegacyPairCodeDigits)
	}
	if len(PairCodeAlphabet) == 0 || len(PairCodeAlphabet) != 32 {
		t.Fatalf("字符表长度应为 32（31 字符表 ∪ {'1'}），实际 %d", len(PairCodeAlphabet))
	}
	// 易混字符一个都不许留在表里：这是"手输一次就对"的全部保障。
	for _, banned := range []byte{'0', 'O', 'I', 'L'} {
		if strings.ContainsRune(PairCodeAlphabet, rune(banned)) {
			t.Fatalf("字符表含易混字符 %q", string(banned))
		}
	}
	// 向量被删空时上面几条仍然全绿 —— 那种"契约文件还在、契约没了"的状态必须红。
	if len(fixture.Vectors) < 20 {
		t.Fatalf("共享向量只有 %d 条，少于下界 20：契约文件被削过", len(fixture.Vectors))
	}

	for _, item := range fixture.Vectors {
		normalized, valid := NormalizePairCode(item.Input)
		if valid != item.Valid {
			t.Fatalf("NormalizePairCode(%q) 合法性 = %v，期望 %v（%s）", item.Input, valid, item.Valid, item.Why)
		}
		if string(normalized) != item.Normalized {
			t.Fatalf("NormalizePairCode(%q) = %q，期望 %q（%s）", item.Input, normalized, item.Normalized, item.Why)
		}
		if got := ValidPairCode(PairCode(item.Normalized)); got != item.Valid {
			t.Fatalf("ValidPairCode(%q) = %v，期望 %v（%s）", item.Normalized, got, item.Valid, item.Why)
		}
	}
}

// TestValidPairCodeRejectsNonCanonicalForm 钉住「码表与 wire 只认规范形式」。
//
// 宽松版（内部先规范化再判合法）会让带连字符的键进码表，而查询侧按规范形式查 ——
// 症状是"注册成功、查不到"，所以这条必须是红的。
func TestValidPairCodeRejectsNonCanonicalForm(t *testing.T) {
	for _, code := range []PairCode{"ABCD-1234", "abcd1234", "ABCD 1234", " 123695"} {
		if ValidPairCode(code) {
			t.Fatalf("ValidPairCode(%q) = true：非规范形式不该被当成合法码", code)
		}
	}
	for _, code := range []PairCode{"ABCD1234", "A1B2C3D4", "123695", "000000", "12345678"} {
		if !ValidPairCode(code) {
			t.Fatalf("ValidPairCode(%q) = false：规范形式被判成非法", code)
		}
	}
}

// TestRegisterAndLookupNormalizeTheSameWay 是端到端的一半：写出一个写法、用另一个写法查。
//
// 为什么要三处断言：只测"能查到"时，一个把规范化放在**读取**侧的实现同样全绿，
// 而它的码表里存的是带连字符的键 —— 下一台设备用规范写法注册同一个码时会**不冲突**
// （PAIR_CODE_TAKEN 不触发），两台在线被控端共用一个码。冲突那条断言就是为此。
func TestRegisterAndLookupNormalizeTheSameWay(t *testing.T) {
	reg, _ := newTestRegistry(t, nil)
	ctx := context.Background()

	if _, err := reg.Register(ctx, RegisterRequest{
		DeviceID: "dev-new-code",
		PubKey:   []byte{0x11},
		PairCode: "abcd-1234",
	}); err != nil {
		t.Fatalf("带连字符/小写的新码注册失败：%v", err)
	}
	// 同一个码的四种写法：规范形式、小写、空格分隔、连字符分隔。
	for _, form := range []string{"ABCD1234", "abcd1234", "ABCD 1234", "ABCD-1234"} {
		reply, err := reg.Lookup(ctx, LookupRequest{Code: PairCode(form), RemoteAddr: "203.0.113.71:1"})
		if err != nil {
			t.Fatalf("用写法 %q 查同一个码失败：%v", form, err)
		}
		if reply.Device.ID != "dev-new-code" {
			t.Fatalf("写法 %q 查到错误的设备：%q", form, reply.Device.ID)
		}
	}
	// 旧 6 位码：带分隔符与空格同样等价。
	if _, err := reg.Register(ctx, RegisterRequest{
		DeviceID: "dev-legacy-code",
		PubKey:   []byte{0x22},
		PairCode: "123-695",
	}); err != nil {
		t.Fatalf("旧 6 位码（带连字符）注册失败：%v", err)
	}
	if _, err := reg.Lookup(ctx, LookupRequest{Code: " 123 695 ", RemoteAddr: "203.0.113.72:1"}); err != nil {
		t.Fatalf("用另一种写法查旧码失败：%v", err)
	}
	// 冲突判据必须建立在规范形式上：另一台设备用规范写法注册同一个码要 PAIR_CODE_TAKEN。
	_, err := reg.Register(ctx, RegisterRequest{
		DeviceID: "dev-impostor",
		PubKey:   []byte{0x33},
		PairCode: "ABCD1234",
	})
	if err == nil {
		t.Fatal("同一张码的第二台在线被控端必须被拒（PAIR_CODE_TAKEN）")
	}
	if got := tupleOf(t, err).code; got != string(protocol.ErrorPairCodeTaken) {
		t.Fatalf("冲突错误码 = %s，期望 PAIR_CODE_TAKEN", got)
	}
}

// TestCodeGuardCountsEveryFormOfTheSameCode 是**安全**断言：同一张码换个写法不算新的一次尝试。
//
// 反例（规范化只做在查表、不做在节流键上）下，攻击者只要把连字符/大小写轮着写，
// 5 次上限就会被放大成几十上百次 —— 单码锁定形同虚设。
func TestCodeGuardCountsEveryFormOfTheSameCode(t *testing.T) {
	reg, clock := newTestRegistry(t, func(o *Options) {
		o.MaxAttemptsPerCode = 3
		o.CodeLock = time.Minute
		o.MaxFailPerIP = 1000 // 隔离变量：本用例只关心单码维度
		o.FailWindow = time.Hour
	})
	regConcrete := reg.(*registry)

	forms := []PairCode{"ABCD-1234", "abcd1234", "ABCD 1234"}
	for index, form := range forms {
		if _, err := reg.Lookup(context.Background(), LookupRequest{
			Code:       form,
			RemoteAddr: fmt.Sprintf("198.51.100.%d:1", 40+index),
		}); err == nil {
			t.Fatalf("未注册的码 %q 竟然查到了设备", form)
		}
	}
	// 锁的判据要用被测对象自己的时钟（节流器用的是 Options.Now 注入的假时钟）。
	if locked := regConcrete.codeGuard.lockedFor("ABCD1234", clock.Now()); locked <= 0 {
		t.Fatal("换三种写法猜同一个码之后，单码锁定必须生效（键是规范化后的码）")
	}
	_, err := reg.Lookup(context.Background(), LookupRequest{Code: "aBcD1234", RemoteAddr: "198.51.100.50:1"})
	if got := tupleOf(t, err).code; got != string(protocol.ErrorRateLimited) {
		t.Fatalf("第四种写法错误码 = %s，期望 RATE_LIMITED", got)
	}
	// 锁定范围必须极窄：另一张码照常得到 PAIR_CODE_INVALID。
	_, err = reg.Lookup(context.Background(), LookupRequest{Code: "WXYZ9876", RemoteAddr: "198.51.100.51:1"})
	if got := tupleOf(t, err).code; got != string(protocol.ErrorPairCodeInvalid) {
		t.Fatalf("无关的码被牵连，错误码 = %s", got)
	}
}

// TestLookupCountsMalformedInputAgainstTheIpLimiter 钉住「规范化没有顺手放宽限流」。
//
// 格式不合法的码键不了「单码」维度（它不可能是任何设备的码），但它是**一次失败的查询**，
// 必须照常计入 IP 维度。反例（早期返回、完全不计数）下，攻击者只要把码写成非法形态
// 就能无限次查询而不触发 ipLimiter。
func TestLookupCountsMalformedInputAgainstTheIpLimiter(t *testing.T) {
	reg, _ := newTestRegistry(t, func(o *Options) {
		o.MaxFailPerIP = 3
		o.FailWindow = time.Hour
		o.MaxAttemptsPerCode = 1000 // 隔离变量：本用例只看 IP 维度
	})
	ctx := context.Background()
	for attempt := 1; attempt <= 3; attempt++ {
		_, err := reg.Lookup(ctx, LookupRequest{Code: "12345", RemoteAddr: "203.0.113.60:1"})
		if got := tupleOf(t, err).code; got != string(protocol.ErrorPairCodeInvalid) {
			t.Fatalf("第 %d 次非法格式错误码 = %s，期望 PAIR_CODE_INVALID", attempt, got)
		}
	}
	_, err := reg.Lookup(ctx, LookupRequest{Code: "12345", RemoteAddr: "203.0.113.60:1"})
	if got := tupleOf(t, err).code; got != string(protocol.ErrorRateLimited) {
		t.Fatalf("第 4 次错误码 = %s，期望 RATE_LIMITED（非法格式必须计入 IP 限流）", got)
	}
}

// TestRegisterRejectsMalformedCodeWithoutLeavingState 钉住「被拒的注册不留半条记录」。
func TestRegisterRejectsMalformedCodeWithoutLeavingState(t *testing.T) {
	reg, _ := newTestRegistry(t, nil)
	ctx := context.Background()

	for _, raw := range []string{" ", "abc1234", "ABCD123", "ABCDO234", "12345A"} {
		_, err := reg.Register(ctx, RegisterRequest{DeviceID: "dev-bad", PubKey: []byte{0x44}, PairCode: PairCode(raw)})
		if err == nil {
			t.Fatalf("非法码 %q 竟然注册成功", raw)
		}
		if got := tupleOf(t, err).code; got != string(protocol.ErrorPairCodeInvalid) {
			t.Fatalf("非法码 %q 的错误码 = %s，期望 PAIR_CODE_INVALID", raw, got)
		}
	}
	// 同一台设备紧接着用一个合法码注册必须成功：被拒的那几次不能占着 device_id。
	if _, err := reg.Register(ctx, RegisterRequest{
		DeviceID: "dev-bad",
		PubKey:   []byte{0x44},
		PairCode: "ABCDE234",
	}); err != nil {
		t.Fatalf("被拒的注册留下了状态：%v", err)
	}
}

func TestRelayTokenIsHex32(t *testing.T) {
	token, err := relayToken(deterministicReader(7))
	if err != nil {
		t.Fatalf("relayToken 失败：%v", err)
	}
	if len(token) != 32 {
		t.Fatalf("令牌长度应为 32，实际 %d（%q）", len(token), token)
	}
	for _, char := range token {
		if !strings.ContainsRune("0123456789abcdef", char) {
			t.Fatalf("令牌含非十六进制字符：%q", token)
		}
	}
	if _, err := relayToken(failingReader{}); err == nil {
		t.Fatal("随机源失败时 relayToken 必须报错")
	}
}
