package pinmanifest

import (
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"time"

	"nycdesk/signaling/internal/endpointconfig"
)

// Source manifest 是从哪一级拿到的（契约 §8.2）。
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
	// PersistError 副本落盘失败的原因。落盘失败不该让客户端失联（这次仍用候选），
	// 但它意味着下一次启动没有回退源，必须被看到。
	PersistError error
}

// Store 验签读盘层：候选 → 上次已验证副本 → 随包内置，绝不回退到无校验状态（契约 §8）。
type Store struct {
	Keys *KeySet
	// Path 上次已验证副本的路径；空串表示不持久化（只读场景/测试）。
	Path string
	// Bundled 随包内置的 manifest 字节；nil 表示没有这一级。
	Bundled []byte
}

// Load 按契约 §8.2 的顺序取一份可信 manifest。
//
// 三条硬规则（评审以此为准）：不回退到 devcert/内置 dev pin，不回退到「不校验」，
// 不把用户层地址与 manifest 的 pin 混搭。因此这个函数**只有三个出口**：
// 候选、副本、内置，且三者都要过 Verify。
func (s *Store) Load(candidate []byte, now time.Time) (Loaded, error) {
	if s.Keys == nil {
		return Loaded{}, fmt.Errorf("%w: Store 没有内置公钥表", ErrMalformed)
	}

	lastGood, lastGoodErr := s.readLastGood(now)
	floor := int64(0)
	if lastGoodErr == nil {
		floor = lastGood.Config.Version
	}

	rejected := error(nil)
	if len(candidate) > 0 {
		verified, err := Verify(candidate, s.Keys, now)
		switch {
		case err != nil:
			rejected = err
		case verified.Config.Version < floor:
			// 降级重放：签名有效但内容比已接受的更旧。没有这道闸，作废表就形同虚设——
			// 攻击者只要重放一份"作废键签过的旧 manifest"即可（契约 §4）。
			rejected = fmt.Errorf("%w: 候选 version=%d < 已接受 %d", ErrRollback, verified.Config.Version, floor)
		default:
			persistErr := s.writeLastGood(candidate)
			return Loaded{
				Config: verified.Config, Source: SourceCandidate,
				KeyID: verified.KeyID, KeyFingerprint: verified.KeyFingerprint,
				PersistError: persistErr,
			}, nil
		}
	} else {
		rejected = fmt.Errorf("%w: 没有候选 manifest", ErrUnsigned)
	}

	if lastGoodErr == nil {
		return Loaded{
			Config: lastGood.Config, Source: SourceLastGood,
			KeyID: lastGood.KeyID, KeyFingerprint: lastGood.KeyFingerprint,
			Rejected: rejected,
		}, nil
	}

	var bundledErr error = errors.New("没有随包内置的 manifest")
	if len(s.Bundled) > 0 {
		verified, err := Verify(s.Bundled, s.Keys, now)
		if err == nil {
			return Loaded{
				Config: verified.Config, Source: SourceBundled,
				KeyID: verified.KeyID, KeyFingerprint: verified.KeyFingerprint,
				Rejected: rejected,
			}, nil
		}
		bundledErr = fmt.Errorf("随包内置 manifest：%w", err)
	}

	return Loaded{}, fmt.Errorf("%w（候选：%v；副本：%v；内置：%v）",
		ErrNoVerifiedManifest, rejected, lastGoodErr, bundledErr)
}

// readLastGood 读并验签上次的副本。验不过时**不删除**文件：它是事件证据，
// 也可能是「运维改错了公钥表」而不是「副本被篡改」。
func (s *Store) readLastGood(now time.Time) (Verified, error) {
	if s.Path == "" {
		return Verified{}, errors.New("没有配置副本路径")
	}
	doc, err := os.ReadFile(s.Path)
	if err != nil {
		return Verified{}, fmt.Errorf("读副本 %s 失败：%w", s.Path, err)
	}
	verified, err := Verify(doc, s.Keys, now)
	if err != nil {
		return Verified{}, fmt.Errorf("副本 %s 未通过验签：%w", s.Path, err)
	}
	return verified, nil
}

// writeLastGood 原子替换副本：临时文件 + rename。
//
// 半写状态比没有更危险——下一次启动会以「副本损坏」为由拒绝回退，而真相是磁盘写失败。
func (s *Store) writeLastGood(doc []byte) error {
	if s.Path == "" {
		return nil
	}
	dir := filepath.Dir(s.Path)
	if err := os.MkdirAll(dir, 0o700); err != nil {
		return fmt.Errorf("建副本目录 %s 失败：%w", dir, err)
	}
	temp, err := os.CreateTemp(dir, filepath.Base(s.Path)+".tmp-*")
	if err != nil {
		return fmt.Errorf("建临时副本失败：%w", err)
	}
	tempPath := temp.Name()
	cleanup := func(cause error) error {
		return errors.Join(cause, temp.Close(), os.Remove(tempPath))
	}
	if _, err := temp.Write(doc); err != nil {
		return cleanup(fmt.Errorf("写临时副本失败：%w", err))
	}
	if err := temp.Sync(); err != nil {
		return cleanup(fmt.Errorf("刷盘失败：%w", err))
	}
	if err := temp.Close(); err != nil {
		return errors.Join(fmt.Errorf("关闭临时副本失败：%w", err), os.Remove(tempPath))
	}
	if err := os.Chmod(tempPath, 0o600); err != nil {
		return errors.Join(fmt.Errorf("设置副本权限失败：%w", err), os.Remove(tempPath))
	}
	if err := os.Rename(tempPath, s.Path); err != nil {
		return errors.Join(fmt.Errorf("替换副本 %s 失败：%w", s.Path, err), os.Remove(tempPath))
	}
	return nil
}
