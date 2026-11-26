package endpointconfig

import (
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"nycdesk/signaling/internal/secure"
)

// 时间基准固定：内置默认的 valid_from/valid_until 是常量，测试不能依赖跑测那天的墙上时间。
var testNow = time.Date(2026, 11, 26, 12, 0, 0, 0, time.UTC)

const (
	pinA = "7a6707d8933ea52dd50cdce1429746d8fa1b354332caf4012341e2224faddc80"
	pinB = "1111111111111111111111111111111111111111111111111111111111111111"
	pinC = "2222222222222222222222222222222222222222222222222222222222222222"
	pinD = "3333333333333333333333333333333333333333333333333333333333333333"
	pinE = "4444444444444444444444444444444444444444444444444444444444444444"
	// 现役部署随包的**中间 CA** pin（信令；D-053 之后客户端钉的对象）。
	pinBundledCA = "c4086715c4d1ebb1570bc104892f94b8ba0fddd517b9b2655186a94ab303b559"
)

func doc(endpoints string) string {
	return `{"schema":1,"version":20261126,"endpoints":[` + endpoints + `],` +
		`"valid_from":"2026-11-26T00:00:00Z","valid_until":"2027-02-26T00:00:00Z",` +
		`"signing_key_id":null,"signature":null}`
}

func ep(host string, port any, pins []string) string {
	quoted := make([]string, 0, len(pins))
	for _, p := range pins {
		quoted = append(quoted, `"`+p+`"`)
	}
	return `{"host":"` + host + `","port":` + toString(port) + `,"pins":[` + strings.Join(quoted, ",") + `]}`
}

func toString(v any) string {
	switch value := v.(type) {
	case string:
		return value
	case int:
		return itoa(value)
	default:
		panic("unsupported")
	}
}

func itoa(v int) string {
	if v == 0 {
		return "0"
	}
	digits := []byte{}
	for v > 0 {
		digits = append([]byte{byte('0' + v%10)}, digits...)
		v /= 10
	}
	return string(digits)
}

func TestParseAcceptsDocumentAndNormalisesPins(t *testing.T) {
	upper := strings.ToUpper(pinB)
	raw := doc(ep("signal.aisvr.asia", 3000, []string{upper, pinA, pinA}))
	parsed, err := Parse([]byte(raw))
	if err != nil {
		t.Fatalf("合法配置被拒：%v", err)
	}
	if parsed.Schema != 1 || parsed.Version != 20261126 {
		t.Fatalf("schema/version 解析错误：%d/%d", parsed.Schema, parsed.Version)
	}
	if len(parsed.Endpoints) != 1 {
		t.Fatalf("endpoints 条数 = %d，期望 1", len(parsed.Endpoints))
	}
	only := parsed.Endpoints[0]
	if only.Host != "signal.aisvr.asia" || only.Port != 3000 {
		t.Fatalf("host/port 解析错误：%q:%d", only.Host, only.Port)
	}
	// 大小写归一化 + 去重：pin 是身份值，写两遍不改变信任集，也不该让「4 条上限」提前触发。
	if len(only.Pins) != 2 || only.Pins[0] != pinB || only.Pins[1] != pinA {
		t.Fatalf("pins 未按「小写 + 去重」归一：%v", only.Pins)
	}
	if !parsed.ValidUntil.Equal(time.Date(2027, 2, 26, 0, 0, 0, 0, time.UTC)) {
		t.Fatalf("valid_until 解析错误：%v", parsed.ValidUntil)
	}
	if parsed.SigningKeyID != nil || parsed.Signature != nil {
		t.Fatal("签名占位字段应为 nil，且不参与任何判定")
	}
	if err := parsed.CheckWindow(testNow); err != nil {
		t.Fatalf("窗口内的配置被判过期：%v", err)
	}
}

func TestParseAllowsSignaturePlaceholders(t *testing.T) {
	// 允许存在（甚至非空）、不验签、不许因此报错：W1.3 才会真正使用它们。
	raw := `{"schema":1,"version":7,"endpoints":[` + ep("10.1.2.3", 3000, []string{pinA}) + `],` +
		`"valid_until":"2027-02-26T00:00:00Z","signing_key_id":"kid-2026","signature":"not-verified"}`
	parsed, err := Parse([]byte(raw))
	if err != nil {
		t.Fatalf("带签名占位的配置必须能被解析：%v", err)
	}
	if parsed.SigningKeyID == nil || *parsed.SigningKeyID != "kid-2026" {
		t.Fatal("signing_key_id 未原样保留")
	}
	if parsed.Signature == nil || *parsed.Signature != "not-verified" {
		t.Fatal("signature 未原样保留")
	}
}

func TestParseRejectsBadSchema(t *testing.T) {
	cases := map[string]string{
		"schema=2":    `{"schema":2,"version":1,"endpoints":[` + ep("a.example.com", 3000, []string{pinA}) + `],"valid_until":"2027-01-01T00:00:00Z"}`,
		"缺 schema":    `{"version":1,"endpoints":[` + ep("a.example.com", 3000, []string{pinA}) + `],"valid_until":"2027-01-01T00:00:00Z"}`,
		"schema 是字符串": `{"schema":"1","version":1,"endpoints":[` + ep("a.example.com", 3000, []string{pinA}) + `],"valid_until":"2027-01-01T00:00:00Z"}`,
	}
	for name, raw := range cases {
		if _, err := Parse([]byte(raw)); err == nil {
			t.Fatalf("%s：必须拒绝", name)
		}
	}
}

func TestParseRejectsBadHost(t *testing.T) {
	bad := []string{
		"https://signal.aisvr.asia", // 带 scheme
		"signal.aisvr.asia:3000",    // 带端口
		"signal.aisvr.asia/path",    // 带路径
		"",                          // 空
		" sig nal.asia",             // 空白
		"-bad.example.com",          // 标签以 - 开头
		"bad-.example.com",          // 标签以 - 结尾
		"999.1.2.3",                 // 全数字但不是合法 IPv4
		"host..example.com",         // 空标签
	}
	for _, host := range bad {
		raw := doc(ep(host, 3000, []string{pinA}))
		_, err := Parse([]byte(raw))
		if err == nil {
			t.Fatalf("host=%q 必须被拒绝", host)
		}
		if !strings.Contains(err.Error(), "host") {
			t.Fatalf("host=%q 的错误信息应点名 host 字段，实际：%v", host, err)
		}
	}
}

func TestParseAcceptsHostForms(t *testing.T) {
	good := []string{"signal.aisvr.asia", "localhost", "a-b.c-d.example", "54.123.45.67"}
	for _, host := range good {
		if _, err := Parse([]byte(doc(ep(host, 3000, []string{pinA})))); err != nil {
			t.Fatalf("host=%q 应被接受：%v", host, err)
		}
	}
}

func TestParseRejectsBadPort(t *testing.T) {
	cases := map[string]string{
		"0":      ep("a.example.com", 0, []string{pinA}),
		"65536":  ep("a.example.com", 65536, []string{pinA}),
		"负数":     ep("a.example.com", -1, []string{pinA}),
		"字符串端口":  `{"host":"a.example.com","port":"3000","pins":["` + pinA + `"]}`,
		"缺 port": `{"host":"a.example.com","pins":["` + pinA + `"]}`,
	}
	for name, endpoint := range cases {
		if _, err := Parse([]byte(doc(endpoint))); err == nil {
			t.Fatalf("%s：必须拒绝", name)
		}
	}
}

func TestParseRejectsBadPins(t *testing.T) {
	cases := map[string][]string{
		"空数组":        {},
		"少一位 hex":    {pinA[:63]},
		"多一位 hex":    {pinA + "0"},
		"非 hex 字符":   {strings.Repeat("z", 64)},
		"超过 MaxPins": {pinA, pinB, pinC, pinD, pinE},
	}
	for name, pins := range cases {
		if _, err := Parse([]byte(doc(ep("a.example.com", 3000, pins)))); err == nil {
			t.Fatalf("%s：必须拒绝", name)
		}
	}
	// 上限必须就是 secure.MaxPins，不许另造一个数字。
	if MaxPins != secure.MaxPins {
		t.Fatalf("endpointconfig.MaxPins=%d 必须等于 secure.MaxPins=%d", MaxPins, secure.MaxPins)
	}
	exactly := []string{pinA, pinB, pinC, pinD}
	if _, err := Parse([]byte(doc(ep("a.example.com", 3000, exactly)))); err != nil {
		t.Fatalf("%d 条 pin（上限）应被接受：%v", len(exactly), err)
	}
}

func TestParseRejectsEmptyEndpoints(t *testing.T) {
	raw := `{"schema":1,"version":1,"endpoints":[],"valid_until":"2027-01-01T00:00:00Z"}`
	if _, err := Parse([]byte(raw)); err == nil {
		t.Fatal("endpoints 为空必须拒绝")
	}
}

func TestParseRejectsMissingValidUntil(t *testing.T) {
	raw := `{"schema":1,"version":1,"endpoints":[` + ep("a.example.com", 3000, []string{pinA}) + `]}`
	if _, err := Parse([]byte(raw)); err == nil {
		t.Fatal("valid_until 必填：缺省必须拒绝（否则配置永不过期）")
	}
}

func TestCheckWindow(t *testing.T) {
	parsed, err := Parse([]byte(doc(ep("a.example.com", 3000, []string{pinA}))))
	if err != nil {
		t.Fatalf("解析失败：%v", err)
	}
	if err := parsed.CheckWindow(time.Date(2026, 11, 25, 23, 59, 59, 0, time.UTC)); err == nil {
		t.Fatal("valid_from 之前必须拒绝（尚未生效）")
	}
	if err := parsed.CheckWindow(time.Date(2027, 2, 26, 0, 0, 0, 0, time.UTC)); err == nil {
		t.Fatal("valid_until 当刻必须拒绝（>= 即过期）")
	}
	if err := parsed.CheckWindow(time.Date(2027, 2, 25, 23, 59, 59, 0, time.UTC)); err != nil {
		t.Fatalf("窗口内应通过：%v", err)
	}
}

func TestEndpointPinSet(t *testing.T) {
	endpoint := Endpoint{Host: "a.example.com", Port: 3000, Pins: []string{pinA, pinB}}
	set, err := endpoint.PinSet()
	if err != nil {
		t.Fatalf("合法 pin 构造 PinSet 失败：%v", err)
	}
	if set.Len() != 2 {
		t.Fatalf("PinSet 条数 = %d，期望 2", set.Len())
	}
}

// session_pins 与会话身份：与信令 pins 是两张证书，互不回退。
func TestParseSessionPins(t *testing.T) {
	doc := `{"schema":1,"version":1,"endpoints":[{"host":"a.example.com","port":3000,"pins":["` +
		pinA + `"],"session_pins":["` + strings.ToUpper(pinB) + `","` + pinB + `"]}],` +
		`"valid_until":"2027-01-01T00:00:00Z"}`
	cfg, err := Parse([]byte(doc))
	if err != nil {
		t.Fatalf("合法 session_pins 必须解析成功：%v", err)
	}
	got := cfg.Endpoints[0]
	if len(got.SessionPins) != 1 || got.SessionPins[0] != pinB {
		t.Fatalf("session_pins 应小写归一 + 去重为 [%s]，实际 %v", pinB, got.SessionPins)
	}
	if len(got.Pins) != 1 || got.Pins[0] != pinA {
		t.Fatalf("pins 不该被 session_pins 影响：%v", got.Pins)
	}

	// 只有 pins、没有 session_pins：会话身份为空，**不跨字段回退**。
	only, err := Parse([]byte(`{"schema":1,"version":1,"endpoints":[` + ep("a.example.com", 3000, []string{pinA}) + `],"valid_until":"2027-01-01T00:00:00Z"}`))
	if err != nil {
		t.Fatalf("解析失败：%v", err)
	}
	if len(only.Endpoints[0].SessionPins) != 0 {
		t.Fatalf("缺 session_pins 时会话身份必须为空，实际 %v", only.Endpoints[0].SessionPins)
	}

	bad := `{"schema":1,"version":1,"endpoints":[{"host":"a.example.com","port":3000,"pins":["` + pinA +
		`"],"session_pins":["not-a-pin"]}],"valid_until":"2027-01-01T00:00:00Z"}`
	if _, err := Parse([]byte(bad)); err == nil || !strings.Contains(err.Error(), "session_pins") {
		t.Fatalf("非法 session_pins 必须被拒且点名字段，实际错误：%v", err)
	}
}

func TestBundledDefaults(t *testing.T) {
	bundled, err := Bundled()
	if err != nil {
		t.Fatalf("内置默认必须能解析：%v", err)
	}
	primary := bundled.Endpoints[0]
	if primary.Host != "signal.aisvr.asia" || primary.Port != 3000 {
		t.Fatalf("内置默认端点 = %s:%d，期望 signal.aisvr.asia:3000", primary.Host, primary.Port)
	}
	// 信令 pin 的对象是**中间 CA**；会话身份仍是那套自签身份的叶子（两个字段口径不同）。
	if len(primary.Pins) != 1 || primary.Pins[0] != pinBundledCA {
		t.Fatalf("内置默认 pin 非法（必须是中间 CA 的 pin）：%v", primary.Pins)
	}
	if primary.Pins[0] == pinA {
		t.Fatal("内置默认 pin 还是旧的叶子值：钉中间 CA 之后它会让所有新客户端 TLS_PIN_MISMATCH")
	}
	// 会话身份是**另一个字段**：内置默认里也必须带着，否则桌面/Android 会以"未配置"退回明文。
	if len(primary.SessionPins) != 1 || primary.SessionPins[0] != pinA {
		t.Fatalf("内置默认 session_pins 非法（会话通道钉叶子）：%v", primary.SessionPins)
	}
	if err := bundled.CheckWindow(testNow); err != nil {
		t.Fatalf("内置默认在 %s 必须有效（发版时同步刷新时间窗）：%v", testNow, err)
	}
}

func TestResolvePrecedence(t *testing.T) {
	dir := t.TempDir()
	filePath := filepath.Join(dir, "endpoint.json")
	fileDoc := doc(ep("file.example.com", 4000, []string{pinB}))
	if err := os.WriteFile(filePath, []byte(fileDoc), 0o600); err != nil {
		t.Fatalf("写临时配置失败：%v", err)
	}

	// 只有内置默认。
	got, err := ResolveAt(testNow, Options{})
	if err != nil {
		t.Fatalf("只靠内置默认必须能解析：%v", err)
	}
	if got.Source != SourceBundled || got.Endpoint.Host != "signal.aisvr.asia" {
		t.Fatalf("期望内置默认生效，实际 %s %s", got.Source, got.Endpoint.Host)
	}

	// 配置文件覆盖内置默认。
	got, err = ResolveAt(testNow, Options{FilePath: filePath})
	if err != nil {
		t.Fatalf("配置文件存在时必须能解析：%v", err)
	}
	if got.Source != SourceFile || got.Endpoint.Host != "file.example.com" || got.Endpoint.Port != 4000 {
		t.Fatalf("配置文件未覆盖内置默认：%s %s:%d", got.Source, got.Endpoint.Host, got.Endpoint.Port)
	}
	if got.Version != 20261126 {
		t.Fatalf("版本未透出：%d", got.Version)
	}
	if len(got.Endpoint.Pins) != 1 || got.Endpoint.Pins[0] != pinB {
		t.Fatalf("pin 未随配置文件生效：%v", got.Endpoint.Pins)
	}

	// 用户层（UI 填写）覆盖配置文件：只给 host/port 时 pin 继承配置层。
	user := Endpoint{Host: "user.example.com", Port: 5000}
	got, err = ResolveAt(testNow, Options{User: &user, FilePath: filePath})
	if err != nil {
		t.Fatalf("用户层必须能解析：%v", err)
	}
	if got.Source != SourceUser || got.Endpoint.Host != "user.example.com" || got.Endpoint.Port != 5000 {
		t.Fatalf("用户层未生效：%s %s:%d", got.Source, got.Endpoint.Host, got.Endpoint.Port)
	}
	if got.PinSource != SourceFile {
		t.Fatalf("用户层省略 pin 时应继承配置文件，实际 PinSource=%s", got.PinSource)
	}
	if len(got.Endpoint.Pins) != 1 || got.Endpoint.Pins[0] != pinB {
		t.Fatalf("用户层省略 pin 时 pins 未继承：%v", got.Endpoint.Pins)
	}

	// 用户层显式给 pin：用自己的。
	user.Pins = []string{pinC}
	got, err = ResolveAt(testNow, Options{User: &user, FilePath: filePath})
	if err != nil {
		t.Fatalf("用户层带 pin 必须能解析：%v", err)
	}
	if got.PinSource != SourceUser || len(got.Endpoint.Pins) != 1 || got.Endpoint.Pins[0] != pinC {
		t.Fatalf("用户层显式 pin 未生效：%s %v", got.PinSource, got.Endpoint.Pins)
	}

	// 命令行 --addr 优先级最高（地址来自 CLI，pin 仍继承配置层）。
	got, err = ResolveAt(testNow, Options{User: &user, FilePath: filePath, CLIAddr: "192.0.2.7:9000"})
	if err != nil {
		t.Fatalf("CLI 覆盖必须能解析：%v", err)
	}
	if got.Source != SourceCLI || got.Endpoint.Host != "192.0.2.7" || got.Endpoint.Port != 9000 {
		t.Fatalf("CLI 覆盖未生效：%s %s:%d", got.Source, got.Endpoint.Host, got.Endpoint.Port)
	}
	if got.PinSource != SourceUser {
		t.Fatalf("CLI 只覆盖地址，pin 应沿用用户层，实际 %s", got.PinSource)
	}
}

func TestResolveRejectsBrokenLayers(t *testing.T) {
	dir := t.TempDir()

	// 配置文件存在但坏了：必须报错，**不许**回退内置默认（否则运维的笔误会被静默吞掉）。
	badPath := filepath.Join(dir, "broken.json")
	if err := os.WriteFile(badPath, []byte(`{"schema":1`), 0o600); err != nil {
		t.Fatal(err)
	}
	if _, err := ResolveAt(testNow, Options{FilePath: badPath}); err == nil {
		t.Fatal("损坏的配置文件必须报错")
	} else if !strings.Contains(err.Error(), "broken.json") {
		t.Fatalf("错误信息应点名配置文件路径：%v", err)
	}

	// 缺失的配置文件按「该层不存在」处理（显式给了路径却不存在 = 用户意图落空，报错更诚实）。
	if _, err := ResolveAt(testNow, Options{FilePath: filepath.Join(dir, "nope.json")}); err == nil {
		t.Fatal("显式指定了不存在的配置文件必须报错")
	}

	// 过期配置文件：拒绝，并点名 valid_until。
	expiredPath := filepath.Join(dir, "expired.json")
	expired := `{"schema":1,"version":2,"endpoints":[` + ep("old.example.com", 3000, []string{pinA}) +
		`],"valid_until":"2026-11-01T00:00:00Z"}`
	if err := os.WriteFile(expiredPath, []byte(expired), 0o600); err != nil {
		t.Fatal(err)
	}
	if _, err := ResolveAt(testNow, Options{FilePath: expiredPath}); err == nil {
		t.Fatal("过期配置文件必须报错")
	} else if !strings.Contains(err.Error(), "valid_until") && !strings.Contains(err.Error(), "过期") {
		t.Fatalf("错误信息应说明过期：%v", err)
	}

	// 用户层非法：报错，不回退配置文件。
	badUser := Endpoint{Host: "bad host", Port: 5000}
	if _, err := ResolveAt(testNow, Options{User: &badUser}); err == nil {
		t.Fatal("非法用户层必须报错")
	}

	// CLI 地址缺端口：报错。
	if _, err := ResolveAt(testNow, Options{CLIAddr: "192.0.2.7"}); err == nil {
		t.Fatal("CLI 地址缺端口必须报错")
	}
}

func TestParseEndpointJSON(t *testing.T) {
	// 用户层在磁盘上就是一个 endpoint 对象（与 endpoints[] 的元素逐字段一致）。
	endpoint, err := ParseEndpointJSON([]byte(`{"host":"signal.aisvr.asia","port":3000,"pins":["` + pinA + `"]}`))
	if err != nil {
		t.Fatalf("合法用户层被拒：%v", err)
	}
	if endpoint.Host != "signal.aisvr.asia" || endpoint.Port != 3000 || len(endpoint.Pins) != 1 {
		t.Fatalf("用户层解析错误：%+v", endpoint)
	}
	// host/port 是用户层必须给全的：地址不完整就无从继承（继承的只允许是 pins）。
	if _, err := ParseEndpointJSON([]byte(`{"host":"signal.aisvr.asia"}`)); err == nil {
		t.Fatal("用户层缺 port 必须报错")
	}
	if _, err := ParseEndpointJSON([]byte(`{"host":"signal.aisvr.asia","port":3000}`)); err != nil {
		t.Fatalf("用户层允许省略 pins（继承配置层）：%v", err)
	}
}
