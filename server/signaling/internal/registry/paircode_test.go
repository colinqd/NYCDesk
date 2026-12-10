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
	GenerationAlphabet string `json:"generation_alphabet"`
	NewLength          int    `json:"new_length"`
	MinLength          int    `json:"min_length"`
	MaxLength          int    `json:"max_length"`
	Vectors            []struct {
		Input         string `json:"input"`
		Normalized    string `json:"normalized"`
		Ok            bool   `json:"ok"`
		ErrorContains string `json:"error_contains"`
		Why           string `json:"why"`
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

// expectLookupCode 查一次并断言结局是某个错误码。
//
// 抽出来的理由与业务无关：同一段「Lookup + tupleOf + Fatalf」在手写用例里出现四次，
// 每次都几乎逐字相同，dup 门禁会把它算成新增重复（比例制，多写就是多扣余量）。
func expectLookupCode(t *testing.T, reg Registry, code PairCode, remote, want string) {
	t.Helper()
	_, err := reg.Lookup(context.Background(), LookupRequest{Code: code, RemoteAddr: remote})
	if err == nil {
		t.Fatalf("查询 %q 竟然成功了", code)
	}
	if got := tupleOf(t, err).code; got != want {
		t.Fatalf("查询 %q 的错误码 = %s，期望 %s", code, got, want)
	}
}

// expectRegisterRejected 注册一次并断言被某个错误码拒绝。
func expectRegisterRejected(t *testing.T, reg Registry, id DeviceID, code PairCode, want string) {
	t.Helper()
	_, err := reg.Register(context.Background(), RegisterRequest{
		DeviceID: id,
		PubKey:   []byte{0x44},
		PairCode: code,
	})
	if err == nil {
		t.Fatalf("码 %q 竟然注册成功", code)
	}
	if got := tupleOf(t, err).code; got != want {
		t.Fatalf("码 %q 的错误码 = %s，期望 %s", code, got, want)
	}
}

// TestPairCodeVectorsMatchSharedFixture 是规范化契约的 Go 一端。
//
// 断言：① 本端两个常量与共享文件里写的两张表逐字节一致（三端漂移在这里第一次能被看见）；
// ② 每条向量规范化后的**值**等于文件里写的值（不只是"合法/不合法"——值不同同样配对失败）；
// ③ 规范形式过 ValidPairCode，非法输入的规范形式是空串。
func TestPairCodeVectorsMatchSharedFixture(t *testing.T) {
	fixture := loadPairCodeFixture(t)
	if fixture.GenerationAlphabet != PairCodeAlphabet {
		t.Fatalf("生成字符表漂移：共享文件 %q，Go 侧 %q", fixture.GenerationAlphabet, PairCodeAlphabet)
	}
	if fixture.NewLength != PairCodeLength || fixture.MinLength != PairCodeMinLength ||
		fixture.MaxLength != PairCodeMaxLength {
		t.Fatalf("长度漂移：共享文件 new=%d min=%d max=%d，Go 侧 %d/%d/%d",
			fixture.NewLength, fixture.MinLength, fixture.MaxLength,
			PairCodeLength, PairCodeMinLength, PairCodeMaxLength)
	}
	// 向量被删空时上面几条仍然全绿 —— 那种"契约文件还在、契约没了"的状态必须红。
	if len(fixture.Vectors) < 20 {
		t.Fatalf("共享向量只有 %d 条，少于下界 20：契约文件被削过", len(fixture.Vectors))
	}

	for _, item := range fixture.Vectors {
		code, err := ParsePairCode(item.Input)
		if (err == nil) != item.Ok {
			t.Fatalf("ParsePairCode(%q) ok = %v，期望 %v（%s）", item.Input, err == nil, item.Ok, item.Why)
		}
		if item.Ok && string(code) != item.Normalized {
			t.Fatalf("ParsePairCode(%q) = %q，期望 %q（%s）", item.Input, code, item.Normalized, item.Why)
		}
		if !item.Ok {
			if err == nil {
				t.Fatalf("ParsePairCode(%q) 应被拒（%s）", item.Input, item.Why)
			}
			if item.ErrorContains != "" && !strings.Contains(err.Error(), item.ErrorContains) {
				t.Fatalf("ParsePairCode(%q) 的文案 %q 没点名 %q（%s）",
					item.Input, err.Error(), item.ErrorContains, item.Why)
			}
			continue
		}
		// 合法时规范形式必须幂等（再规范化一次还是它），且 ValidPairCode 认它。
		if again, err := ParsePairCode(string(code)); err != nil || string(again) != string(code) {
			t.Fatalf("规范形式不幂等：%q -> %q err=%v（%s）", code, again, err, item.Why)
		}
		if !ValidPairCode(code) {
			t.Fatalf("ValidPairCode(%q) 应为 true（%s）", code, item.Why)
		}
	}
}

// TestPairCodeGenerationAlphabetIs31EasyToCopy 钉**生成/展示**那一侧（与受理那一侧分开写）。
//
// 31 个、字符唯一、去掉 0/O/1/I/L：这是"手输一次就对"的全部保障，也是 Android
// ConnectCode.ALPHABET 必须逐字节相同的那张表。
func TestPairCodeGenerationAlphabetIs31EasyToCopy(t *testing.T) {
	if len(PairCodeAlphabet) != 31 {
		t.Fatalf("生成字符表应为 31 个字符，实际 %d（%q）", len(PairCodeAlphabet), PairCodeAlphabet)
	}
	seen := make(map[rune]bool, len(PairCodeAlphabet))
	for _, character := range PairCodeAlphabet {
		if seen[character] {
			t.Fatalf("生成字符表有重复字符 %q", string(character))
		}
		seen[character] = true
		switch character {
		case '0', 'O', '1', 'I', 'L':
			t.Fatalf("生成字符表含易混字符 %q（0/O/1/I/L 必须不在生成侧）", string(character))
		}
	}
	if PairCodeAlphabet != "23456789ABCDEFGHJKMNPQRSTUVWXYZ" {
		t.Fatalf("生成字符表被改动：%q", PairCodeAlphabet)
	}
}

// TestPairCodeAcceptanceIsAlnum36 钉**受理**那一侧：A-Z 与 0-9 全部 36 个字符、长度 6 或 8。
//
// 反例（受理侧沿用生成侧的 31 个字符）下，用户打一个含 0/O/I/L 的码就会被判"格式不合法"，
// 而 Android 的解析层是放行的 —— 那正是"我打的就是它，却连不上"。
func TestPairCodeNormalizationDoesExactlyTwoThings(t *testing.T) {
	// 规则 1 的可执行版本：只删 U+0020/U+002D、只折叠 ASCII a-z。其它一概原样。
	cases := map[string]string{
		"aB3!x9":      "AB3!X9",
		"aB3! x9":     "AB3!X9",
		"aB3!-x9":     "AB3!X9",
		"  A1B2-C3D4": "A1B2C3D4",
		"ａｂｃｄｅｆ":      "ａｂｃｄｅｆ", // 全角字母不折半角、也不大写（它不是 ASCII a-z）
		"ABCDE_2345":  "ABCDE_2345",
	}
	for input, want := range cases {
		got, err := ParsePairCode(input)
		if err != nil || string(got) != want {
			t.Fatalf("ParsePairCode(%q) = (%q, %v)，期望 %q", input, got, err, want)
		}
	}
	// 规则 2：6–64 个码点。全角 6 个字是 6 个码点（18 字节），必须按码点数而不是字节数判。
	if _, err := ParsePairCode("ａｂｃｄｅｆ"); err != nil {
		t.Fatalf("全角 6 位应按码点数判成合法：%v", err)
	}
	if _, err := ParsePairCode("12345"); err == nil {
		t.Fatal("5 位必须被拒")
	}
	if _, err := ParsePairCode(strings.Repeat("A", 65)); err == nil {
		t.Fatal("65 位必须被拒")
	}
	// 规则 3：三类字符各点名一次。
	for input, needle := range map[string]string{
		"ABCDE\t2345":     "U+0009",
		"ABCDE\n2345":     "U+000A",
		"ABCDE\u00a02345": "U+00A0",
		"ABCDE\u00002345": "U+0000",
		"P@ssw0rd":        "@",
	} {
		_, err := ParsePairCode(input)
		if err == nil || !strings.Contains(err.Error(), needle) {
			t.Fatalf("ParsePairCode(%q) 应点名 %q，实际 %v", input, needle, err)
		}
	}
}

// TestEveryGeneratableCodeIsAccepted 是「Android 能生成的码，宿主一定受理」的一对一断言。
//
// 用共享文件的 generation_alphabet 逐字符验证（单字符重复 6/8 次即覆盖"字符集 ⊆ 受理集"，
// 长度由生成侧保证）：任何由这张表拼出来的码，受理侧都必须原样接受。字符集包含关系成立，
// 长度已经对齐，所以这条断言对**任意**可生成的码成立，不是抽样。
func TestEveryGeneratableCodeIsAccepted(t *testing.T) {
	fixture := loadPairCodeFixture(t)
	if fixture.GenerationAlphabet == "" {
		t.Fatal("共享向量缺少 generation_alphabet")
	}
	for _, character := range fixture.GenerationAlphabet {
		code := strings.Repeat(string(character), PairCodeLength)
		if got, ok := NormalizePairCode(code); !ok || string(got) != code {
			t.Fatalf("可生成的码 %q 被宿主判成非法", code)
		}
	}
	// 整张表拼一遍（示例码）：把生成字符表原样取前 8 个字符，必须原样被受理。
	sample := fixture.GenerationAlphabet[:PairCodeLength]
	if got, ok := NormalizePairCode(sample); !ok || string(got) != sample {
		t.Fatalf("可生成的示例码 %q 被宿主判成非法", sample)
	}
}

// TestValidPairCodeRejectsNonCanonicalForm 钉住「码表与 wire 只认规范形式」。
//
// 宽松版（内部先规范化再判合法）会让带连字符的键进码表，而查询侧按规范形式查 ——
// 症状是"注册成功、查不到"，所以这条必须是红的。
func TestValidPairCodeRejectsNonCanonicalForm(t *testing.T) {
	// "abcd1234" 是**合法**的码，只是不是规范形式（这里要的是"没规范化就别当码用"）。
	for _, code := range []PairCode{"ABCD-1234", "abcd1234", "ABCD 1234", " 123695"} {
		if ValidPairCode(code) {
			t.Fatalf("ValidPairCode(%q) = true：非规范形式不该被当成合法码", code)
		}
	}
	for _, code := range []PairCode{"ABCD1234", "A1B2C3D4", "123695", "000000", "12345678", "ABCD0234"} {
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
	// 2026-12-09：特殊字符的码同样要「注册一种写法、任何等价写法都能查到」。
	// 这条走的是**服务端**的规范化（lookup 的入口与 register 是同一个函数），
	// 所以它钉住的是「信令 lookup 与直连 SRP 对同一个输入算出同一个码」。
	if _, err := reg.Register(ctx, RegisterRequest{
		DeviceID: "dev-special",
		PubKey:   []byte{0x44},
		PairCode: "aB3!x9",
	}); err != nil {
		t.Fatalf("特殊字符码注册失败：%v", err)
	}
	for _, form := range []string{"AB3!X9", "aB3! x9", "aB3!-x9", "ab3!X9"} {
		reply, err := reg.Lookup(ctx, LookupRequest{Code: PairCode(form), RemoteAddr: "203.0.113.73:1"})
		if err != nil {
			t.Fatalf("用写法 %q 查特殊字符码失败：%v", form, err)
		}
		if reply.Device.ID != "dev-special" {
			t.Fatalf("写法 %q 查到错误的设备：%q", form, reply.Device.ID)
		}
	}
	// 含 @ 的码在注册口就要被拒（它是连接串分隔符），错误码是 PAIR_CODE_INVALID 而不是 TAKEN。
	if _, err := reg.Register(ctx, RegisterRequest{
		DeviceID: "dev-at",
		PubKey:   []byte{0x55},
		PairCode: "aB3@x9",
	}); err == nil {
		t.Fatal("含 @ 的码必须被拒")
	} else if got := tupleOf(t, err).code; got != string(protocol.ErrorPairCodeInvalid) {
		t.Fatalf("含 @ 的码错误码 = %s，期望 PAIR_CODE_INVALID", got)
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

	for index, form := range []PairCode{"ABCD-1234", "abcd1234", "ABCD 1234"} {
		expectLookupCode(t, reg, form, fmt.Sprintf("198.51.100.%d:1", 40+index),
			string(protocol.ErrorPairCodeInvalid))
	}
	// 锁的判据要用被测对象自己的时钟（节流器用的是 Options.Now 注入的假时钟）。
	if locked := regConcrete.codeGuard.lockedFor("ABCD1234", clock.Now()); locked <= 0 {
		t.Fatal("换三种写法猜同一个码之后，单码锁定必须生效（键是规范化后的码）")
	}
	expectLookupCode(t, reg, "aBcD1234", "198.51.100.50:1", string(protocol.ErrorRateLimited))
	// 锁定范围必须极窄：另一张码照常得到 PAIR_CODE_INVALID。
	expectLookupCode(t, reg, "WXYZ9876", "198.51.100.51:1", string(protocol.ErrorPairCodeInvalid))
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
	for attempt := 1; attempt <= 3; attempt++ {
		expectLookupCode(t, reg, "12345", "203.0.113.60:1", string(protocol.ErrorPairCodeInvalid))
	}
	// 第 4 次就该撞上 IP 限流（MaxFailPerIP = 3）。
	expectLookupCode(t, reg, "12345", "203.0.113.60:1", string(protocol.ErrorRateLimited))
}

// TestRegisterRejectsMalformedCodeWithoutLeavingState 钉住「被拒的注册不留半条记录」。
func TestRegisterRejectsMalformedCodeWithoutLeavingState(t *testing.T) {
	reg, _ := newTestRegistry(t, nil)
	ctx := context.Background()

	// 注意 ABCDO234 / abc!@#123 这类**现在是合法的**（受理侧字符不限、长度 ≥ 6），
	// 所以这里的反例只能是长度不够的输入。
	for _, raw := range []string{" ", "12345", "ab-12", "a-b-c-d"} {
		expectRegisterRejected(t, reg, "dev-bad", PairCode(raw), string(protocol.ErrorPairCodeInvalid))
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

// TestCodeGuardResetsWhenOwnerReregisters：被控端「掉线 → 回来」之后，同一张码必须立刻可用。
//
// 现场（2026-12-10，COL-242）：手机切到移动网络、宿主在服务器上短暂缺失的那十几秒里，
// 客户端的每次重试都算一次「猜错」。单码预算只有 5 次、锁 10 分钟，于是宿主早就重新注册了，
// 主控端却继续吃 RATE_LIMITED（那条错误文案里带「配对码」三个字，界面上就翻成「配对码无效」）。
// 判据：谁也不会为了让码解锁去重新注册 —— 只有**真的**在被控端上点一次。所以「设备重新
// 注册自己的码」必须把这张码的失败计数清零。
func TestCodeGuardResetsWhenOwnerReregisters(t *testing.T) {
	reg, clock := newTestRegistry(t, func(o *Options) {
		o.MaxAttemptsPerCode = 3
		o.CodeLock = 10 * time.Minute
		o.MaxFailPerIP = 1000 // 隔离变量：本用例只关心单码维度
		o.FailWindow = time.Hour
	})
	ctx := context.Background()
	device := registerDevice(t, reg, "dev-dropout")
	code := device.PairCode

	// 被控端掉线：心跳停了足够久，Sweep 把设备连同它的码一起删掉（heartbeat.go 的既有语义）。
	clock.Advance(heartbeatWindow(t, reg) + time.Second)
	if removed := reg.Sweep(ctx); removed == 0 {
		t.Fatal("Sweep 没有清掉掉线的设备：用例前提不成立")
	}

	// 掉线期间主控端在重试：每次都查不到，每次都计入单码预算，直到锁定。
	for i := 0; i < 3; i++ {
		if _, err := reg.Lookup(ctx, LookupRequest{Code: code, RemoteAddr: "203.0.113.90:1"}); err == nil {
			t.Fatalf("第 %d 次查询应当失败（设备已掉线）", i+1)
		}
	}
	if _, err := reg.Lookup(ctx, LookupRequest{Code: code, RemoteAddr: "203.0.113.90:1"}); err == nil {
		t.Fatal("预算用完之后应当限流")
	} else if got := tupleOf(t, err).code; got != string(protocol.ErrorRateLimited) {
		t.Fatalf("锁定期的错误码 = %s，期望 RATE_LIMITED", got)
	}

	// 被控端回来了，重新注册自己的码。
	if _, err := reg.Register(ctx, RegisterRequest{
		DeviceID: "dev-dropout",
		PubKey:   []byte{0x01, 0x02},
		PairCode: code,
	}); err != nil {
		t.Fatalf("掉线回来的同一台设备重新注册失败：%v", err)
	}
	// 同一张码必须立刻能查到 —— 否则用户看到的就是「配对码无效/尝试次数过多」，
	// 而他什么都没输错，宿主也确实在线。
	if reply, err := reg.Lookup(ctx, LookupRequest{Code: code, RemoteAddr: "203.0.113.90:1"}); err != nil {
		t.Fatalf("设备回来之后同一张码仍然不可用：%v", err)
	} else if reply.Device.ID != "dev-dropout" {
		t.Fatalf("查到错误的设备：%q", reply.Device.ID)
	}
}
