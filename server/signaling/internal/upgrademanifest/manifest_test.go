package upgrademanifest

import (
	"bytes"
	"crypto/ecdsa"
	"crypto/sha256"
	"encoding/asn1"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"math/big"
	"strings"
	"testing"
	"time"

	"nycdesk/signaling/internal/pinmanifest"
	"nycdesk/signaling/internal/upgradetest"
)

const testKeyID = "nycd-upgrade-test"

var now = time.Date(2026, 12, 7, 0, 0, 0, 0, time.UTC)

// spec 是一份清单的可变描述。测试通过改字段再签名来构造"内容被改"的场景，
// 而不是拼 JSON 字符串 —— 拼字符串会让"忘了改一个字段"变成静默通过。
type spec struct {
	schema   int
	channel  string
	version  string
	released string
	minFrom  string
	keyID    string
	platform string
	url      string
	sha      string
	size     int64
	notes    string
}

func baseSpec() spec {
	return spec{
		schema: 1, channel: "prod", version: "0.5.0", released: "2026-12-06T12:00:00Z",
		minFrom: "0.4.0", keyID: testKeyID, platform: "linux-amd64",
		url: "https://signal.example.com/upgrade/nycdesk-0.5.0-linux-amd64.tar.gz",
		sha: strings.Repeat("ab", 32), size: 4096, notes: "linux 升级",
	}
}

func (s spec) json() string {
	artifact := map[string]any{"url": s.url, "sha256": s.sha, "size": s.size, "notes": s.notes}
	if s.platform != "" {
		artifact["platform"] = s.platform
	}
	doc := map[string]any{"artifacts": []map[string]any{artifact}}
	for key, value := range map[string]any{
		"schema": s.schema, "channel": s.channel, "version": s.version,
		"released_at": s.released, "min_from_version": s.minFrom, "signing_key_id": s.keyID,
	} {
		// 空值即"这个字段不存在"，缺字段的用例靠它构造。
		if text, ok := value.(string); ok && text == "" {
			continue
		}
		doc[key] = value
	}
	encoded, err := json.Marshal(doc)
	if err != nil {
		panic(err)
	}
	return string(encoded)
}

// signed 只是把共享夹具接上本包的签名函数：调用点保持"内容字符串进、签名字节出"，
// 测试读起来与契约一致，重复的 20 行留在 upgradetest 里只写一次。
func signed(t *testing.T, key *ecdsa.PrivateKey, body string) []byte {
	t.Helper()
	return upgradetest.Signed(t, key, []byte(body), Sign)
}

func options(set *pinmanifest.KeySet) Options {
	return Options{Keys: set, Platform: "linux-amd64", Channel: "prod", Current: Version{Major: 0, Minor: 4, Patch: 0}, Now: now}
}

func TestVersionPrecedence(t *testing.T) {
	// semver 2.0.0 §11 的官方序列，外加本仓库会遇到的边界（正式版 vs 预发布）。
	ordered := []string{
		"0.4.0-nycd159-relayentry", "0.4.0", "0.4.1", "0.5.0-rc.1", "0.5.0-rc.2",
		"0.5.0", "0.10.0", "1.0.0-alpha", "1.0.0-alpha.1", "1.0.0-alpha.beta",
		"1.0.0-beta", "1.0.0-beta.2", "1.0.0-beta.11", "1.0.0-rc.1", "1.0.0",
	}
	for index := 0; index+1 < len(ordered); index++ {
		left, err := ParseVersion(ordered[index])
		if err != nil {
			t.Fatalf("解析 %q 失败：%v", ordered[index], err)
		}
		right, err := ParseVersion(ordered[index+1])
		if err != nil {
			t.Fatalf("解析 %q 失败：%v", ordered[index+1], err)
		}
		if left.Compare(right) >= 0 {
			t.Fatalf("%q 应当小于 %q", ordered[index], ordered[index+1])
		}
		if right.Compare(left) <= 0 {
			t.Fatalf("%q 应当大于 %q", ordered[index+1], ordered[index])
		}
	}
	for _, text := range []string{"0.5", "v0.5.0", "0.5.0 ", "0.05.0", "0.5.0-", "0.5.0-01", "0.5.0-rc_1", ""} {
		if _, err := ParseVersion(text); err == nil {
			t.Fatalf("%q 不应当被接受", text)
		}
	}
	// build metadata 不参与比较（§10）。
	withBuild, err := ParseVersion("0.5.0+ci.7")
	if err != nil {
		t.Fatalf("带 build metadata 的版本应能解析：%v", err)
	}
	plain, _ := ParseVersion("0.5.0")
	if withBuild.Compare(plain) != 0 {
		t.Fatalf("build metadata 不应影响优先级：%v", withBuild)
	}
}

func TestSignVerifyRoundTrip(t *testing.T) {
	key := upgradetest.Key(t)
	doc := signed(t, key, baseSpec().json())
	plan, err := Evaluate(doc, options(upgradetest.KeySet(t, testKeyID, key, 0)))
	if err != nil {
		t.Fatalf("验证应通过：%v", err)
	}
	if !plan.Upgrade || plan.Artifact.SHA256 != strings.Repeat("ab", 32) || plan.Artifact.Size != 4096 {
		t.Fatalf("判定结果不对：%+v", plan)
	}
	if plan.KeyID != testKeyID || len(plan.KeyFingerprint) != 64 {
		t.Fatalf("key 记录不对：%q / %q", plan.KeyID, plan.KeyFingerprint)
	}
}

func TestVerifyRejectsTamperedContent(t *testing.T) {
	key := upgradetest.Key(t)
	body := baseSpec().json()
	doc := signed(t, key, body)
	// 改签名字段之外的一个字节：把 sha256 的首字符换掉。
	tampered := strings.Replace(string(doc), strings.Repeat("ab", 32), strings.Repeat("ac", 32), 1)
	if tampered == string(doc) {
		t.Fatal("篡改没有生效，测试前提不成立")
	}
	_, err := Verify([]byte(tampered), upgradetest.KeySet(t, testKeyID, key, 0))
	if !errors.Is(err, ErrBadSignature) {
		t.Fatalf("内容被改必须报 ErrBadSignature，实际：%v", err)
	}
}

func TestVerifyRejectsSwappedSignature(t *testing.T) {
	key := upgradetest.Key(t)
	other := upgradetest.Key(t)
	// 换掉签名：内容不变、签名由另一把钥匙出（或干脆是垃圾），都必须拒绝。
	doc := signed(t, key, baseSpec().json())
	swapped := signed(t, other, baseSpec().json())
	var parsed map[string]any
	_ = json.Unmarshal(doc, &parsed)
	var otherParsed map[string]any
	_ = json.Unmarshal(swapped, &otherParsed)
	parsed["signature"] = otherParsed["signature"]
	encoded, _ := json.Marshal(parsed)
	if _, err := Verify(encoded, upgradetest.KeySet(t, testKeyID, key, 0)); !errors.Is(err, ErrBadSignature) {
		t.Fatalf("别人的签名必须报 ErrBadSignature，实际：%v", err)
	}
	// 垃圾签名（长度合法但内容随机）同样要拒绝，而不是被当成"短签名"送进 ECDSA。
	parsed["signature"] = strings.Repeat("00", 8)
	encoded, _ = json.Marshal(parsed)
	if _, err := Verify(encoded, upgradetest.KeySet(t, testKeyID, key, 0)); !errors.Is(err, ErrBadSignature) {
		t.Fatalf("垃圾签名必须报 ErrBadSignature，实际：%v", err)
	}
}

func TestVerifyRejectsUnknownKeyAndUnsigned(t *testing.T) {
	key := upgradetest.Key(t)
	doc := signed(t, key, baseSpec().json())
	// 公钥表里没有清单声明的 key_id。
	if _, err := Verify(doc, upgradetest.KeySet(t, "nycd-upgrade-other", upgradetest.Key(t), 0)); !errors.Is(err, ErrUnknownKey) {
		t.Fatalf("未知 key_id 必须报 ErrUnknownKey，实际：%v", err)
	}
	// 没有 signature 字段。
	unsigned := []byte(baseSpec().json())
	if _, err := Verify(unsigned, upgradetest.KeySet(t, testKeyID, key, 0)); !errors.Is(err, ErrUnsigned) {
		t.Fatalf("未签名必须报 ErrUnsigned，实际：%v", err)
	}
	// 空字符串 signature 等同于没给。
	empty := strings.Replace(string(doc), `"signature":"`, `"signature":"00`, 1)
	if _, err := Verify([]byte(empty), upgradetest.KeySet(t, testKeyID, key, 0)); !errors.Is(err, ErrBadSignature) {
		t.Fatalf("空/坏签名必须报 ErrBadSignature，实际：%v", err)
	}
}

func TestVerifyRejectsRevokedKey(t *testing.T) {
	key := upgradetest.Key(t)
	doc := signed(t, key, baseSpec().json())
	// 作废线 0.5.0：本清单版本恰好等于作废线 ⇒ 拒绝（>= 生效）。
	if _, err := Verify(doc, upgradetest.KeySet(t, testKeyID, key, 5000)); !errors.Is(err, ErrKeyRevoked) {
		t.Fatalf("作废线命中必须报 ErrKeyRevoked，实际：%v", err)
	}
	// 作废线 0.5.1：同一份清单仍应通过 —— 证明拒绝来自作废表而不是签名。
	if _, err := Verify(doc, upgradetest.KeySet(t, testKeyID, key, 5001)); err != nil {
		t.Fatalf("作废线高于本版本时应通过，实际：%v", err)
	}
}

// S-14⑥：作废线按 semver 比较，预发布版本（0.5.0-rc1）低于同号正式版（0.5.0），
// 不应被作废线 0.5.0 命中（旧的整数压缩忽略 prerelease，会误判为已作废）。
func TestVerifyRevokedThresholdUsesSemverOrder(t *testing.T) {
	key := upgradetest.Key(t)
	spec := baseSpec()
	spec.version = "0.5.0-rc1"
	prerelease := signed(t, key, spec.json())
	if _, err := Verify(prerelease, upgradetest.KeySet(t, testKeyID, key, 5000)); err != nil {
		t.Fatalf("0.5.0-rc1 低于作废线 0.5.0，不应被拒，实际：%v", err)
	}
	release := signed(t, key, baseSpec().json())
	if _, err := Verify(release, upgradetest.KeySet(t, testKeyID, key, 5000)); !errors.Is(err, ErrKeyRevoked) {
		t.Fatalf("0.5.0 应命中作废线 0.5.0，实际：%v", err)
	}
}

func TestParseRejectsMalformed(t *testing.T) {
	replace := func(field, from, to string) string {
		return strings.Replace(baseSpec().json(), fmt.Sprintf(`"%s":"%s"`, field, from), fmt.Sprintf(`"%s":"%s"`, field, to), 1)
	}
	missing := func(mutate func(*spec)) string {
		doc := baseSpec()
		mutate(&doc)
		return doc.json()
	}
	cases := map[string]string{
		"缺少 version":          missing(func(s *spec) { s.version = "" }),
		"缺少 min_from":         missing(func(s *spec) { s.minFrom = "" }),
		"缺少平台":                missing(func(s *spec) { s.platform = "" }),
		"未知字段":                strings.Replace(baseSpec().json(), `"channel":"prod",`, `"channel":"prod","extra":1,`, 1),
		"schema 不认识":          strings.Replace(baseSpec().json(), `"schema":1`, `"schema":2`, 1),
		"版本不是 semver":         replace("version", "0.5.0", "0.5"),
		"渠道非法":                replace("channel", "prod", "nightly"),
		"时间带小数秒":              replace("released_at", "2026-12-06T12:00:00Z", "2026-12-06T12:00:00.5Z"),
		"min_from 高于 version": replace("min_from_version", "0.4.0", "0.6.0"),
		"平台未知":                replace("platform", "linux-amd64", "windows-amd64"),
		"url 不是 https":        strings.Replace(baseSpec().json(), "https://signal.example.com/upgrade", "http://signal.example.com/upgrade", 1),
		"sha256 长度不对":         replace("sha256", strings.Repeat("ab", 32), strings.Repeat("ab", 31)),
		"sha256 含大写":          replace("sha256", strings.Repeat("ab", 32), strings.ToUpper(strings.Repeat("ab", 32))),
		"size 为 0":            strings.Replace(baseSpec().json(), `"size":4096`, `"size":0`, 1),
	}
	for name, body := range cases {
		if _, err := Parse([]byte(body)); !errors.Is(err, ErrMalformed) {
			t.Fatalf("%s：必须报 ErrMalformed，实际：%v", name, err)
		}
	}
	// 重复平台不能被"最后一个生效"的隐式规则吞掉。
	body := strings.Replace(baseSpec().json(), `"artifacts":[`,
		`"artifacts":[{"platform":"linux-amd64","url":"https://x.example/a","sha256":"`+strings.Repeat("cd", 32)+`","size":1},`, 1)
	if _, err := Parse([]byte(body)); !errors.Is(err, ErrMalformed) {
		t.Fatalf("重复平台必须报 ErrMalformed，实际：%v", err)
	}
}

func TestEvaluatePolicy(t *testing.T) {
	key := upgradetest.Key(t)
	set := upgradetest.KeySet(t, testKeyID, key, 0)
	doc := signed(t, key, baseSpec().json())

	t.Run("平台不匹配", func(t *testing.T) {
		opts := options(set)
		opts.Platform = "android-arm64"
		if _, err := Evaluate(doc, opts); !errors.Is(err, ErrPlatform) {
			t.Fatalf("必须报 ErrPlatform，实际：%v", err)
		}
	})
	t.Run("渠道不匹配", func(t *testing.T) {
		opts := options(set)
		opts.Channel = "beta"
		if _, err := Evaluate(doc, opts); !errors.Is(err, ErrChannel) {
			t.Fatalf("必须报 ErrChannel，实际：%v", err)
		}
		// 不指定渠道（离线检查）时不判渠道。
		opts.Channel = ""
		if _, err := Evaluate(doc, opts); err != nil {
			t.Fatalf("空渠道不应拒绝：%v", err)
		}
	})
	t.Run("版本回退", func(t *testing.T) {
		opts := options(set)
		opts.Current = Version{Major: 0, Minor: 6, Patch: 0}
		if _, err := Evaluate(doc, opts); !errors.Is(err, ErrVersionRegression) {
			t.Fatalf("必须报 ErrVersionRegression，实际：%v", err)
		}
	})
	t.Run("同版本不是错误", func(t *testing.T) {
		opts := options(set)
		opts.Current = Version{Major: 0, Minor: 5, Patch: 0}
		plan, err := Evaluate(doc, opts)
		if err != nil || plan.Upgrade {
			t.Fatalf("同版本应判 up-to-date，实际 plan=%+v err=%v", plan, err)
		}
	})
	t.Run("min_from 边界", func(t *testing.T) {
		opts := options(set)
		opts.Current = Version{Major: 0, Minor: 4, Patch: 0} // 恰好等于 min_from
		if _, err := Evaluate(doc, opts); err != nil {
			t.Fatalf("等于 min_from 应允许升级：%v", err)
		}
		opts.Current = Version{Major: 0, Minor: 3, Patch: 9}
		if _, err := Evaluate(doc, opts); !errors.Is(err, ErrTooOldToUpgrade) {
			t.Fatalf("低于 min_from 必须拒绝，实际：%v", err)
		}
	})
	t.Run("预发布版本按优先级比较", func(t *testing.T) {
		opts := options(set)
		opts.Current = Version{Major: 0, Minor: 5, Patch: 0, Pre: []string{"rc", "1"}}
		if plan, err := Evaluate(doc, opts); err != nil || !plan.Upgrade {
			t.Fatalf("0.5.0-rc.1 应被判为可升到 0.5.0：plan=%+v err=%v", plan, err)
		}
	})
	t.Run("未来时间", func(t *testing.T) {
		future := signed(t, key, strings.Replace(baseSpec().json(), "2026-12-06T12:00:00Z", "2026-12-20T12:00:00Z", 1))
		if _, err := Evaluate(future, options(set)); !errors.Is(err, ErrMalformed) {
			t.Fatalf("未来时间必须拒绝，实际：%v", err)
		}
	})
}

func TestArtifactVerify(t *testing.T) {
	key := upgradetest.Key(t)
	payload := bytes.Repeat([]byte("a"), 4096)
	digest := sha256.Sum256(payload)
	// 清单里的摘要就是这段字节的摘要：夹具与"要校验的对象"必须来自同一份数据，
	// 否则"摘要对上了"只是两个常量互相比（2026-11-26 的教训）。
	docSpec := baseSpec()
	docSpec.sha = hex.EncodeToString(digest[:])
	docSpec.size = int64(len(payload))
	doc := signed(t, key, docSpec.json())
	plan, err := Evaluate(doc, options(upgradetest.KeySet(t, testKeyID, key, 0)))
	if err != nil {
		t.Fatalf("验证应通过：%v", err)
	}
	artifact := plan.Artifact

	// 正常：大小与摘要都对。
	if err := artifact.Verify(int64(len(payload)), hex.EncodeToString(digest[:])); err != nil {
		t.Fatalf("正确产物应通过：%v", err)
	}

	// 篡改 1 字节：摘要变了，必须 bad_sha256。
	tampered := append([]byte(nil), payload...)
	tampered[0] ^= 0xff
	tamperedDigest := sha256.Sum256(tampered)
	if err := artifact.Verify(int64(len(tampered)), hex.EncodeToString(tamperedDigest[:])); !errors.Is(err, ErrBadSHA256) {
		t.Fatalf("篡改字节必须报 ErrBadSHA256，实际：%v", err)
	}

	// 摘要对但少一个字节（下载被截断）：先报大小，不许拿"摘要不同"糊过去。
	if err := artifact.Verify(int64(len(payload))-1, hex.EncodeToString(digest[:])); !errors.Is(err, ErrSizeMismatch) {
		t.Fatalf("截断的下载必须报 ErrSizeMismatch，实际：%v", err)
	}
}

// 签名范围必须能由标准库独立复核：本包不自己实现数学。
func TestSignatureScopeIsStandardECDSA(t *testing.T) {
	key := upgradetest.Key(t)
	doc := signed(t, key, baseSpec().json())
	manifest, err := Parse(doc)
	if err != nil {
		t.Fatalf("解析失败：%v", err)
	}
	digest := sha256.Sum256(manifest.SigningScope())
	scope := manifest.SigningScope()
	if !strings.HasPrefix(string(scope), DomainPrefix) {
		t.Fatalf("签名范围缺少域分隔前缀：%q", scope[:min(len(scope), 32)])
	}
	if strings.Contains(string(scope), `"signature"`) {
		t.Fatalf("签名范围里不应出现 signature 字段：%s", scope)
	}
	r, s := decodeSignature(t, manifest.Signature)
	if !ecdsa.Verify(&key.PublicKey, digest[:], r, s) {
		t.Fatal("标准库独立验签失败")
	}
	// 规范化必须稳定：同一份内容的不同书写方式（字段顺序、空白）得到同一段字节。
	reordered := `{"artifacts":[{"notes":"linux 升级","size":4096,"sha256":"` + strings.Repeat("ab", 32) +
		`","url":"https://signal.example.com/upgrade/nycdesk-0.5.0-linux-amd64.tar.gz","platform":"linux-amd64"}],` +
		`"signing_key_id":"nycd-upgrade-test","min_from_version":"0.4.0","schema":1,"channel":"prod",` +
		`"version":"0.5.0","released_at":"2026-12-06T12:00:00Z"}`
	permuted, err := Parse([]byte(reordered))
	if err != nil {
		t.Fatalf("字段重排后的清单应能解析：%v", err)
	}
	if string(permuted.Canonical()) != string(manifest.Canonical()) {
		t.Fatalf("规范化不稳定：\n a=%s\n b=%s", manifest.Canonical(), permuted.Canonical())
	}
}

// decodeSignature 用标准库把 DER 签名拆成 r/s：独立复核签名范围时，测试不能借用
// 被测包的解码路径，否则"签名范围错了"会和"解码错了"一起变绿。
func decodeSignature(t *testing.T, signatureHex string) (*big.Int, *big.Int) {
	t.Helper()
	raw, err := hex.DecodeString(signatureHex)
	if err != nil {
		t.Fatalf("签名不是 hex：%v", err)
	}
	var parsed struct{ R, S *big.Int }
	if _, err := asn1.Unmarshal(raw, &parsed); err != nil {
		t.Fatalf("签名不是 DER：%v", err)
	}
	return parsed.R, parsed.S
}
