package identity

// 身份存储的单测口径：每一条都对着一个「信任记录不能悄悄变样」的场景。
//
// 刻意不用表驱动塞进一个 TestAll：这里的断言各自代表一条独立的安全语义
// （首次信任 / 一致放行 / 换钥拒绝 / 空库 vs 损坏 / 上限 / 并发 / 显式重置），
// 失败时必须一眼看出坏的是哪一条。

import (
	"bytes"
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"testing"
	"time"
)

var bindAt = time.Date(2026, time.November, 26, 10, 0, 0, 0, time.UTC)

func keyOf(fill byte) []byte {
	return bytes.Repeat([]byte{fill}, 91) // 91 字节 = P-256 SPKI 的真实长度
}

func openTemp(t *testing.T, maxEntries int) (*Store, string) {
	t.Helper()
	path := filepath.Join(t.TempDir(), "device_identities.json")
	store, err := Open(path, maxEntries)
	if err != nil {
		t.Fatalf("Open(%s) 失败：%v", path, err)
	}
	return store, path
}

func mustBind(t *testing.T, store *Store, deviceID string, pubKey []byte, want Outcome) {
	t.Helper()
	got, err := store.CheckAndBind(deviceID, pubKey, bindAt)
	if err != nil {
		t.Fatalf("CheckAndBind(%s) 意外失败：%v", deviceID, err)
	}
	if got != want {
		t.Fatalf("CheckAndBind(%s) = %v，期望 %v", deviceID, got, want)
	}
}

// 1) 首次绑定必须**立刻落盘**，并且重开（＝进程重启）后仍认得这把公钥。
func TestFirstBindPersistsAcrossOpen(t *testing.T) {
	store, path := openTemp(t, 0)
	keyA, keyB := keyOf(0xA1), keyOf(0xB2)

	mustBind(t, store, "dev-a", keyA, OutcomeBound)
	if store.Len() != 1 {
		t.Fatalf("绑定后条目数 = %d，期望 1", store.Len())
	}
	if _, err := os.Stat(path); err != nil {
		t.Fatalf("首次绑定必须落盘：%v", err)
	}

	reopened, err := Open(path, 0)
	if err != nil {
		t.Fatalf("重开失败：%v", err)
	}
	mustBind(t, reopened, "dev-a", keyA, OutcomeMatched) // 一致放行
	mustBind(t, reopened, "dev-a", keyB, OutcomeChanged) // 换钥拒绝
	mustBind(t, reopened, "dev-b", keyB, OutcomeBound)   // 另一台设备是新记录
}

// lookup 返回记录副本（仅测试用；不暴露内部 map）。
func (s *Store) lookup(deviceID string) (Entry, bool) {
	s.mu.Lock()
	defer s.mu.Unlock()
	entry, ok := s.entries[deviceID]
	if !ok {
		return Entry{}, false
	}
	return Entry{PubKey: append([]byte(nil), entry.PubKey...), BoundAt: entry.BoundAt}, true
}

// 2) 判定为「不一致」时**绝不覆盖**：磁盘上的旧公钥必须原样还在。
func TestChangedOutcomeNeverOverwrites(t *testing.T) {
	store, path := openTemp(t, 0)
	keyA, keyB := keyOf(0x11), keyOf(0x22)
	mustBind(t, store, "dev-a", keyA, OutcomeBound)
	mustBind(t, store, "dev-a", keyB, OutcomeChanged)

	reopened, err := Open(path, 0)
	if err != nil {
		t.Fatalf("重开失败：%v", err)
	}
	mustBind(t, reopened, "dev-a", keyA, OutcomeMatched)

	entry, ok := reopened.lookup("dev-a")
	if !ok {
		t.Fatal("dev-a 记录消失了")
	}
	if !bytes.Equal(entry.PubKey, keyA) {
		t.Fatalf("磁盘上的公钥被改写了：%x", entry.PubKey)
	}
}

// 3) 空库与损坏是两件事：文件不存在 = 首次运行；文件存在但读不懂 = 报错，不当空库重建。
func TestCorruptStoreIsAnErrorNotAnEmptyStore(t *testing.T) {
	base := t.TempDir()
	valid := `{"version":1,"entries":{"dev-a":{"pub_key":"q6ur","bound_at":"2026-11-26T10:00:00Z"}}}`

	cases := []struct {
		name    string
		content string
		want    string
	}{
		{"非 JSON", "this is not json", "损坏"},
		{"空文件", "", "损坏"},
		{"截断", valid[:len(valid)-20], "损坏"},
		{"版本不认识", `{"version":9,"entries":{}}`, "版本"},
		{"公钥为空", `{"version":1,"entries":{"dev-a":{"pub_key":"","bound_at":"2026-11-26T10:00:00Z"}}}`, "公钥"},
		{"公钥不是 base64", `{"version":1,"entries":{"dev-a":{"pub_key":"@@@","bound_at":"2026-11-26T10:00:00Z"}}}`, "公钥"},
		{"时间戳非法", `{"version":1,"entries":{"dev-a":{"pub_key":"q6ur","bound_at":"昨天"}}}`, "时间"},
		{"条目超过上限", `{"version":1,"entries":{"a":{"pub_key":"q6ur","bound_at":"2026-11-26T10:00:00Z"},` +
			`"b":{"pub_key":"q6ur","bound_at":"2026-11-26T10:00:00Z"}}}`, "上限"},
		// S-14④：缺 entries 不是空库，尾随垃圾不是合法文件（损坏 ≠ 空库）。
		{"缺 entries", `{"version":1}`, "entries"},
		{"尾随垃圾", `{"version":1,"entries":{}} trailing`, "损坏"},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			path := filepath.Join(base, strings.ReplaceAll(tc.name, "/", "_")+".json")
			if err := os.WriteFile(path, []byte(tc.content), 0o600); err != nil {
				t.Fatalf("写入夹具失败：%v", err)
			}
			maxEntries := 0
			if tc.name == "条目超过上限" {
				maxEntries = 1
			}
			_, err := Open(path, maxEntries)
			if err == nil {
				t.Fatal("损坏的身份存储必须报错，不能当成空库")
			}
			if !strings.Contains(err.Error(), tc.want) {
				t.Fatalf("错误信息应包含 %q，实际 %q", tc.want, err)
			}
		})
	}

	// 对照组：文件不存在才是「空库」。
	store, err := Open(filepath.Join(base, "absent.json"), 0)
	if err != nil {
		t.Fatalf("文件不存在应视为空库，实际 %v", err)
	}
	if store.Len() != 0 {
		t.Fatalf("空库条目数 = %d", store.Len())
	}
	// 对照组：显式空 entries 是合法空库（与「缺 entries」区分开）。
	emptyPath := filepath.Join(base, "empty-entries.json")
	if err := os.WriteFile(emptyPath, []byte(`{"version":1,"entries":{}}`), 0o600); err != nil {
		t.Fatalf("写入空库夹具失败：%v", err)
	}
	empty, err := Open(emptyPath, 0)
	if err != nil {
		t.Fatalf("显式空 entries 应视为合法空库，实际 %v", err)
	}
	if empty.Len() != 0 {
		t.Fatalf("空库条目数 = %d", empty.Len())
	}
}

// 4) 文件大小上界：超过就拒绝加载（不截断、不部分加载）。
func TestOversizedStoreFileIsRejected(t *testing.T) {
	path := filepath.Join(t.TempDir(), "ids.json")
	if err := os.WriteFile(path, bytes.Repeat([]byte{'x'}, maxStoreBytes+1), 0o600); err != nil {
		t.Fatalf("写入夹具失败：%v", err)
	}
	if _, err := Open(path, 0); err == nil {
		t.Fatal("超过字节上限的身份存储必须报错")
	} else if !strings.Contains(err.Error(), "上限") {
		t.Fatalf("错误信息应提到上限，实际 %q", err)
	}
}

// 5) 条目上限：到顶后**拒绝新绑定**并明确报错，已有记录一条不动。
func TestStoreFullRefusesNewBindings(t *testing.T) {
	store, path := openTemp(t, 2)
	keyA, keyB, keyC := keyOf(0x01), keyOf(0x02), keyOf(0x03)
	mustBind(t, store, "dev-a", keyA, OutcomeBound)
	mustBind(t, store, "dev-b", keyB, OutcomeBound)

	_, err := store.CheckAndBind("dev-c", keyC, bindAt)
	if !errors.Is(err, ErrStoreFull) {
		t.Fatalf("超上限应返回 ErrStoreFull，实际 %v", err)
	}

	// 已存在的设备不受影响（拒绝淘汰 = 拒绝把"活跃设备的记录"换成"新设备的记录"）。
	mustBind(t, store, "dev-a", keyA, OutcomeMatched)
	mustBind(t, store, "dev-b", keyB, OutcomeMatched)
	if store.Len() != 2 {
		t.Fatalf("超上限后条目数 = %d，期望 2", store.Len())
	}

	reopened, err := Open(path, 2)
	if err != nil {
		t.Fatalf("重开失败：%v", err)
	}
	if reopened.Len() != 2 {
		t.Fatalf("落盘条目数 = %d，期望 2", reopened.Len())
	}
}

// 6) 并发绑定同一个 device_id：只能有一个赢家，其余一律 OutcomeChanged。
//
// 这条争的是「两个连接同时用不同公钥抢同一个身份」——如果实现先写后判，
// 两边都会以为自己是首次绑定。
func TestConcurrentBindSameDeviceHasOneWinner(t *testing.T) {
	store, path := openTemp(t, 0)
	const racers = 16

	var (
		wg      sync.WaitGroup
		mu      sync.Mutex
		outcome = map[Outcome]int{}
		bound   [][]byte
	)
	start := make(chan struct{})
	for i := 0; i < racers; i++ {
		key := keyOf(byte(i + 1))
		wg.Add(1)
		go func() {
			defer wg.Done()
			<-start
			got, err := store.CheckAndBind("dev-race", key, bindAt)
			mu.Lock()
			defer mu.Unlock()
			if err != nil {
				t.Errorf("并发绑定失败：%v", err)
				return
			}
			outcome[got]++
			if got == OutcomeBound {
				bound = append(bound, key)
			}
		}()
	}
	close(start)
	wg.Wait()

	if outcome[OutcomeBound] != 1 {
		t.Fatalf("首次绑定次数 = %d，期望 1（outcome=%v）", outcome[OutcomeBound], outcome)
	}
	if outcome[OutcomeChanged] != racers-1 {
		t.Fatalf("拒绝次数 = %d，期望 %d（outcome=%v）", outcome[OutcomeChanged], racers-1, outcome)
	}

	// 赢家的公钥才是记录里那把；其余 15 把必须全部被拒。
	reopened, err := Open(path, 0)
	if err != nil {
		t.Fatalf("重开失败：%v", err)
	}
	entry, ok := reopened.lookup("dev-race")
	if !ok || !bytes.Equal(entry.PubKey, bound[0]) {
		t.Fatalf("记录里的公钥不是并发赢家的那把：%x", entry.PubKey)
	}
}

// 7) 并发绑定不同设备：互不干扰，全部落盘（顺带让 -race 覆盖 map 与写文件路径）。
func TestConcurrentBindDistinctDevices(t *testing.T) {
	store, path := openTemp(t, 0)
	const devices = 12

	var wg sync.WaitGroup
	for i := 0; i < devices; i++ {
		wg.Add(1)
		go func(i int) {
			defer wg.Done()
			if _, err := store.CheckAndBind(fmt.Sprintf("dev-%02d", i), keyOf(byte(i+1)), bindAt); err != nil {
				t.Errorf("dev-%02d 绑定失败：%v", i, err)
			}
		}(i)
	}
	wg.Wait()

	reopened, err := Open(path, 0)
	if err != nil {
		t.Fatalf("重开失败：%v", err)
	}
	if reopened.Len() != devices {
		t.Fatalf("落盘条目数 = %d，期望 %d", reopened.Len(), devices)
	}
}

// 8) 显式重置：删除+落盘，之后再绑定就是一次全新的首次信任。没有任何自动触发路径。
func TestRemoveIsExplicitAndRebindIsFresh(t *testing.T) {
	store, path := openTemp(t, 0)
	keyA, keyB := keyOf(0x71), keyOf(0x72)
	mustBind(t, store, "dev-a", keyA, OutcomeBound)

	removed, found, err := store.Remove("dev-a")
	if err != nil {
		t.Fatalf("Remove 失败：%v", err)
	}
	if !found || !bytes.Equal(removed.PubKey, keyA) {
		t.Fatalf("Remove 应返回被删记录与其公钥，实际 found=%v key=%x", found, removed.PubKey)
	}
	if _, found, err := store.Remove("dev-a"); err != nil || found {
		t.Fatalf("重复删除应为幂等 no-op，实际 found=%v err=%v", found, err)
	}

	if store.Len() != 0 {
		t.Fatalf("删除后条目数 = %d", store.Len())
	}
	mustBind(t, store, "dev-a", keyB, OutcomeBound) // 重置之后是新的首次信任

	reopened, err := Open(path, 0)
	if err != nil {
		t.Fatalf("重开失败：%v", err)
	}
	mustBind(t, reopened, "dev-a", keyB, OutcomeMatched)
	if reopened.Len() != 1 {
		t.Fatalf("删除必须落盘：条目数 = %d，期望 1", reopened.Len())
	}
}

// 9) 空公钥 / 空 device_id 不能进库：那不是"身份"，写进去等于给空串建立信任。
func TestEmptyInputsAreRejected(t *testing.T) {
	store, _ := openTemp(t, 0)
	if _, err := store.CheckAndBind("dev-a", nil, bindAt); !errors.Is(err, ErrNoPubKey) {
		t.Fatalf("空公钥应返回 ErrNoPubKey，实际 %v", err)
	}
	if _, err := store.CheckAndBind("", keyOf(0x01), bindAt); err == nil {
		t.Fatal("空 device_id 必须报错")
	}
	if store.Len() != 0 {
		t.Fatalf("被拒的绑定不应留下记录：%d 条", store.Len())
	}
}

// 10) 指纹口径：SHA-256 前 8 字节的十六进制（16 字符），与 CLI 侧一致。
func TestFingerprintIsSha256Prefix(t *testing.T) {
	key := keyOf(0x5A)
	sum := sha256.Sum256(key)
	want := hex.EncodeToString(sum[:8])
	if got := Fingerprint(key); got != want {
		t.Fatalf("Fingerprint = %q，期望 %q", got, want)
	}
	if len(want) != 16 {
		t.Fatalf("指纹长度 = %d，期望 16 个 hex 字符", len(want))
	}
}

// 11) 落盘文件是确定性的：同样的内容重复写，字节完全一样（便于运维比对与审计）。
func TestPersistedFileIsStable(t *testing.T) {
	store, path := openTemp(t, 0)
	mustBind(t, store, "dev-b", keyOf(0x02), OutcomeBound)
	mustBind(t, store, "dev-a", keyOf(0x01), OutcomeBound)
	first, err := os.ReadFile(path)
	if err != nil {
		t.Fatalf("读文件失败：%v", err)
	}

	reopened, err := Open(path, 0)
	if err != nil {
		t.Fatalf("重开失败：%v", err)
	}
	if _, _, err := reopened.Remove("dev-a"); err != nil {
		t.Fatalf("Remove 失败：%v", err)
	}
	if _, err := reopened.CheckAndBind("dev-a", keyOf(0x01), bindAt); err != nil {
		t.Fatalf("重新绑定失败：%v", err)
	}
	second, err := os.ReadFile(path)
	if err != nil {
		t.Fatalf("读文件失败：%v", err)
	}
	if !bytes.Equal(first, second) {
		t.Fatalf("同一份内容的落盘字节不稳定：\n--- 第一次 ---\n%s\n--- 第二次 ---\n%s", first, second)
	}
}
