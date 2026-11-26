package pinmanifest

import (
	"time"

	"nycdesk/signaling/internal/endpointconfig"
)

// Source manifest 是从哪一级拿到的（§8.2）。
type Source string

const (
	// SourceCandidate 本次传入的候选文件，验签通过。
	SourceCandidate Source = "candidate"
	// SourceLastGood 上一次验签通过的本地副本。
	SourceLastGood Source = "lastgood"
	// SourceBundled 随包内置的 manifest（同样要验签）。
	SourceBundled Source = "bundled"
)

// Loaded Store.Load 的结果。
type Loaded struct {
	Config         *endpointconfig.Config
	Source         Source
	KeyID          string
	KeyFingerprint string
	// Rejected 候选被拒的原因；nil 表示候选直接通过。回退成功时调用方必须把它打出来，
	// 否则「客户端用着旧配置」这件事没人知道。
	Rejected error
}

// Store 验签读盘层：候选 → 上次已验证副本 → 随包内置，绝不回退到无校验状态（§8）。
type Store struct {
	Keys *KeySet
	// Path 上次已验证副本的路径；空串表示不持久化（测试/只读场景）。
	Path string
	// Bundled 随包内置的 manifest 字节；nil 表示没有这一级。
	Bundled []byte
}

// Load 按 §8.2 的顺序取一份可信 manifest。
func (s *Store) Load(candidate []byte, now time.Time) (Loaded, error) {
	return Loaded{}, ErrNoVerifiedManifest
}
