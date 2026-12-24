// Package identity 是服务端的设备身份信任记录：device_id → 公钥，跨会话、跨进程重启、
// 跨设备离线都成立。
//
// 为什么必须和 registry 分开存：两者的失效理由完全不同。registry 是**易失的在线状态**
// （心跳超时 ≈9s 就删设备），身份是**长期信任**（设备下线一个月回来，信任还在）。
// 把信任挂在在线记录上，等于「设备一离线就忘了它长什么样」，也就是没有 TOFU。
//
// 存储口径对齐 native/common/src/crypto/pin_store.cpp：
//   - 原子写：同目录临时文件 + rename 替换，读者看不到半成品；
//   - 损坏即报错：文件存在但读不懂 ≠ 空库，**绝不**静默重建 —— 重建等于悄悄丢掉全部信任；
//   - 有上界：条目到顶时**拒绝新绑定**并明确报错，不淘汰已有记录
//     （淘汰一条正确记录 = 把「换钥会被拒」悄悄降级成「换钥会被接受」）；
//   - 失败回滚：内存状态与磁盘状态必须始终一致，落盘失败就撤销这次绑定。
//
// 并发边界（写清楚，免得被当成 bug）：进程内一把锁，goroutine 安全；跨进程只保证
// 「不会读到半成品」（rename 的原子性），不保证两个进程互斥 —— 这个服务一个状态目录
// 只跑一个实例（部署如此）。真要支持多实例共享，需要的不是文件锁而是一个真正的事务
// 存储（例如 SQLite），因为两个进程各自缓存的 map 本身就会互相看不见。
package identity

import (
	"bytes"
	"crypto/sha256"
	"encoding/base64"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"time"
)

const (
	// DefaultMaxEntries 身份记录条目上限。
	//
	// 4096 是「全网设备数」量级：一条记录约 150 字节（91 字节公钥 + id + 时间戳），
	// 满库也只有几百 KB。上界的作用不是省内存，而是给「匿名注册无限积累 device_id」
	// 这个增长路径画一条线 —— 到线就明确拒绝，由运维决定清哪条。
	DefaultMaxEntries = 4096

	// storeVersion 文件格式版本。读到别的版本一律报错：降级/升级解释规则是另一件事，
	// 猜着读等于按错误的口径建立信任。
	storeVersion = 1

	// maxStoreBytes 单文件字节上限。超过直接拒绝加载，不截断：截断加载会让"后半段设备"
	// 凭空变成首次信任。
	maxStoreBytes = 8 << 20
)

// ErrStoreFull 条目已达上限，拒绝新绑定。调用方必须把它当成"注册失败"，而不是降级放行。
var ErrStoreFull = errors.New("identity: 身份记录已达上限")

// ErrNoPubKey 公钥为空。空串不是身份，不能进信任库。
var ErrNoPubKey = errors.New("identity: 公钥为空")

// Outcome 是一次判定/绑定的结果。
type Outcome int

const (
	// OutcomeMatched 已注册且公钥一致：放行。
	OutcomeMatched Outcome = iota
	// OutcomeBound 该 device_id 首次出现，本次写入即首次信任。
	OutcomeBound
	// OutcomeChanged 已注册但公钥不同：必须拒绝，绝不覆盖。
	OutcomeChanged
)

func (o Outcome) String() string {
	switch o {
	case OutcomeMatched:
		return "matched"
	case OutcomeBound:
		return "bound"
	case OutcomeChanged:
		return "changed"
	default:
		return fmt.Sprintf("outcome(%d)", int(o))
	}
}

// Entry 一条身份记录。
type Entry struct {
	PubKey  []byte
	BoundAt time.Time
}

// Fingerprint 返回公钥 SHA-256 的前 8 字节的十六进制（16 字符）。
//
// 口径与 CLI 侧（native/win_media/device_identity、signtool 的 lookup_pub_key_sha256）
// 一致：日志里只出现指纹，不出现公钥本体 —— 指纹足够定位一台设备，又不把材料摊在日志里。
func Fingerprint(pubKey []byte) string {
	sum := sha256.Sum256(pubKey)
	return hex.EncodeToString(sum[:8])
}

// filePayload 是落盘格式。键名固定、无时间戳以外的不确定量，因此同样的内容写出同样的字节。
type filePayload struct {
	Version int                  `json:"version"`
	Entries map[string]fileEntry `json:"entries"`
}

type fileEntry struct {
	PubKey  string `json:"pub_key"`
	BoundAt string `json:"bound_at"`
}

// Store 是身份信任库。零值不可用，必须 Open。
type Store struct {
	path       string
	maxEntries int

	mu      sync.Mutex
	entries map[string]Entry
}

// Open 读取（或初始化）身份信任库。
//
// 文件不存在 = 首次运行，返回空库；文件存在但读不懂 = 报错。这条区分是整个包最重要的
// 一条语义：把损坏当空库，会让所有设备在下一次注册时被"重新首次信任"，攻击者只要让
// 文件坏掉就能换掉任何设备的公钥。
func Open(path string, maxEntries int) (*Store, error) {
	if strings.TrimSpace(path) == "" {
		return nil, errors.New("identity: 身份存储路径为空")
	}
	if maxEntries <= 0 {
		maxEntries = DefaultMaxEntries
	}
	store := &Store{path: path, maxEntries: maxEntries, entries: make(map[string]Entry)}
	if err := store.load(); err != nil {
		return nil, err
	}
	return store, nil
}

// Discard 删除存储文件（显式运维动作，供损坏时重建）。
//
// 只有 `signtool identity reset -all` 会走到这里：损坏的文件连"按设备删除"都做不到，
// 而运维明确说了要丢弃全部记录 —— 那是人的判断，不是服务的自动决定。
func Discard(path string) error {
	if strings.TrimSpace(path) == "" {
		return errors.New("identity: 身份存储路径为空")
	}
	if err := os.Remove(path); err != nil && !errors.Is(err, os.ErrNotExist) {
		return fmt.Errorf("identity: 删除身份存储 %s 失败：%w", path, err)
	}
	return nil
}

// Path 返回存储文件路径（日志与 CLI 用）。
func (s *Store) Path() string { return s.path }

// Len 返回当前条目数。
func (s *Store) Len() int {
	s.mu.Lock()
	defer s.mu.Unlock()
	return len(s.entries)
}

// lookup 返回记录副本（测试与 CLI 用；不暴露内部 map）。
func (s *Store) lookup(deviceID string) (Entry, bool) {
	s.mu.Lock()
	defer s.mu.Unlock()
	entry, ok := s.entries[deviceID]
	if !ok {
		return Entry{}, false
	}
	return Entry{PubKey: append([]byte(nil), entry.PubKey...), BoundAt: entry.BoundAt}, true
}

// CheckAndBind 是 TOFU 的唯一判定入口。
//
// 三种结果都返回 (Outcome, nil)，只有**存储自身**出问题才返回 error：
//   - 首次：写入公钥并落盘（OutcomeBound）；
//   - 一致：放行，不动文件（OutcomeMatched）；
//   - 不一致：返回 OutcomeChanged，不动文件 —— 覆盖和"自动重置"都是给攻击者让路。
//
// 落盘失败会把内存里的这次绑定回滚：宁可这次注册失败，也不能出现"内存里信了、磁盘上没有"
// 的分裂状态（重启后那道信任凭空消失，等于悄悄降级）。
func (s *Store) CheckAndBind(deviceID string, pubKey []byte, now time.Time) (Outcome, error) {
	if strings.TrimSpace(deviceID) == "" {
		return OutcomeMatched, errors.New("identity: device_id 为空")
	}
	if len(pubKey) == 0 {
		return OutcomeMatched, ErrNoPubKey
	}

	s.mu.Lock()
	defer s.mu.Unlock()

	if existing, ok := s.entries[deviceID]; ok {
		if bytes.Equal(existing.PubKey, pubKey) {
			return OutcomeMatched, nil
		}
		return OutcomeChanged, nil
	}
	if len(s.entries) >= s.maxEntries {
		return OutcomeBound, fmt.Errorf("%w（上限 %d 条，拒绝 device=%s）：不淘汰已有记录",
			ErrStoreFull, s.maxEntries, deviceID)
	}

	s.entries[deviceID] = Entry{PubKey: append([]byte(nil), pubKey...), BoundAt: now.UTC()}
	if err := s.persistLocked(); err != nil {
		delete(s.entries, deviceID)
		return OutcomeBound, err
	}
	return OutcomeBound, nil
}

// Remove 删除一条身份记录（显式运维动作，没有任何自动调用点）。
func (s *Store) Remove(deviceID string) (Entry, bool, error) {
	s.mu.Lock()
	defer s.mu.Unlock()

	entry, ok := s.entries[deviceID]
	if !ok {
		return Entry{}, false, nil
	}
	delete(s.entries, deviceID)
	if err := s.persistLocked(); err != nil {
		s.entries[deviceID] = entry // 落盘失败就别声称已删除
		return Entry{}, false, err
	}
	return Entry{PubKey: append([]byte(nil), entry.PubKey...), BoundAt: entry.BoundAt}, true, nil
}

// load 读文件。调用方（Open）保证 store 刚构造、无并发。
func (s *Store) load() error {
	info, err := os.Stat(s.path)
	if errors.Is(err, os.ErrNotExist) {
		return nil // 首次运行：唯一的合法"空库"
	}
	if err != nil {
		return fmt.Errorf("identity: 读取身份存储 %s 失败：%w", s.path, err)
	}
	if info.Size() > maxStoreBytes {
		return fmt.Errorf("identity: 身份存储 %s 大小 %d 字节超过上限 %d，拒绝加载（不截断）",
			s.path, info.Size(), maxStoreBytes)
	}

	raw, err := os.ReadFile(s.path)
	if err != nil {
		return fmt.Errorf("identity: 读取身份存储 %s 失败：%w", s.path, err)
	}
	decoder := json.NewDecoder(bytes.NewReader(raw))
	decoder.DisallowUnknownFields()
	var payload filePayload
	if err := decoder.Decode(&payload); err != nil {
		return s.corruptError(err)
	}
	// 合法文件只能有一个 JSON 对象：尾随垃圾说明文件被拼接/改坏，不能当正常库加载（S-14④）。
	var trailing json.RawMessage
	if err := decoder.Decode(&trailing); err != io.EOF {
		if err == nil {
			err = errors.New("JSON 之后还有多余内容")
		}
		return s.corruptError(err)
	}
	// 缺 entries 与「显式空 entries」是两件事：前者是损坏（不是空库），后者才是合法空库（S-14④）。
	if payload.Entries == nil {
		return s.corruptError(errors.New("缺少 entries 字段"))
	}
	if payload.Version != storeVersion {
		return fmt.Errorf("identity: 身份存储 %s 的格式版本 %d 不受支持（本版只认 %d）。"+
			"这是长期信任记录，不会当空库重建；确认丢弃请用 `signtool identity reset -all`",
			s.path, payload.Version, storeVersion)
	}
	if len(payload.Entries) > s.maxEntries {
		return fmt.Errorf("identity: 身份存储 %s 有 %d 条记录，超过上限 %d，拒绝加载（不截断）",
			s.path, len(payload.Entries), s.maxEntries)
	}

	entries := make(map[string]Entry, len(payload.Entries))
	for deviceID, item := range payload.Entries {
		if strings.TrimSpace(deviceID) == "" {
			return fmt.Errorf("identity: 身份存储 %s 含空 device_id 的记录", s.path)
		}
		pubKey, decodeErr := base64.StdEncoding.DecodeString(item.PubKey)
		if decodeErr != nil || len(pubKey) == 0 {
			return s.corruptError(fmt.Errorf("device=%s 的公钥不是有效 base64 或为空", deviceID))
		}
		boundAt, timeErr := time.Parse(time.RFC3339Nano, item.BoundAt)
		if timeErr != nil {
			return s.corruptError(fmt.Errorf("device=%s 的 bound_at %q 不是合法时间戳", deviceID, item.BoundAt))
		}
		entries[deviceID] = Entry{PubKey: pubKey, BoundAt: boundAt}
	}
	s.entries = entries
	return nil
}

// corruptError 统一的"损坏"错误文案：说清这是信任记录、不会被当空库重建、以及人工出口。
func (s *Store) corruptError(cause error) error {
	return fmt.Errorf("identity: 身份存储 %s 损坏（%v）。这是长期信任记录，不会当空库重建；"+
		"确认丢弃全部记录请用 `signtool identity reset -all`", s.path, cause)
}

// persistLocked 原子落盘：同目录临时文件 → fsync → rename。调用方必须持锁。
//
// 为什么整份重写而不是追加：文件只有几十 KB 到几百 KB，整份重写换来「任何时刻磁盘上都是
// 一份完整且自洽的快照」，不需要处理日志回放、部分写入、半条记录这些事。
func (s *Store) persistLocked() error {
	payload := filePayload{Version: storeVersion, Entries: make(map[string]fileEntry, len(s.entries))}
	for deviceID, entry := range s.entries {
		payload.Entries[deviceID] = fileEntry{
			PubKey:  base64.StdEncoding.EncodeToString(entry.PubKey),
			BoundAt: entry.BoundAt.UTC().Format(time.RFC3339Nano),
		}
	}
	raw, err := json.MarshalIndent(payload, "", "  ")
	if err != nil {
		return fmt.Errorf("identity: 序列化身份存储失败：%w", err)
	}
	raw = append(raw, '\n')

	dir := filepath.Dir(s.path)
	if err := os.MkdirAll(dir, 0o700); err != nil {
		return fmt.Errorf("identity: 创建身份存储目录 %s 失败：%w", dir, err)
	}
	tmp, err := os.CreateTemp(dir, ".device_identities-*.tmp")
	if err != nil {
		return fmt.Errorf("identity: 创建临时文件失败：%w", err)
	}
	tmpName := tmp.Name()
	cleanup := func() {
		_ = tmp.Close()
		_ = os.Remove(tmpName)
	}
	if _, err := tmp.Write(raw); err != nil {
		cleanup()
		return fmt.Errorf("identity: 写临时文件失败：%w", err)
	}
	if err := tmp.Sync(); err != nil {
		cleanup()
		return fmt.Errorf("identity: 刷盘失败：%w", err)
	}
	if err := tmp.Close(); err != nil {
		_ = os.Remove(tmpName)
		return fmt.Errorf("identity: 关闭临时文件失败：%w", err)
	}
	// 权限收紧到 0600：公钥不是秘密，但"谁能改这份信任记录"是安全边界。
	if err := os.Chmod(tmpName, 0o600); err != nil {
		_ = os.Remove(tmpName)
		return fmt.Errorf("identity: 设置临时文件权限失败：%w", err)
	}
	if err := os.Rename(tmpName, s.path); err != nil {
		_ = os.Remove(tmpName)
		return fmt.Errorf("identity: 替换身份存储 %s 失败：%w", s.path, err)
	}
	return nil
}

// DefaultPath 返回默认存储路径：<用户配置目录>/nycdesk/signaling/device_identities.json。
//
// 放在配置目录（Windows %APPDATA%、Linux $XDG_CONFIG_HOME/~/.config）而不是缓存目录：
// 缓存会被清理工具删掉，而删掉这份文件的后果是"所有设备都变回首次信任"。
func DefaultPath() (string, error) {
	dir, err := os.UserConfigDir()
	if err != nil {
		return "", fmt.Errorf("identity: 无法确定用户配置目录（请显式 --identity-store）：%w", err)
	}
	return filepath.Join(dir, "nycdesk", "signaling", "device_identities.json"), nil
}
