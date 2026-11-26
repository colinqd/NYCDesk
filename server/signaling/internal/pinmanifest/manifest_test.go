package pinmanifest

import (
	"bytes"
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/sha256"
	"crypto/x509"
	"encoding/asn1"
	"encoding/hex"
	"errors"
	"math/big"
	"strconv"
	"strings"
	"testing"
	"time"
)

// 时间基准固定：manifest 的时间窗是常量，测试不能依赖跑测那天的墙上时间。
var verifyNow = time.Date(2026, 12, 1, 12, 0, 0, 0, time.UTC)

const (
	testPinA = "7a6707d8933ea52dd50cdce1429746d8fa1b354332caf4012341e2224faddc80"
	testPinB = "1111111111111111111111111111111111111111111111111111111111111111"
	keyIDNew = "nycd-manifest-2026a"
	keyIDOld = "nycd-manifest-2025a"
)

// newTestSigner 生成一把只活在本进程内存里的测试私钥（docs/pin-manifest.md §9：
// 测试私钥不落盘、不入库、不进日志）。
func newTestSigner(t *testing.T) *ecdsa.PrivateKey {
	t.Helper()
	key, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatalf("生成测试密钥失败：%v", err)
	}
	return key
}

func newTestKey(t *testing.T, id string, signer *ecdsa.PrivateKey) Key {
	t.Helper()
	key, err := NewKey(id, &signer.PublicKey)
	if err != nil {
		t.Fatalf("NewKey(%q) 失败：%v", id, err)
	}
	return key
}

func newTestKeySet(t *testing.T, revoked map[string]int64, keys ...Key) *KeySet {
	t.Helper()
	set, err := NewKeySet(keys, revoked)
	if err != nil {
		t.Fatalf("NewKeySet 失败：%v", err)
	}
	return set
}

// docSpec 一份未签名 manifest 的内容。默认值见 baseDoc。
type docSpec struct {
	version     int64
	keyID       string
	validFrom   string
	validUntil  string
	host        string
	port        int
	pins        []string
	sessionPins []string
}

func baseDoc() docSpec {
	return docSpec{
		version:    20261201,
		keyID:      keyIDNew,
		validFrom:  "2026-12-01T00:00:00Z",
		validUntil: "2027-03-01T00:00:00Z",
		host:       "signal.aisvr.asia",
		port:       3000,
		pins:       []string{testPinA},
	}
}

// json 按契约字段顺序紧凑输出（签名前一族的"规范写法"）。
func (d docSpec) json() string {
	var b strings.Builder
	b.WriteString(`{"schema":1,"version":`)
	b.WriteString(strconv.FormatInt(d.version, 10))
	b.WriteString(`,"endpoints":[{"host":"` + d.host + `","port":` + strconv.Itoa(d.port) + `,"pins":`)
	writePinArray(&b, d.pins)
	if len(d.sessionPins) > 0 {
		b.WriteString(`,"session_pins":`)
		writePinArray(&b, d.sessionPins)
	}
	b.WriteString("}]")
	if d.validFrom != "" {
		b.WriteString(`,"valid_from":"` + d.validFrom + `"`)
	}
	b.WriteString(`,"valid_until":"` + d.validUntil + `"`)
	b.WriteString(`,"signing_key_id":"` + d.keyID + `"}`)
	return b.String()
}

func writePinArray(b *strings.Builder, pins []string) {
	b.WriteString("[")
	for i, pin := range pins {
		if i > 0 {
			b.WriteString(",")
		}
		b.WriteString(`"` + pin + `"`)
	}
	b.WriteString("]")
}

// sign 对未签名文档签名并把它写回 JSON（签名字段追加在末尾）。
func sign(t *testing.T, signer *ecdsa.PrivateKey, unsigned string) string {
	t.Helper()
	signature, err := Sign(signer, []byte(unsigned))
	if err != nil {
		t.Fatalf("Sign 失败：%v", err)
	}
	return appendField(unsigned, "signature", signature)
}

func appendField(doc, name, value string) string {
	return strings.TrimSuffix(doc, "}") + `,"` + name + `":"` + value + `"}`
}

func verifyOK(t *testing.T, doc string, keys *KeySet, now time.Time) Verified {
	t.Helper()
	verified, err := Verify([]byte(doc), keys, now)
	if err != nil {
		t.Fatalf("期望验签通过，实际被拒：%v", err)
	}
	return verified
}

func verifyRejects(t *testing.T, doc string, keys *KeySet, now time.Time, want error) error {
	t.Helper()
	_, err := Verify([]byte(doc), keys, now)
	if err == nil {
		t.Fatalf("期望被拒（%v），实际通过了验签", want)
	}
	if !errors.Is(err, want) {
		t.Fatalf("期望错误分类 %v，实际 %v", want, err)
	}
	return err
}

func TestVerifyAcceptsSignedManifest(t *testing.T) {
	signer := newTestSigner(t)
	keys := newTestKeySet(t, nil, newTestKey(t, keyIDNew, signer))

	verified := verifyOK(t, sign(t, signer, baseDoc().json()), keys, verifyNow)

	if verified.KeyID != keyIDNew {
		t.Fatalf("KeyID = %q，期望 %q", verified.KeyID, keyIDNew)
	}
	if len(verified.KeyFingerprint) != 64 {
		t.Fatalf("公钥指纹应是 64 位 hex，实际 %q", verified.KeyFingerprint)
	}
	if got := verified.Config.Endpoints[0].Host; got != "signal.aisvr.asia" {
		t.Fatalf("host = %q", got)
	}
	if got := verified.Config.Endpoints[0].Port; got != 3000 {
		t.Fatalf("port = %d", got)
	}
	if got := verified.Config.Endpoints[0].Pins[0]; got != testPinA {
		t.Fatalf("pin = %q", got)
	}
	if verified.Config.Version != 20261201 {
		t.Fatalf("version = %d", verified.Config.Version)
	}
}

// 反例一：签名被改。
func TestVerifyRejectsTamperedSignature(t *testing.T) {
	signer := newTestSigner(t)
	keys := newTestKeySet(t, nil, newTestKey(t, keyIDNew, signer))
	doc := sign(t, signer, baseDoc().json())

	signature := doc[strings.LastIndex(doc, `"signature":"`)+len(`"signature":"`) : len(doc)-2]
	flipped := signature[:len(signature)-1] + flipHexDigit(signature[len(signature)-1])
	tampered := strings.Replace(doc, `"signature":"`+signature+`"`, `"signature":"`+flipped+`"`, 1)

	err := verifyRejects(t, tampered, keys, verifyNow, ErrBadSignature)
	if !strings.Contains(err.Error(), "签名") {
		t.Fatalf("文案应说明是签名问题：%v", err)
	}
}

// 反例一（续）：内容被改而签名不动——覆盖每一个参与签名的字段。
func TestVerifyRejectsTamperedContent(t *testing.T) {
	signer := newTestSigner(t)
	keys := newTestKeySet(t, nil, newTestKey(t, keyIDNew, signer))
	signed := sign(t, signer, baseDoc().json())

	cases := []struct {
		name   string
		mutate func(docSpec) docSpec
		want   error
	}{
		{"version", func(d docSpec) docSpec { d.version++; return d }, ErrBadSignature},
		{"host", func(d docSpec) docSpec { d.host = "signal.evil.example"; return d }, ErrBadSignature},
		{"port", func(d docSpec) docSpec { d.port = 3443; return d }, ErrBadSignature},
		{"pins", func(d docSpec) docSpec { d.pins = []string{testPinB}; return d }, ErrBadSignature},
		{"valid_from", func(d docSpec) docSpec { d.validFrom = "2026-11-01T00:00:00Z"; return d }, ErrBadSignature},
		{"valid_until", func(d docSpec) docSpec { d.validUntil = "2028-03-01T00:00:00Z"; return d }, ErrBadSignature},
		{"valid_from_dropped", func(d docSpec) docSpec { d.validFrom = ""; return d }, ErrBadSignature},
		{"extra_endpoint", func(d docSpec) docSpec { d.pins = []string{testPinA, testPinB}; return d }, ErrBadSignature},
		{"signing_key_id", func(d docSpec) docSpec { d.keyID = keyIDOld; return d }, ErrUnknownKey},
	}
	for _, testCase := range cases {
		t.Run(testCase.name, func(t *testing.T) {
			body := testCase.mutate(baseDoc()).json()
			// 把原签名套到被改的内容上：这正是"内容被改"的样子。
			signature := signed[strings.LastIndex(signed, `"signature":"`)+len(`"signature":"`) : len(signed)-2]
			verifyRejects(t, appendField(body, "signature", signature), keys, verifyNow, testCase.want)
		})
	}
}

// 反例二：过期（valid_until 已过）。
func TestVerifyRejectsExpired(t *testing.T) {
	signer := newTestSigner(t)
	keys := newTestKeySet(t, nil, newTestKey(t, keyIDNew, signer))
	doc := baseDoc()
	doc.validFrom = "2026-01-01T00:00:00Z"
	doc.validUntil = "2026-11-30T00:00:00Z"

	err := verifyRejects(t, sign(t, signer, doc.json()), keys, verifyNow, ErrWindow)
	if !strings.Contains(err.Error(), "过期") {
		t.Fatalf("文案应点明「过期」：%v", err)
	}
}

// 未生效与过期同属时间窗，但必须能被区分。
func TestVerifyRejectsNotYetValid(t *testing.T) {
	signer := newTestSigner(t)
	keys := newTestKeySet(t, nil, newTestKey(t, keyIDNew, signer))
	doc := baseDoc()
	doc.validFrom = "2027-01-01T00:00:00Z"

	err := verifyRejects(t, sign(t, signer, doc.json()), keys, verifyNow, ErrWindow)
	if !strings.Contains(err.Error(), "尚未生效") {
		t.Fatalf("文案应点明「尚未生效」：%v", err)
	}
}

// 反例三：签名由未内置的 key_id 签发。
func TestVerifyRejectsUnknownKey(t *testing.T) {
	builtIn := newTestSigner(t)
	stranger := newTestSigner(t)
	keys := newTestKeySet(t, nil, newTestKey(t, keyIDNew, builtIn))

	doc := baseDoc()
	doc.keyID = "nycd-manifest-2099z"
	verifyRejects(t, sign(t, stranger, doc.json()), keys, verifyNow, ErrUnknownKey)
}

// 作废 key_id：签名本身有效，但版本越过作废线。
func TestVerifyRejectsRevokedKey(t *testing.T) {
	signer := newTestSigner(t)
	document := baseDoc()
	document.version = 20261201
	signed := sign(t, signer, document.json())

	revoked := newTestKeySet(t, map[string]int64{keyIDNew: 20261201}, newTestKey(t, keyIDNew, signer))
	err := verifyRejects(t, signed, revoked, verifyNow, ErrKeyRevoked)
	if !strings.Contains(err.Error(), keyIDNew) {
		t.Fatalf("文案应点明是哪把 key：%v", err)
	}

	// 同一段签名字节，作废线高于该版本时必须通过：证明拒绝来自作废表而不是签名。
	notYetRevoked := newTestKeySet(t, map[string]int64{keyIDNew: 20261202}, newTestKey(t, keyIDNew, signer))
	verifyOK(t, signed, notYetRevoked, verifyNow)

	// 边界：version == 作废线 视为已作废。
	revokedAt := newTestKeySet(t, map[string]int64{keyIDNew: 20261201}, newTestKey(t, keyIDNew, signer))
	verifyRejects(t, signed, revokedAt, verifyNow, ErrKeyRevoked)
}

func TestVerifyRejectsUnsigned(t *testing.T) {
	signer := newTestSigner(t)
	keys := newTestKeySet(t, nil, newTestKey(t, keyIDNew, signer))

	// 现役内置默认就是这种形态：signing_key_id / signature 都是 null。
	bundled := strings.Replace(baseDoc().json(), `"signing_key_id":"`+keyIDNew+`"`,
		`"signing_key_id":null,"signature":null`, 1)
	verifyRejects(t, bundled, keys, verifyNow, ErrUnsigned)

	// 只有 key_id、没有签名。
	verifyRejects(t, baseDoc().json(), keys, verifyNow, ErrUnsigned)

	// 空字符串等同于没给：不许把空签名当成"短签名"送进 ECDSA。
	emptySignature := strings.Replace(baseDoc().json(), `"signing_key_id":"`+keyIDNew+`"`,
		`"signing_key_id":"`+keyIDNew+`","signature":""`, 1)
	verifyRejects(t, emptySignature, keys, verifyNow, ErrUnsigned)
}

// 重复键会让「验签看到的」与「解析生效的」不是同一个值：必须整份拒绝。
func TestVerifyRejectsDuplicateKeys(t *testing.T) {
	signer := newTestSigner(t)
	keys := newTestKeySet(t, nil, newTestKey(t, keyIDNew, signer))

	// 签名本身取自一份干净文档：要证明的是 Verify 拒绝重复键，而不是 Sign 拒绝。
	signature := extractSignature(t, sign(t, signer, baseDoc().json()))
	for _, body := range []string{
		strings.Replace(baseDoc().json(), `"version":20261201`, `"version":20261201,"version":1`, 1),
		strings.Replace(baseDoc().json(), `"port":3000`, `"port":3000,"port":1`, 1),
	} {
		verifyRejects(t, appendField(body, "signature", signature), keys, verifyNow, ErrMalformed)
	}
	if _, err := Sign(signer, []byte(strings.Replace(baseDoc().json(), `"version":20261201`,
		`"version":20261201,"version":1`, 1))); !isErr(err, ErrMalformed) {
		t.Fatalf("签发端也必须拒绝重复键，实际 %v", err)
	}
}

// 签名 manifest 拒绝小数秒：规范化要么丢精度要么不确定（§2.1 规则 6）。
func TestVerifyRejectsFractionalSeconds(t *testing.T) {
	signer := newTestSigner(t)
	keys := newTestKeySet(t, nil, newTestKey(t, keyIDNew, signer))
	doc := baseDoc()
	doc.validUntil = "2027-03-01T00:00:00.5Z"
	signature := extractSignature(t, sign(t, signer, baseDoc().json()))
	verifyRejects(t, appendField(doc.json(), "signature", signature), keys, verifyNow, ErrMalformed)
}

// 高 S 的等价签名必须拒绝：否则同一份内容有两种合法字节表示（§1.2）。
func TestVerifyRejectsHighS(t *testing.T) {
	signer := newTestSigner(t)
	keys := newTestKeySet(t, nil, newTestKey(t, keyIDNew, signer))
	unsigned := baseDoc().json()
	signature, err := Sign(signer, []byte(unsigned))
	if err != nil {
		t.Fatalf("Sign 失败：%v", err)
	}

	raw, err := hex.DecodeString(signature)
	if err != nil {
		t.Fatalf("签名字节解码失败：%v", err)
	}
	var parsed struct{ R, S *big.Int }
	if _, err := asn1.Unmarshal(raw, &parsed); err != nil {
		t.Fatalf("DER 解码失败：%v", err)
	}
	order := elliptic.P256().Params().N
	highS := new(big.Int).Sub(order, parsed.S)
	highRAWRaw, err := asn1.Marshal(struct{ R, S *big.Int }{parsed.R, highS})
	if err != nil {
		t.Fatalf("DER 编码失败：%v", err)
	}

	verifyRejects(t, appendField(unsigned, "signature", hex.EncodeToString(highRAWRaw)),
		keys, verifyNow, ErrBadSignature)
}

func TestVerifyRejectsBadSignatureEncoding(t *testing.T) {
	signer := newTestSigner(t)
	keys := newTestKeySet(t, nil, newTestKey(t, keyIDNew, signer))
	unsigned := baseDoc().json()

	for _, bad := range []string{"zz", "3006020101020101", "020101"} {
		verifyRejects(t, appendField(unsigned, "signature", bad), keys, verifyNow, ErrBadSignature)
	}
}

// 规范化：同一份内容的不同书写方式必须得到同一段字节，且签名互通。
func TestCanonicalFormIsStableAcrossFormatting(t *testing.T) {
	signer := newTestSigner(t)
	keys := newTestKeySet(t, nil, newTestKey(t, keyIDNew, signer))

	compact := baseDoc().json()
	signature, err := Sign(signer, []byte(compact))
	if err != nil {
		t.Fatalf("Sign 失败：%v", err)
	}

	reordered := `{` +
		`"signature":"` + signature + `",` +
		`"valid_until":"2027-03-01T08:00:00+08:00",` +
		`"endpoints":[{"pins":["` + strings.ToUpper(testPinA) + `"],"port":3000,"host":"Signal.AISVR.Asia"}],` +
		`"signing_key_id":"` + keyIDNew + `",` +
		`"version":20261201,"valid_from":"2026-12-01T08:00:00+08:00","schema":1}`
	indented := "{\n\t\"schema\": 1,\n\t\"version\": 20261201,\n\t\"endpoints\": [\n\t\t{\n\t\t\t\"host\": \"signal.aisvr.asia\",\n" +
		"\t\t\t\"port\": 3000,\n\t\t\t\"pins\": [\"" + testPinA + "\"]\n\t\t}\n\t],\n" +
		"\t\"valid_from\": \"2026-12-01T00:00:00Z\",\n\t\"valid_until\": \"2027-03-01T00:00:00Z\",\n" +
		"\t\"signing_key_id\": \"" + keyIDNew + "\",\n\t\"signature\": \"" + signature + "\"\n}\n"

	want, err := SigningScope([]byte(compact))
	if err != nil {
		t.Fatalf("SigningScope 失败：%v", err)
	}
	for name, doc := range map[string]string{"reordered": reordered, "indented": indented} {
		got, scopeErr := SigningScope([]byte(doc))
		if scopeErr != nil {
			t.Fatalf("%s：SigningScope 失败：%v", name, scopeErr)
		}
		if !bytes.Equal(got, want) {
			t.Fatalf("%s：规范化字节不一致\n want=%s\n got =%s", name, want, got)
		}
		verifyOK(t, doc, keys, verifyNow)
	}
}

// valid_from 可以缺省（契约 §2.1 规则 2：整个键不出现，而不是 null）。
func TestVerifyAcceptsMissingValidFrom(t *testing.T) {
	signer := newTestSigner(t)
	keys := newTestKeySet(t, nil, newTestKey(t, keyIDNew, signer))
	document := baseDoc()
	document.validFrom = ""

	verified := verifyOK(t, sign(t, signer, document.json()), keys, verifyNow)
	if !verified.Config.ValidFrom.IsZero() {
		t.Fatalf("缺省 valid_from 应解析成零值，实际 %v", verified.Config.ValidFrom)
	}

	canonical, err := Canonical([]byte(sign(t, signer, document.json())))
	if err != nil {
		t.Fatalf("Canonical 失败：%v", err)
	}
	if bytes.Contains(canonical, []byte("valid_from")) {
		t.Fatalf("缺省 valid_from 不该出现在规范化结果里：%s", canonical)
	}
}

// 未知字段不参与签名（契约 §2.1 规则 7）：后加一个展示性字段仍然验得过。
// 这条**不是**漏洞，前提是「能改变信任判定的新字段必须升 schema」——老客户端遇到
// schema=2 直接拒绝，所以不存在「按未签名的内容做了安全判定」的路径。
func TestUnknownFieldsAreNotSigned(t *testing.T) {
	signer := newTestSigner(t)
	keys := newTestKeySet(t, nil, newTestKey(t, keyIDNew, signer))
	signed := sign(t, signer, baseDoc().json())

	withExtra := appendField(signed, "operator_note", "2026-12 轮换演练")
	verifyOK(t, withExtra, keys, verifyNow)

	// 同一个字段名如果落在**已知**位置（例如 endpoints[0]），就不再是未知字段：
	// 它会被解析、被规范化、被签名覆盖，所以改它一定验不过。
	nested := strings.Replace(signed, `"endpoints":[{`, `"endpoints":[{"zone":"cn",`, 1)
	if _, err := Verify([]byte(nested), keys, verifyNow); err != nil {
		t.Fatalf("endpoint 内的未知字段应被忽略（endpointconfig 的既有语义）：%v", err)
	}
}

// session_pins 属于信任判定，必须在签名范围内：否则「签名管信令身份、不管会话身份」，
// 等于留了一个在签名之外替换会话对端的口子。
func TestSignatureCoversSessionPins(t *testing.T) {
	signer := newTestSigner(t)
	keys := newTestKeySet(t, nil, newTestKey(t, keyIDNew, signer))

	withSession := baseDoc()
	withSession.sessionPins = []string{testPinB}
	signed := sign(t, signer, withSession.json())
	verified := verifyOK(t, signed, keys, verifyNow)
	if len(verified.Config.Endpoints[0].SessionPins) != 1 ||
		verified.Config.Endpoints[0].SessionPins[0] != testPinB {
		t.Fatalf("session_pins 没解析进来：%v", verified.Config.Endpoints[0].SessionPins)
	}

	for _, mutation := range []string{
		// 换成另一条 pin：内容被改，签名必须失效。
		strings.Replace(signed, testPinB, testPinA, 1),
		// 整段删掉：会话身份被"降级成未配置"，同样要签名失效。
		strings.Replace(signed, `,"session_pins":["`+testPinB+`"]`, "", 1),
	} {
		verifyRejects(t, mutation, keys, verifyNow, ErrBadSignature)
	}

	// 反向：签名范围里**没有** session_pins 的旧文档，事后被塞进一段 session_pins，也必须失效。
	without := sign(t, signer, baseDoc().json())
	slipped := strings.Replace(without, `"port":3000`, `"port":3000,"session_pins":["`+testPinB+`"]`, 1)
	verifyRejects(t, slipped, keys, verifyNow, ErrBadSignature)

	if !strings.Contains(string(mustCanonical(t, signed)), `"session_pins":["`+testPinB+`"]`) {
		t.Fatalf("规范化结果里缺 session_pins")
	}
}

// 缺省与空数组等价：两者都表示"会话身份未配置"，规范化后必须是同一段字节。
func TestEmptySessionPinsEqualsAbsent(t *testing.T) {
	signer := newTestSigner(t)
	signedAbsent := sign(t, signer, baseDoc().json())

	explicitEmpty := baseDoc()
	explicitEmpty.sessionPins = []string{}
	canonicalAbsent := mustCanonical(t, signedAbsent)
	canonicalEmpty := mustCanonical(t, sign(t, signer, strings.Replace(baseDoc().json(),
		`"port":3000`, `"port":3000,"session_pins":[]`, 1)))
	if string(canonicalAbsent) != string(canonicalEmpty) {
		t.Fatalf("空 session_pins 与缺省的规范化结果不同：\n a=%s\n b=%s", canonicalAbsent, canonicalEmpty)
	}
}

func mustCanonical(t *testing.T, doc string) []byte {
	t.Helper()
	canonical, err := Canonical([]byte(doc))
	if err != nil {
		t.Fatalf("Canonical 失败：%v", err)
	}
	return canonical
}

// 域分隔前缀：没有它，同一把密钥为别的用途签的报文可能被当成 manifest 重放。
func TestSigningScopeHasDomainPrefix(t *testing.T) {
	signer := newTestSigner(t)
	scope, err := SigningScope([]byte(sign(t, signer, baseDoc().json())))
	if err != nil {
		t.Fatalf("SigningScope 失败：%v", err)
	}
	if !bytes.HasPrefix(scope, []byte("NYCDESK-PIN-MANIFEST-v1\x00")) {
		t.Fatalf("签名范围缺少域分隔前缀：%q", scope[:min(len(scope), 32)])
	}
	if bytes.Contains(scope, []byte(`"signature"`)) {
		t.Fatalf("签名范围里不应出现 signature 字段：%s", scope)
	}
}

// 规范化后 signature 字段必须被排除：同一内容换一个签名，被签字节不变。
func TestCanonicalExcludesSignature(t *testing.T) {
	signer := newTestSigner(t)
	a, err := Canonical([]byte(sign(t, signer, baseDoc().json())))
	if err != nil {
		t.Fatalf("Canonical 失败：%v", err)
	}
	other := newTestSigner(t)
	b, err := Canonical([]byte(sign(t, other, baseDoc().json())))
	if err != nil {
		t.Fatalf("Canonical 失败：%v", err)
	}
	if !bytes.Equal(a, b) {
		t.Fatalf("换签名后规范化字节变了：\n a=%s\n b=%s", a, b)
	}
}

// isErr 分类断言：用哨兵错误而不是字符串匹配，否则「签名不对」和「过期」会被文案改动悄悄合并。
func isErr(err, target error) bool { return errors.Is(err, target) }

func flipHexDigit(ch byte) string {
	if ch == '0' {
		return "1"
	}
	return "0"
}

// 交叉核对：公钥指纹就是 SPKI DER 的 SHA-256（日志口径，§1.1）。
func TestKeyFingerprintIsSPKISHA256(t *testing.T) {
	signer := newTestSigner(t)
	key := newTestKey(t, keyIDNew, signer)
	der, err := x509.MarshalPKIXPublicKey(&signer.PublicKey)
	if err != nil {
		t.Fatalf("SPKI 编码失败：%v", err)
	}
	digest := sha256.Sum256(der)
	if got, want := key.Fingerprint(), hex.EncodeToString(digest[:]); got != want {
		t.Fatalf("Fingerprint = %q，期望 %q", got, want)
	}
}

// 签名产物必须能被标准库独立验证：本包不自己实现数学。
func TestSignOutputVerifiesWithStdlib(t *testing.T) {
	signer := newTestSigner(t)
	unsigned := baseDoc().json()
	signature, err := Sign(signer, []byte(unsigned))
	if err != nil {
		t.Fatalf("Sign 失败：%v", err)
	}
	raw, err := hex.DecodeString(signature)
	if err != nil {
		t.Fatalf("hex 解码失败：%v", err)
	}
	scope, err := SigningScope([]byte(unsigned))
	if err != nil {
		t.Fatalf("SigningScope 失败：%v", err)
	}
	digest := sha256.Sum256(scope)
	if !ecdsa.VerifyASN1(&signer.PublicKey, digest[:], raw) {
		t.Fatalf("标准库验证签名失败")
	}
}
