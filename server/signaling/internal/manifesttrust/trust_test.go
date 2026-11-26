package manifesttrust

import (
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"testing"
	"time"

	"nycdesk/signaling/internal/pinmanifest"
)

const devDocument = `{"schema":1,"version":20261126,"endpoints":[{"host":"127.0.0.1","port":3000,` +
	`"pins":["1111111111111111111111111111111111111111111111111111111111111111"],` +
	`"session_pins":["2222222222222222222222222222222222222222222222222222222222222222"]}],` +
	`"valid_from":"2026-11-26T00:00:00Z","valid_until":"2036-02-26T00:00:00Z",` +
	`"signing_key_id":null,"signature":null}`

// 固定夹具时间：manifest 的时间窗口判定必须与此一致，不能用 time.Now() 漂移。
var testNow = time.Date(2026, 12, 15, 0, 0, 0, 0, time.UTC)

func TestResolveAcceptsSignedManifestFromCandidate(t *testing.T) {
	keys, key := newTestKeySet(t, "nycd-test-1", nil)
	doc := signManifest(t, key, "nycd-test-1", 20261201, "2027-03-01T00:00:00Z", pinA)
	path := writeTemp(t, "endpoint.json", doc)

	result, err := Resolve(testNow, Options{
		ManifestPath: path,
		StorePath:    filepath.Join(filepath.Dir(path), LastGoodFileName),
		Keys:         keys,
	})
	if err != nil {
		t.Fatalf("验签通过的 manifest 必须可用：%v", err)
	}
	if result.Source != SourceCandidate {
		t.Fatalf("来源 = %s，期望 candidate", result.Source)
	}
	if result.KeyID != "nycd-test-1" {
		t.Fatalf("key_id = %q，期望 nycd-test-1（日志要打的就是它）", result.KeyID)
	}
	if result.KeyFingerprint == "" {
		t.Fatal("必须给出公钥指纹（日志前 16 位）")
	}
	if got := result.Config.Endpoints[0].Pins; len(got) != 1 || got[0] != pinA {
		t.Fatalf("pin = %v，期望来自 manifest 的 %s", got, pinA)
	}
	if _, err := os.Stat(filepath.Join(filepath.Dir(path), LastGoodFileName)); err != nil {
		t.Fatalf("候选通过后必须落盘「上次已验证副本」：%v", err)
	}
}

// 反例 1：签名被改。开发信任值即使打开也不许接管——有候选就必须验签通过。
func TestResolveRejectsTamperedSignatureEvenWithDevTrust(t *testing.T) {
	keys, key := newTestKeySet(t, "nycd-test-1", nil)
	doc := signManifest(t, key, "nycd-test-1", 20261201, "2027-03-01T00:00:00Z", pinA)
	tampered := strings.Replace(string(doc), pinA, pinB, 1)
	path := writeTemp(t, "endpoint.json", []byte(tampered))

	assertFailsClosed(t, Options{
		ManifestPath: path,
		StorePath:    filepath.Join(t.TempDir(), LastGoodFileName),
		Keys:         keys,
		DevTrust:     true,
		DevDocument:  []byte(devDocument),
	}, pinmanifest.ErrBadSignature)
}

// 反例 2：manifest 过期。开发信任值同样不许接管。
func TestResolveRejectsExpiredManifest(t *testing.T) {
	keys, key := newTestKeySet(t, "nycd-test-1", nil)
	doc := signManifestAt(t, key, "nycd-test-1", 20261001, "2026-12-01T00:00:00Z", pinA,
		time.Date(2026, 11, 1, 0, 0, 0, 0, time.UTC))
	path := writeTemp(t, "endpoint.json", doc)

	assertFailsClosed(t, Options{
		ManifestPath: path,
		StorePath:    filepath.Join(t.TempDir(), LastGoodFileName),
		Keys:         keys,
		DevTrust:     true,
		DevDocument:  []byte(devDocument),
	}, pinmanifest.ErrWindow)
}

// 反例 3a：key_id 不在内置表里。
func TestResolveRejectsUnknownKeyID(t *testing.T) {
	keys, key := newTestKeySet(t, "nycd-test-1", nil)
	doc := signManifest(t, key, "nycd-not-built-in", 20261201, "2027-03-01T00:00:00Z", pinA)
	path := writeTemp(t, "endpoint.json", doc)

	assertFailsClosed(t, Options{
		ManifestPath: path,
		StorePath:    filepath.Join(t.TempDir(), LastGoodFileName),
		Keys:         keys,
		DevTrust:     true,
		DevDocument:  []byte(devDocument),
	}, pinmanifest.ErrUnknownKey)
}

// 反例 3b：key 已作废（签名本身有效，也要拒）。
func TestResolveRejectsRevokedKey(t *testing.T) {
	keys, key := newTestKeySet(t, "nycd-test-1", map[string]int64{"nycd-test-1": 20261201})
	doc := signManifest(t, key, "nycd-test-1", 20261201, "2027-03-01T00:00:00Z", pinA)
	path := writeTemp(t, "endpoint.json", doc)

	assertFailsClosed(t, Options{
		ManifestPath: path,
		StorePath:    filepath.Join(t.TempDir(), LastGoodFileName),
		Keys:         keys,
		DevTrust:     true,
		DevDocument:  []byte(devDocument),
	}, pinmanifest.ErrKeyRevoked)
}

// 反例 4：manifest 缺失且没有开发模式 → 明确报「没有任何一份通过验签的 manifest」。
func TestResolveWithoutManifestFailsClosed(t *testing.T) {
	keys, _ := newTestKeySet(t, "nycd-test-1", nil)
	_, err := Resolve(testNow, Options{
		ManifestPath: filepath.Join(t.TempDir(), "absent.json"),
		StorePath:    filepath.Join(t.TempDir(), LastGoodFileName),
		Keys:         keys,
		DevDocument:  []byte(devDocument),
	})
	if err == nil {
		t.Fatal("既没有 manifest 也没开 devtrust 时必须失败")
	}
	if !strings.Contains(err.Error(), "没有任何一份通过验签的 manifest") {
		t.Fatalf("错误文案必须点名「无信任配置」，实际 %v", err)
	}
}

// 开发模式：没有任何 manifest 时可用，且结果必须标成 devtrust（调用方据此打警报）。
func TestResolveDevTrustAppliesOnlyWhenNothingExists(t *testing.T) {
	keys, _ := newTestKeySet(t, "nycd-test-1", nil)
	result, err := Resolve(testNow, Options{
		ManifestPath: filepath.Join(t.TempDir(), "absent.json"),
		StorePath:    filepath.Join(t.TempDir(), LastGoodFileName),
		Keys:         keys,
		DevTrust:     true,
		DevDocument:  []byte(devDocument),
	})
	if err != nil {
		t.Fatalf("devtrust 在没有 manifest 时应当可用：%v", err)
	}
	if result.Source != SourceDevTrust || !result.DevTrust() {
		t.Fatalf("来源 = %s，期望 devtrust", result.Source)
	}
	if len(result.Config.Endpoints[0].Pins) != 1 {
		t.Fatal("开发信任值必须带来 pins")
	}
}

// 开发模式的边界：副本文件存在但验不过时**不许**退到开发值。
//
// 这条是「验签失败绝不回退开发值」的具体形态：删掉 manifest 但留着坏副本，
// 客户端必须失败，而不是用开发 pin 连上。
func TestResolveDevTrustRefusedWhenCorruptCopyExists(t *testing.T) {
	keys, _ := newTestKeySet(t, "nycd-test-1", nil)
	dir := t.TempDir()
	storePath := filepath.Join(dir, LastGoodFileName)
	if err := os.WriteFile(storePath, []byte(`{"schema":1,"version":1}`), 0o600); err != nil {
		t.Fatalf("写坏副本失败：%v", err)
	}
	_, err := Resolve(testNow, Options{
		ManifestPath: filepath.Join(dir, "absent.json"),
		StorePath:    storePath,
		Keys:         keys,
		DevTrust:     true,
		DevDocument:  []byte(devDocument),
	})
	if err == nil {
		t.Fatal("副本存在但验不过时必须失败，不能退到开发信任值")
	}
	if !strings.Contains(err.Error(), "没有任何一份通过验签的 manifest") {
		t.Fatalf("错误必须分类为「无可用 manifest」，实际 %v", err)
	}
}

// 候选被拒时用「上次已验证副本」，并把拒绝原因带出来（必须能被打进日志）。
func TestResolveFallsBackToLastGoodCopy(t *testing.T) {
	keys, key := newTestKeySet(t, "nycd-test-1", nil)
	good := signManifest(t, key, "nycd-test-1", 20261201, "2027-03-01T00:00:00Z", pinA)
	dir := t.TempDir()
	storePath := filepath.Join(dir, LastGoodFileName)
	if err := os.WriteFile(storePath, good, 0o600); err != nil {
		t.Fatalf("写副本失败：%v", err)
	}
	tampered := strings.Replace(string(good), pinA, pinB, 1)
	path := writeTemp(t, "endpoint.json", []byte(tampered))

	result, err := Resolve(testNow, Options{ManifestPath: path, StorePath: storePath, Keys: keys})
	if err != nil {
		t.Fatalf("副本可用时不该失败：%v", err)
	}
	if result.Source != SourceLastGood {
		t.Fatalf("来源 = %s，期望 lastgood", result.Source)
	}
	if result.Rejected == nil {
		t.Fatal("必须带出候选被拒的原因，否则「用着旧配置」没人知道")
	}
}

// 回滚保护：候选版本低于已接受的副本 → 拒绝（作废表靠这道闸才闭合）。
func TestResolveRejectsRollbackCandidate(t *testing.T) {
	keys, key := newTestKeySet(t, "nycd-test-1", nil)
	newer := signManifest(t, key, "nycd-test-1", 20270101, "2027-03-01T00:00:00Z", pinA)
	older := signManifest(t, key, "nycd-test-1", 20261201, "2027-03-01T00:00:00Z", pinB)
	dir := t.TempDir()
	storePath := filepath.Join(dir, LastGoodFileName)
	if err := os.WriteFile(storePath, newer, 0o600); err != nil {
		t.Fatalf("写副本失败：%v", err)
	}
	path := writeTemp(t, "endpoint.json", older)

	result, err := Resolve(testNow, Options{ManifestPath: path, StorePath: storePath, Keys: keys})
	if err != nil {
		t.Fatalf("回滚候选应回退到副本而不是整体失败：%v", err)
	}
	if result.Source != SourceLastGood {
		t.Fatalf("来源 = %s，期望 lastgood", result.Source)
	}
	if result.Rejected == nil || !strings.Contains(result.Rejected.Error(), "低于已接受") {
		t.Fatalf("拒绝原因必须是回滚，实际 %v", result.Rejected)
	}
}

// 本构建没有公钥表时不能假装"验签通过"（空表 = 谁也不信）。
func TestResolveWithoutKeyringRefuses(t *testing.T) {
	_, err := Resolve(testNow, Options{DevTrust: true, DevDocument: []byte(devDocument)})
	if err == nil {
		t.Fatal("没有公钥表时必须失败")
	}
}

// assertFailsClosed 断言「明确失败 + 分类正确 + 不回退开发值」。
func assertFailsClosed(t *testing.T, opts Options, want error) {
	t.Helper()
	result, err := Resolve(testNow, opts)
	if err == nil {
		t.Fatalf("必须失败，实际返回来源 %s", result.Source)
	}
	if !strings.Contains(err.Error(), want.Error()) {
		t.Fatalf("错误分类应为 %v，实际 %v", want, err)
	}
	if result.Source == SourceDevTrust {
		t.Fatal("验签失败时绝不能退到开发信任值")
	}
}

// 夹具 pin：与任何现役部署值无关的构造值，只用于证明"manifest 里的值原样到了握手那一层"。
const (
	pinA = "1111111111111111111111111111111111111111111111111111111111111111"
	pinB = "2222222222222222222222222222222222222222222222222222222222222222"
)

func writeTemp(t *testing.T, name string, doc []byte) string {
	t.Helper()
	path := filepath.Join(t.TempDir(), name)
	if err := os.WriteFile(path, doc, 0o600); err != nil {
		t.Fatalf("写 %s 失败：%v", name, err)
	}
	return path
}

// newTestKeySet 现场生成一把 P-256 签名密钥（私钥只在本进程内存，不落盘、不入库）。
func newTestKeySet(t *testing.T, keyID string, revokedFrom map[string]int64) (*pinmanifest.KeySet, *ecdsa.PrivateKey) {
	t.Helper()
	private, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatalf("生成密钥失败：%v", err)
	}
	key, err := pinmanifest.NewKey(keyID, &private.PublicKey)
	if err != nil {
		t.Fatalf("构造内置公钥失败：%v", err)
	}
	keys, err := pinmanifest.NewKeySet([]pinmanifest.Key{key}, revokedFrom)
	if err != nil {
		t.Fatalf("构造公钥表失败：%v", err)
	}
	return keys, private
}

// signManifest 构造一份端点文档并签名（签名字节由 pinmanifest.Sign 算，测试不自造规范化）。
func signManifest(t *testing.T, key *ecdsa.PrivateKey, keyID string, version int64, validUntil string, pin string) []byte {
	return signManifestAt(t, key, keyID, version, validUntil, pin, testNow)
}

// signManifestAt 指定自检时刻：故意造过期 manifest 时，自检要放在它还有效的那一刻，
// 否则夹具本身就被时间窗口挡住，测的就不是「过期判定」了。
func signManifestAt(t *testing.T, key *ecdsa.PrivateKey, keyID string, version int64, validUntil string, pin string, verifyAt time.Time) []byte {
	t.Helper()
	doc := `{"schema":1,"version":` + strconv.FormatInt(version, 10) +
		`,"endpoints":[{"host":"127.0.0.1","port":3000,"pins":["` + pin + `"]}],` +
		`"valid_until":"` + validUntil + `","signing_key_id":"` + keyID + `"}`
	signature, err := pinmanifest.Sign(key, []byte(doc))
	if err != nil {
		t.Fatalf("签名失败：%v", err)
	}
	signed := strings.Replace(doc, `"signing_key_id"`, `"signature":"`+signature+`","signing_key_id"`, 1)
	if _, err := pinmanifest.Verify([]byte(signed), mustKeySet(t, key, keyID), verifyAt); err != nil {
		t.Fatalf("自签的 manifest 必须能验过（夹具与实现不能错在同一个假设上）：%v", err)
	}
	return []byte(signed)
}

func mustKeySet(t *testing.T, key *ecdsa.PrivateKey, keyID string) *pinmanifest.KeySet {
	t.Helper()
	built, err := pinmanifest.NewKey(keyID, &key.PublicKey)
	if err != nil {
		t.Fatalf("构造公钥失败：%v", err)
	}
	set, err := pinmanifest.NewKeySet([]pinmanifest.Key{built}, nil)
	if err != nil {
		t.Fatalf("构造公钥表失败：%v", err)
	}
	return set
}
