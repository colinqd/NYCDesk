// Package manifesttrust 把「签名 manifest 是端点信任的唯一来源」接进取值路径（W1.5）。
//
// 为什么要在 pinmanifest.Store 之上再加一层：Store 只回答「这份 manifest 可信吗」，
// 而客户端要回答的是「这次到底拿哪份 pin 去握手」。两者之间有三件 Store 不该管的事：
//
//  1. **候选是不是压根没有**（文件不存在）。Store 只看字节，分不清「运维没下发」
//     与「下发了一份空文件」；前者是开发场景，后者是配坏了。
//  2. **开发信任值的边界**。验签失败时**任何**兜底都是在跟一个可能被篡改的信任集对话，
//     所以开发信任值只在「一个 manifest 都没有」时可用——这条规则必须在一个地方写死，
//     而不是散落到三端的调用点。
//  3. **给调用方的可打印口径**：命中的 key_id 与 pin 来源必须能直接写进日志，
//     否则「客户端到底信了谁」只能靠读源码回答。
//
// 本包**不**做密码学：验签全部走 pinmanifest。
package manifesttrust

import (
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"time"

	"nycdesk/signaling/internal/endpointconfig"
	"nycdesk/signaling/internal/pinmanifest"
)

// Source 本次信任值的来源。日志必须打出来：三种来源的处置动作完全不同。
type Source string

const (
	// SourceCandidate 运维下发的 manifest 验签通过。
	SourceCandidate Source = "candidate"
	// SourceLastGood 上一次验签通过的本地副本（候选缺失或被拒）。
	SourceLastGood Source = "lastgood"
	// SourceBundled 随包内置的 manifest（候选与副本都不可用时）。
	SourceBundled Source = "bundled"
	// SourceDevTrust 开发信任值（**未签名的**开发端点文档）。生产构建里不存在这条路径。
	SourceDevTrust Source = "devtrust"
)

// Result 一次成功的信任取值。
type Result struct {
	Config *endpointconfig.Config
	Source Source
	// KeyID 签发这份 manifest 的 key_id；开发信任值为空串。
	KeyID string
	// KeyFingerprint 公钥 SPKI SHA-256 的 hex；**只用于日志**（契约 §1.1），开发信任值为空串。
	KeyFingerprint string
	// Rejected 候选被拒但回退成功的原因；nil 表示候选直接通过。
	// 调用方**必须**把它打出来，否则「客户端用着旧配置」这件事没人知道。
	Rejected error
}

// DevTrust 是否走了开发信任值——为 true 时调用方必须打印醒目告警（devtrust=on）。
func (r Result) DevTrust() bool { return r.Source == SourceDevTrust }

// Options 取值输入。
type Options struct {
	// ManifestPath 运维下发的 manifest 路径；空串表示这一层不存在。
	ManifestPath string
	// StorePath 上次已验证副本路径；空串表示不持久化（只读场景）。
	StorePath string
	// Bundled 随包内置的 manifest 字节；nil 表示本构建没有内置 manifest。
	Bundled []byte
	// Keys 内置验签公钥表。nil 与空表都表示「本构建不信任任何签名 manifest」。
	Keys *pinmanifest.KeySet
	// DevTrust 显式开发模式。只有「一个 manifest 都没有」时才生效，见 Resolve 的规则 2。
	DevTrust bool
	// DevDocument 开发信任值文档（未签名）。只在 DevTrust 为 true 且无 manifest 时使用。
	DevDocument []byte
}

// Resolve 按契约取一份可信的端点配置。
//
// 判定顺序（每一条都有对应的验收反例）：
//
//  1. 候选 manifest 存在 → 必须验签通过，否则**直接失败**（不回退到开发值）。
//     语义与 pinmanifest.Store 一致：候选被拒时先试「上次已验证副本」与「内置 manifest」，
//     那是契约 §8.2 认可的兜底（都是**签过名**的东西），永远不是开发 pin。
//  2. 没有候选、且副本与内置都不存在 → 才允许开发信任值（DevTrust），并如实标 SourceDevTrust。
//  3. 其余情况全部失败，错误里带上三处原因。
func Resolve(now time.Time, opts Options) (Result, error) {
	if opts.Keys == nil {
		return Result{}, fmt.Errorf("%w: 本构建没有内置 manifest 验签公钥（生产构建需随版本填入）",
			pinmanifest.ErrUnknownKey)
	}
	candidate, err := readCandidate(opts.ManifestPath)
	if err != nil {
		return Result{}, err
	}
	store := &pinmanifest.Store{Keys: opts.Keys, Path: opts.StorePath, Bundled: opts.Bundled}
	loaded, loadErr := store.Load(candidate, now)
	if loadErr == nil {
		return Result{
			Config:         loaded.Config,
			Source:         Source(loaded.Source),
			KeyID:          loaded.KeyID,
			KeyFingerprint: loaded.KeyFingerprint,
			Rejected:       loaded.Rejected,
		}, nil
	}

	// 规则 2 的前半：有候选就到此为止。候选被拒说明信任集本身可疑，此时接哪台服务器
	// 都可能是在跟攻击者握手——开发信任值也不能把它洗成"能连"。
	if len(candidate) > 0 {
		return Result{}, loadErr
	}
	if !devTrustAllowed(opts) {
		return Result{}, loadErr
	}

	devConfig, devErr := endpointconfig.Parse(opts.DevDocument)
	if devErr != nil {
		return Result{}, fmt.Errorf("开发信任值解析失败（devtrust=on）：%w", devErr)
	}
	if err := devConfig.CheckWindow(now); err != nil {
		return Result{}, fmt.Errorf("开发信任值不可用（devtrust=on）：%w", err)
	}
	// Rejected 带上"为什么走到了开发信任值"：开发机上一个写错的 --manifest 路径会静默变成
	// "用了开发 pin"，而这正是最容易被忽略的一类事故——调了半天，连的其实不是以为的那台。
	return Result{Config: devConfig, Source: SourceDevTrust, Rejected: loadErr}, nil
}

// devTrustAllowed 开发信任值的准入判定。
//
// 条件写成「一切都**不存在**」而不是「验签失败」是刻意的：
// 副本文件存在但验不过、内置 manifest 存在但验不过，都说明信任集被动过或写坏了，
// 那种情形下退回未签名的开发值等于把一次安全失败洗成"能连"。
func devTrustAllowed(opts Options) bool {
	if !opts.DevTrust || len(opts.DevDocument) == 0 {
		return false
	}
	if len(opts.Bundled) > 0 {
		return false
	}
	if opts.StorePath != "" {
		if _, err := os.Stat(opts.StorePath); err == nil {
			return false
		} else if !errors.Is(err, os.ErrNotExist) {
			// 读不了（权限/IO）同样不算"不存在"：说不清的事不做兜底。
			return false
		}
	}
	return true
}

// readCandidate 读运维下发的 manifest。
//
// 「文件不存在」= 这一层没下发（不是错误，与 docs/endpoint-config.md §5 同口径）；
// 其余读盘错误必须上抛——把权限问题当成"没下发"会让客户端悄悄退回内置值。
func readCandidate(path string) ([]byte, error) {
	if path == "" {
		return nil, nil
	}
	doc, err := os.ReadFile(path)
	if err != nil {
		if errors.Is(err, os.ErrNotExist) {
			return nil, nil
		}
		return nil, fmt.Errorf("读取 manifest %s 失败：%w", path, err)
	}
	return doc, nil
}

// LastGoodPath 与 manifest 同目录的「上次已验证副本」路径（契约 §8.4）。
// manifestPath 为空时返回空串（没有落盘位置，也就没有副本）。
func LastGoodPath(manifestPath string) string {
	if manifestPath == "" {
		return ""
	}
	dir := filepath.Dir(manifestPath)
	if dir == "." || dir == "" {
		return LastGoodFileName
	}
	return filepath.Join(dir, LastGoodFileName)
}

// LastGoodFileName 副本文件名：与 endpoint.json 同目录（契约 §8.4）。
// 桌面端用 %PROGRAMDATA%\nycdesk\，Android 用 filesDir。
const LastGoodFileName = "endpoint.last-good.json"
