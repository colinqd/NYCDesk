package pinmanifest

import (
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"testing"
)

func lastGoodPath(t *testing.T) string {
	t.Helper()
	return filepath.Join(t.TempDir(), "endpoint.last-good.json")
}

// diskStore 一个把副本写到临时目录的 Store。
func diskStore(t *testing.T, keys *KeySet) *Store {
	t.Helper()
	return &Store{Keys: keys, Path: lastGoodPath(t)}
}

func TestStoreUsesCandidateAndPersistsLastGood(t *testing.T) {
	signer := newTestSigner(t)
	store := diskStore(t, newTestKeySet(t, nil, newTestKey(t, keyIDNew, signer)))
	doc := sign(t, signer, baseDoc().json())

	loaded, err := store.Load([]byte(doc), verifyNow)
	if err != nil {
		t.Fatalf("Load 失败：%v", err)
	}
	if loaded.Source != SourceCandidate || loaded.Rejected != nil {
		t.Fatalf("source = %q, rejected = %v", loaded.Source, loaded.Rejected)
	}
	if loaded.Config.Version != 20261201 {
		t.Fatalf("version = %d", loaded.Config.Version)
	}

	stored, err := os.ReadFile(store.Path)
	if err != nil {
		t.Fatalf("副本没有落盘：%v", err)
	}
	if string(stored) != doc {
		t.Fatalf("副本内容与候选不一致：%q", stored)
	}
	if runtime.GOOS != "windows" {
		info, statErr := os.Stat(store.Path)
		if statErr != nil {
			t.Fatalf("stat 失败：%v", statErr)
		}
		if mode := info.Mode().Perm(); mode != 0o600 {
			t.Fatalf("副本权限 = %o，期望 600", mode)
		}
	}
}

// 回退主路径：候选签名被改 → 用上次已验证副本，并把拒绝原因带出来。
func TestStoreFallsBackToLastGood(t *testing.T) {
	signer := newTestSigner(t)
	store := diskStore(t, newTestKeySet(t, nil, newTestKey(t, keyIDNew, signer)))

	document := baseDoc()
	document.version = 20261220
	good := sign(t, signer, document.json())
	if _, err := store.Load([]byte(good), verifyNow); err != nil {
		t.Fatalf("第一次 Load 失败：%v", err)
	}

	document.host = "signal.evil.example"
	tampered := appendField(document.json(), "signature", extractSignature(t, good))

	loaded, err := store.Load([]byte(tampered), verifyNow)
	if err != nil {
		t.Fatalf("回退应成功，实际失败：%v", err)
	}
	if loaded.Source != SourceLastGood {
		t.Fatalf("source = %q，期望 lastgood", loaded.Source)
	}
	if loaded.Config.Endpoints[0].Host != "signal.aisvr.asia" {
		t.Fatalf("回退后 host 应来自上次已验证副本，实际 %q", loaded.Config.Endpoints[0].Host)
	}
	if !isErr(loaded.Rejected, ErrBadSignature) {
		t.Fatalf("Rejected 应说明候选是签名问题，实际 %v", loaded.Rejected)
	}
	if stored, readErr := os.ReadFile(store.Path); readErr != nil || string(stored) != good {
		t.Fatalf("被拒的候选不该覆盖副本：%v / %q", readErr, stored)
	}
}

// 绝不回退到无校验状态：没有副本、候选又坏 → 明确报错。
func TestStoreFailsClosedWithoutLastGood(t *testing.T) {
	signer := newTestSigner(t)
	store := diskStore(t, newTestKeySet(t, nil, newTestKey(t, keyIDNew, signer)))

	document := baseDoc()
	bad := appendField(document.json(), "signature", "3006020101020101")
	if _, err := store.Load([]byte(bad), verifyNow); !isErr(err, ErrNoVerifiedManifest) {
		t.Fatalf("期望 ErrNoVerifiedManifest，实际 %v", err)
	}
	if _, statErr := os.Stat(store.Path); !os.IsNotExist(statErr) {
		t.Fatalf("失败时不该写出副本文件")
	}
}

// 回滚：比已接受版本更低的、签名有效的 manifest 必须被拒（否则作废表形同虚设）。
func TestStoreRejectsRollback(t *testing.T) {
	signer := newTestSigner(t)
	store := diskStore(t, newTestKeySet(t, nil, newTestKey(t, keyIDNew, signer)))

	newer := baseDoc()
	newer.version = 20261220
	newerDoc := sign(t, signer, newer.json())
	if _, err := store.Load([]byte(newerDoc), verifyNow); err != nil {
		t.Fatalf("Load 新版失败：%v", err)
	}

	older := baseDoc()
	older.version = 20261201
	loaded, err := store.Load([]byte(sign(t, signer, older.json())), verifyNow)
	if err != nil {
		t.Fatalf("回退到已接受的版本应成功：%v", err)
	}
	if loaded.Source != SourceLastGood || loaded.Config.Version != 20261220 {
		t.Fatalf("应回退到 20261220，实际 source=%q version=%d", loaded.Source, loaded.Config.Version)
	}
	if !isErr(loaded.Rejected, ErrRollback) {
		t.Fatalf("Rejected 应为 ErrRollback，实际 %v", loaded.Rejected)
	}

	equal := baseDoc()
	equal.version = 20261220
	equal.host = "signal.second.example"
	loaded, err = store.Load([]byte(sign(t, signer, equal.json())), verifyNow)
	if err != nil || loaded.Source != SourceCandidate {
		t.Fatalf("同版本的新内容应被接受（版本下限只挡住更低的），实际 %v / %q", err, loaded.Source)
	}
}

// 作废 key 签的新 manifest：签名有效也只许回退，不许接受。
func TestStoreRejectsRevokedKeyAndFallsBack(t *testing.T) {
	oldSigner := newTestSigner(t)
	newSigner := newTestSigner(t)
	keys := newTestKeySet(t, map[string]int64{keyIDOld: 20261210},
		newTestKey(t, keyIDOld, oldSigner), newTestKey(t, keyIDNew, newSigner))
	store := diskStore(t, keys)

	document := baseDoc()
	document.version = 20261201
	document.keyID = keyIDOld
	if _, err := store.Load([]byte(sign(t, oldSigner, document.json())), verifyNow); err != nil {
		t.Fatalf("作废线之前的旧 manifest 应能验签通过：%v", err)
	}

	revokedDoc := baseDoc()
	revokedDoc.version = 20261215
	revokedDoc.keyID = keyIDOld
	loaded, err := store.Load([]byte(sign(t, oldSigner, revokedDoc.json())), verifyNow)
	if err != nil {
		t.Fatalf("应回退到旧副本：%v", err)
	}
	if loaded.Source != SourceLastGood || loaded.Config.Version != 20261201 {
		t.Fatalf("source=%q version=%d", loaded.Source, loaded.Config.Version)
	}
	if !isErr(loaded.Rejected, ErrKeyRevoked) {
		t.Fatalf("Rejected 应为 ErrKeyRevoked，实际 %v", loaded.Rejected)
	}
}

// 副本本身损坏/验不过 → 当作不可用，但仍然允许候选过关；不删文件（证据）。
func TestStoreIgnoresUnusableLastGood(t *testing.T) {
	signer := newTestSigner(t)
	store := diskStore(t, newTestKeySet(t, nil, newTestKey(t, keyIDNew, signer)))
	if err := os.WriteFile(store.Path, []byte("{}"), 0o600); err != nil {
		t.Fatalf("写入坏副本失败：%v", err)
	}

	loaded, err := store.Load([]byte(sign(t, signer, baseDoc().json())), verifyNow)
	if err != nil || loaded.Source != SourceCandidate {
		t.Fatalf("坏副本不该挡住合法候选：%v / %q", err, loaded.Source)
	}

	// 副本由表外公钥签发：候选坏时它也不能被拿来凑数。
	stranger := newTestSigner(t)
	strangerDoc := baseDoc()
	strangerDoc.keyID = "nycd-manifest-2099z"
	if err := os.WriteFile(store.Path, []byte(sign(t, stranger, strangerDoc.json())), 0o600); err != nil {
		t.Fatalf("写入外部签名副本失败：%v", err)
	}
	bad := appendField(baseDoc().json(), "signature", "3006020101020101")
	if _, err := store.Load([]byte(bad), verifyNow); !isErr(err, ErrNoVerifiedManifest) {
		t.Fatalf("期望 ErrNoVerifiedManifest（不许拿未通过验签的副本凑数），实际 %v", err)
	}
}

// 随包内置层：同样要验签，且只在候选与副本都不可用时才用。
func TestStoreBundledFallback(t *testing.T) {
	signer := newTestSigner(t)
	bundled := baseDoc()
	bundled.version = 20261101
	store := diskStore(t, newTestKeySet(t, nil, newTestKey(t, keyIDNew, signer)))
	store.Bundled = []byte(sign(t, signer, bundled.json()))

	bad := appendField(baseDoc().json(), "signature", "3006020101020101")
	loaded, err := store.Load([]byte(bad), verifyNow)
	if err != nil {
		t.Fatalf("应回退到随包内置：%v", err)
	}
	if loaded.Source != SourceBundled || loaded.Config.Version != 20261101 {
		t.Fatalf("source=%q version=%d", loaded.Source, loaded.Config.Version)
	}

	// 内置也没签名 → 依然不许放行。
	store.Bundled = []byte(strings.TrimSuffix(baseDoc().json(), "}") + `,"signature":null}`)
	if _, err := store.Load([]byte(bad), verifyNow); !isErr(err, ErrNoVerifiedManifest) {
		t.Fatalf("未签名的内置 manifest 不许当回退源，实际 %v", err)
	}
}

// 副本写入必须是原子替换：读者永远看不到半写状态。
func TestStoreWriteIsAtomic(t *testing.T) {
	signer := newTestSigner(t)
	store := diskStore(t, newTestKeySet(t, nil, newTestKey(t, keyIDNew, signer)))

	document := baseDoc()
	document.version = 20261220
	if _, err := store.Load([]byte(sign(t, signer, document.json())), verifyNow); err != nil {
		t.Fatalf("Load 失败：%v", err)
	}

	entries, err := os.ReadDir(filepath.Dir(store.Path))
	if err != nil {
		t.Fatalf("列目录失败：%v", err)
	}
	for _, entry := range entries {
		if entry.Name() != filepath.Base(store.Path) {
			t.Fatalf("目录里残留了临时文件：%s", entry.Name())
		}
	}
}

func extractSignature(t *testing.T, doc string) string {
	t.Helper()
	const marker = `"signature":"`
	index := strings.LastIndex(doc, marker)
	if index < 0 {
		t.Fatalf("文档里没有签名：%q", doc)
	}
	return doc[index+len(marker) : len(doc)-2]
}
