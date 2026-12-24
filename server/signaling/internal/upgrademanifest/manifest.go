// Package upgrademanifest 解析并验签「升级清单」（契约见 docs/signaling-upgrade.md）。
//
// 为什么升级清单不复用 pinmanifest：两者被签名的字段完全不同，共用一份规范化逻辑
// 会让一次字段调整同时改到「客户端连哪台服务器」与「服务器装哪个二进制」两条判定。
// 共用的是**数学部分**（internal/ecdsasig）与**公钥表**（pinmanifest.KeySet），
// 各自的域分隔前缀保证同一把密钥为两类文档签的字不能互相顶用。
//
// 一份清单只回答三个问题：这是谁签的（signing_key_id + signature）、这次发布是什么
// （version / channel / released_at）、本机该装哪个文件（artifacts 里匹配平台的
// url + sha256 + size）。**校验只在这里做一次**：调用方拿到的 Plan 已经过签名、
// 版本、平台与最低可升级版本的判定，不存在"先放过、后面再补"的中间态。
package upgrademanifest

import (
	"bytes"
	"crypto/ecdsa"
	"crypto/sha256"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"regexp"
	"strconv"
	"strings"
	"time"

	"nycdesk/signaling/internal/ecdsasig"
	"nycdesk/signaling/internal/jsonwriter"
	"nycdesk/signaling/internal/pinmanifest"
)

// Schema 当前清单格式版本。加字段（哪怕是展示用）必须升它：验签端只认已知字段表。
const Schema = 1

// DomainPrefix 签名范围的域分隔前缀。末尾的 \0 让前缀无歧义：合法的规范化 JSON
// 以 '{' 开头，永远不可能以它开头。
const DomainPrefix = "NYCDESK-UPGRADE-MANIFEST-v1\x00"

// rfc3339Seconds 时间只到秒：小数秒在三端很难写出一致的比较，而 released_at 不需要。
const rfc3339Seconds = "2006-01-02T15:04:05Z"

// 哨兵错误就是调用方（运维脚本、App）要展示给用户的分类。它们与网络故障必须能分开：
// 签名错、版本回退、平台不匹配重试一万次也不会好，网络抖动会。
var (
	ErrMalformed         = errors.New("upgrademanifest: 清单结构非法")
	ErrUnsigned          = errors.New("upgrademanifest: 清单没有签名")
	ErrUnknownKey        = errors.New("upgrademanifest: signing_key_id 不在内置公钥表里")
	ErrKeyRevoked        = errors.New("upgrademanifest: signing_key_id 已作废")
	ErrBadSignature      = errors.New("upgrademanifest: 签名校验失败")
	ErrChannel           = errors.New("upgrademanifest: 清单渠道与请求的渠道不一致")
	ErrPlatform          = errors.New("upgrademanifest: 清单里没有本平台的产物")
	ErrVersionRegression = errors.New("upgrademanifest: 清单版本低于当前安装版本")
	ErrTooOldToUpgrade   = errors.New("upgrademanifest: 当前版本低于 min_from_version")
	ErrSizeMismatch      = errors.New("upgrademanifest: 产物大小与清单不一致")
	ErrBadSHA256         = errors.New("upgrademanifest: 产物 sha256 与清单不一致")
)

// Platforms 清单允许声明的平台。写成白名单而不是"任意字符串"：平台名是
// 「装哪个二进制」的唯一依据，拼错一个字符的后果是装错架构的文件。
var Platforms = map[string]struct{}{
	"linux-amd64":   {},
	"linux-arm64":   {},
	"android-arm64": {},
	"android-armv7": {},
}

var sha256Pattern = regexp.MustCompile(`^[0-9a-f]{64}$`)

// Version 是 semver 2.0.0 的可比较形式（build metadata 在解析时丢弃，不参与比较）。
type Version struct {
	Major, Minor, Patch int
	Pre                 []string
}

// ParseVersion 只接受 MAJOR.MINOR.PATCH[-PRERELEASE][+BUILD]。
//
// 为什么不用宽松解析："1.2"、"v1.2.3"、"1.2.3 " 这类写法一旦被接受，两个端对
// 同一个字符串的比较结果就可能不同 —— 而版本比较决定「装不装」。
func ParseVersion(text string) (Version, error) {
	body := text
	if index := strings.IndexByte(body, '+'); index >= 0 {
		body = body[:index]
	}
	core := body
	pre := ""
	if index := strings.IndexByte(body, '-'); index >= 0 {
		core, pre = body[:index], body[index+1:]
		if pre == "" {
			return Version{}, fmt.Errorf("版本 %q 的预发布段为空", text)
		}
	}
	parts := strings.Split(core, ".")
	if len(parts) != 3 {
		return Version{}, fmt.Errorf("版本 %q 不是 MAJOR.MINOR.PATCH", text)
	}
	numbers := make([]int, 3)
	for i, part := range parts {
		value, err := parseVersionNumber(part)
		if err != nil {
			return Version{}, fmt.Errorf("版本 %q 的第 %d 段：%v", text, i+1, err)
		}
		numbers[i] = value
	}
	version := Version{Major: numbers[0], Minor: numbers[1], Patch: numbers[2]}
	if pre == "" {
		return version, nil
	}
	for _, identifier := range strings.Split(pre, ".") {
		if identifier == "" {
			return Version{}, fmt.Errorf("版本 %q 的预发布段为空", text)
		}
		if isDigits(identifier) {
			// semver 2.0.0 §9：数字段不许有前导零，否则 "01" 与 "1" 谁大没有共识。
			if _, err := parseVersionNumber(identifier); err != nil {
				return Version{}, fmt.Errorf("版本 %q 的预发布段：%v", text, err)
			}
		} else if !isIdentifier(identifier) {
			return Version{}, fmt.Errorf("版本 %q 的预发布段 %q 含非法字符", text, identifier)
		}
		version.Pre = append(version.Pre, identifier)
	}
	return version, nil
}

func parseVersionNumber(text string) (int, error) {
	if !isDigits(text) {
		return 0, fmt.Errorf("%q 不是十进制数字", text)
	}
	if len(text) > 1 && text[0] == '0' {
		return 0, fmt.Errorf("%q 有前导零", text)
	}
	value, err := strconv.Atoi(text)
	if err != nil {
		return 0, fmt.Errorf("%q 溢出", text)
	}
	return value, nil
}

func isDigits(text string) bool {
	if text == "" {
		return false
	}
	for _, ch := range text {
		if ch < '0' || ch > '9' {
			return false
		}
	}
	return true
}

func isIdentifier(text string) bool {
	for _, ch := range text {
		if (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '-' {
			continue
		}
		return false
	}
	return text != ""
}

// Compare 返回 -1 / 0 / 1（semver 2.0.0 §11 的优先级规则）。
func (v Version) Compare(other Version) int {
	for _, pair := range [][2]int{{v.Major, other.Major}, {v.Minor, other.Minor}, {v.Patch, other.Patch}} {
		if pair[0] != pair[1] {
			if pair[0] < pair[1] {
				return -1
			}
			return 1
		}
	}
	// 有预发布段的版本小于同号正式版（1.0.0-rc1 < 1.0.0）。
	switch {
	case len(v.Pre) == 0 && len(other.Pre) == 0:
		return 0
	case len(v.Pre) == 0:
		return 1
	case len(other.Pre) == 0:
		return -1
	}
	for index := 0; index < len(v.Pre) && index < len(other.Pre); index++ {
		left, right := v.Pre[index], other.Pre[index]
		if left == right {
			continue
		}
		leftNumeric, rightNumeric := isDigits(left), isDigits(right)
		switch {
		case leftNumeric && rightNumeric:
			leftValue, _ := strconv.Atoi(left)
			rightValue, _ := strconv.Atoi(right)
			if leftValue < rightValue {
				return -1
			}
			return 1
		case leftNumeric:
			// 数字段优先级低于字母段（§11 规则 4）。
			return -1
		case rightNumeric:
			return 1
		default:
			if left < right {
				return -1
			}
			return 1
		}
	}
	switch {
	case len(v.Pre) < len(other.Pre):
		return -1
	case len(v.Pre) > len(other.Pre):
		return 1
	}
	return 0
}

// Artifact 一份可安装产物。URL 只接受 https：清单本身可以被签名，但它引用的字节
// 若是明文 http，中间人可以在"下载成功"之后换掉内容——sha256 能挡住内容，
// 挡不住"该不该让这次下载发生"这件事（例如把流量引到攻击者机器做指纹）。
type Artifact struct {
	Platform string
	URL      string
	SHA256   string
	Size     int64
	Notes    string
}

// Verify 校验下载到的字节是否就是**清单声明的那个文件**。
//
// size 先于 sha256：截断的下载算出来的摘要必然不同，先报大小才能说清"是被截断了"，
// 而不是让人以为"内容被改了"。两者都是拒绝，但处置不同（重下 vs 别装）。
func (a Artifact) Verify(size int64, sha256Hex string) error {
	if size != a.Size {
		return fmt.Errorf("%w: 收到 %d 字节，清单要求 %d", ErrSizeMismatch, size, a.Size)
	}
	if !strings.EqualFold(sha256Hex, a.SHA256) {
		return fmt.Errorf("%w: 收到 %s，清单要求 %s", ErrBadSHA256, sha256Hex, a.SHA256)
	}
	return nil
}

// Manifest 一份解析并验签通过的清单。
type Manifest struct {
	Schema         int
	Channel        string
	Version        Version
	ReleasedAt     time.Time
	MinFromVersion Version
	SigningKeyID   string
	Artifacts      []Artifact
	Signature      string
}

// Plan 一次判定的结果。Upgrade=false 表示「本机已经是最新」，不是错误。
type Plan struct {
	Manifest *Manifest
	Artifact Artifact
	KeyID    string
	// KeyFingerprint 公钥 SPKI SHA-256 的 hex，只用于日志（匹配靠 key_id）。
	KeyFingerprint string
	Upgrade        bool
}

type wireManifest struct {
	Schema         *int            `json:"schema"`
	Channel        *string         `json:"channel"`
	Version        *string         `json:"version"`
	ReleasedAt     *string         `json:"released_at"`
	MinFromVersion *string         `json:"min_from_version"`
	SigningKeyID   *string         `json:"signing_key_id"`
	Artifacts      *[]wireArtifact `json:"artifacts"`
	Signature      *string         `json:"signature"`
}

type wireArtifact struct {
	Platform *string `json:"platform"`
	URL      *string `json:"url"`
	SHA256   *string `json:"sha256"`
	Size     *int64  `json:"size"`
	Notes    *string `json:"notes"`
}

func required[T any](value *T, field string) (T, error) {
	var zero T
	if value == nil {
		return zero, fmt.Errorf("%w: 缺少必填字段 %s", ErrMalformed, field)
	}
	return *value, nil
}

// Parse 只做结构校验，不验签。签名范围由 Canonical 生成 —— 与 Verify 走同一个函数，
// 否则「签发时签的字节」与「验签时算的字节」会各自漂移。
//
// 未知字段一律拒绝（json.Decoder.DisallowUnknownFields）：清单会被签名，未知字段
// 要么是未来版本的合法字段（那就把 schema 升上去），要么是攻击者塞进来的东西。
// 重复键不单独拒绝：本包从**唯一一次解析出的结构**生成规范化字节，验签通过才使用，
// 「验签看到的」与「生效的」是同一次解析，不存在两份内容。
func Parse(doc []byte) (*Manifest, error) {
	decoder := json.NewDecoder(bytes.NewReader(doc))
	decoder.DisallowUnknownFields()
	var wire wireManifest
	if err := decoder.Decode(&wire); err != nil {
		return nil, fmt.Errorf("%w: %v", ErrMalformed, err)
	}
	if err := decoder.Decode(new(struct{})); err == nil {
		return nil, fmt.Errorf("%w: 清单之后还有多余内容", ErrMalformed)
	} else if !errors.Is(err, io.EOF) {
		// io.EOF 之外说明第二个 JSON 值坏掉；按结构非法处理更安全。
		return nil, fmt.Errorf("%w: %v", ErrMalformed, err)
	}

	schema, err := required(wire.Schema, "schema")
	if err != nil {
		return nil, err
	}
	if schema != Schema {
		return nil, fmt.Errorf("%w: schema=%d，本版本只认 %d", ErrMalformed, schema, Schema)
	}
	channel, err := required(wire.Channel, "channel")
	if err != nil {
		return nil, err
	}
	if channel != "prod" && channel != "beta" {
		return nil, fmt.Errorf("%w: channel=%q（只允许 prod|beta）", ErrMalformed, channel)
	}
	versionText, err := required(wire.Version, "version")
	if err != nil {
		return nil, err
	}
	version, err := ParseVersion(versionText)
	if err != nil {
		return nil, fmt.Errorf("%w: version：%v", ErrMalformed, err)
	}
	releasedText, err := required(wire.ReleasedAt, "released_at")
	if err != nil {
		return nil, err
	}
	releasedAt, err := time.Parse(rfc3339Seconds, releasedText)
	if err != nil {
		return nil, fmt.Errorf("%w: released_at 必须是 UTC 秒精度（如 2026-12-07T00:00:00Z）：%v", ErrMalformed, err)
	}
	// time.Parse 会**悄悄接受**布局里没有的小数秒与偏移；规范化只到秒，所以这里要求
	// 回写后的字节与输入完全一致 —— 否则"验签看到的秒"和"记录里的秒"可以不是同一个值。
	if releasedAt.Format(rfc3339Seconds) != releasedText {
		return nil, fmt.Errorf("%w: released_at=%q 不是规范的 UTC 秒精度写法", ErrMalformed, releasedText)
	}
	minFromText, err := required(wire.MinFromVersion, "min_from_version")
	if err != nil {
		return nil, err
	}
	minFrom, err := ParseVersion(minFromText)
	if err != nil {
		return nil, fmt.Errorf("%w: min_from_version：%v", ErrMalformed, err)
	}
	if minFrom.Compare(version) > 0 {
		// 一条「从这里升不上去」的清单只能靠重装解决，那它就不该被自动下发。
		return nil, fmt.Errorf("%w: min_from_version %s 高于 version %s", ErrMalformed, minFromText, versionText)
	}
	keyID, err := required(wire.SigningKeyID, "signing_key_id")
	if err != nil {
		return nil, err
	}
	rawArtifacts, err := required(wire.Artifacts, "artifacts")
	if err != nil {
		return nil, err
	}
	if len(rawArtifacts) == 0 {
		return nil, fmt.Errorf("%w: artifacts 为空", ErrMalformed)
	}
	artifacts := make([]Artifact, 0, len(rawArtifacts))
	seen := map[string]struct{}{}
	for index, raw := range rawArtifacts {
		platform, err := required(raw.Platform, fmt.Sprintf("artifacts[%d].platform", index))
		if err != nil {
			return nil, err
		}
		if _, known := Platforms[platform]; !known {
			return nil, fmt.Errorf("%w: artifacts[%d].platform=%q 不在已知平台表里", ErrMalformed, index, platform)
		}
		if _, duplicate := seen[platform]; duplicate {
			// 同一平台两份产物时，"装哪个"取决于遍历顺序 —— 这种隐式规则不能签进清单。
			return nil, fmt.Errorf("%w: artifacts 里重复声明了平台 %s", ErrMalformed, platform)
		}
		seen[platform] = struct{}{}
		url, err := required(raw.URL, fmt.Sprintf("artifacts[%d].url", index))
		if err != nil {
			return nil, err
		}
		if !strings.HasPrefix(url, "https://") {
			return nil, fmt.Errorf("%w: artifacts[%d].url 必须是 https", ErrMalformed, index)
		}
		digest, err := required(raw.SHA256, fmt.Sprintf("artifacts[%d].sha256", index))
		if err != nil {
			return nil, err
		}
		if !sha256Pattern.MatchString(digest) {
			return nil, fmt.Errorf("%w: artifacts[%d].sha256 必须是 64 位小写 hex", ErrMalformed, index)
		}
		size, err := required(raw.Size, fmt.Sprintf("artifacts[%d].size", index))
		if err != nil {
			return nil, err
		}
		if size <= 0 {
			return nil, fmt.Errorf("%w: artifacts[%d].size 必须为正（防止把空文件当成产物）", ErrMalformed, index)
		}
		notes := ""
		if raw.Notes != nil {
			notes = *raw.Notes
		}
		artifacts = append(artifacts, Artifact{
			Platform: platform, URL: url, SHA256: digest, Size: size, Notes: notes,
		})
	}
	signature := ""
	if wire.Signature != nil {
		signature = *wire.Signature
	}
	return &Manifest{
		Schema: Schema, Channel: channel, Version: version, ReleasedAt: releasedAt,
		MinFromVersion: minFrom, SigningKeyID: keyID, Artifacts: artifacts, Signature: signature,
	}, nil
}

// Canonical 规范化后的 JSON（不含域分隔前缀）。字段顺序是**字面量**而不是排序代码：
// 契约把顺序写死成一张表，三端照表写就不会因为"各自的排序实现差一个规则"而验签失败。
func (m *Manifest) Canonical() []byte {
	var out strings.Builder
	out.WriteString(`{"artifacts":[`)
	for index, artifact := range m.Artifacts {
		if index > 0 {
			out.WriteByte(',')
		}
		out.WriteString(`{"platform":`)
		jsonwriter.String(&out, artifact.Platform)
		out.WriteString(`,"sha256":`)
		jsonwriter.String(&out, artifact.SHA256)
		out.WriteString(`,"size":`)
		out.WriteString(strconv.FormatInt(artifact.Size, 10))
		out.WriteString(`,"url":`)
		jsonwriter.String(&out, artifact.URL)
		if artifact.Notes != "" {
			out.WriteString(`,"notes":`)
			jsonwriter.String(&out, artifact.Notes)
		}
		out.WriteByte('}')
	}
	out.WriteString(`],"channel":`)
	jsonwriter.String(&out, m.Channel)
	out.WriteString(`,"min_from_version":`)
	jsonwriter.String(&out, m.MinFromVersion.String())
	out.WriteString(`,"released_at":`)
	jsonwriter.String(&out, m.ReleasedAt.UTC().Format(rfc3339Seconds))
	out.WriteString(`,"schema":`)
	out.WriteString(strconv.Itoa(m.Schema))
	out.WriteString(`,"signing_key_id":`)
	jsonwriter.String(&out, m.SigningKeyID)
	out.WriteString(`,"version":`)
	jsonwriter.String(&out, m.Version.String())
	out.WriteByte('}')
	return []byte(out.String())
}

// String 还原成可下发的写法（与规范化不同：带缩进与 signature，给人看不给签）。
func (v Version) String() string {
	text := fmt.Sprintf("%d.%d.%d", v.Major, v.Minor, v.Patch)
	if len(v.Pre) > 0 {
		text += "-" + strings.Join(v.Pre, ".")
	}
	return text
}

// SigningScope 真正被签名的字节：域前缀 + 规范化 JSON。
func (m *Manifest) SigningScope() []byte {
	canonical := m.Canonical()
	scope := make([]byte, 0, len(DomainPrefix)+len(canonical))
	scope = append(scope, DomainPrefix...)
	return append(scope, canonical...)
}

// Sign 用 P-256 私钥签发一份清单，返回写回 signature 字段的 hex。
func Sign(key *ecdsa.PrivateKey, doc []byte) (string, error) {
	manifest, err := Parse(doc)
	if err != nil {
		return "", err
	}
	if key == nil {
		return "", fmt.Errorf("%w: 没有私钥", ErrUnsigned)
	}
	digest := sha256.Sum256(manifest.SigningScope())
	return ecdsasig.Sign(key, digest[:])
}

// Verified 一次成功验签的结果（签名维度，不含版本/平台判定）。
type Verified struct {
	Manifest       *Manifest
	KeyID          string
	KeyFingerprint string
}

// Verify 只做签名校验：结构 → 签名 → 密钥状态。版本与平台是**策略**，由 Evaluate 判。
//
// 顺序与 pinmanifest 一致：先验签再看内容，否则"攻击者塞的垃圾"与"运维下发的正品"
// 在日志里长得一样；先看内容再验签，还会让攻击者用签名里的字段影响日志。
func Verify(doc []byte, keys *pinmanifest.KeySet) (Verified, error) {
	manifest, err := Parse(doc)
	if err != nil {
		return Verified{}, err
	}
	if manifest.SigningKeyID == "" || manifest.Signature == "" {
		return Verified{}, fmt.Errorf("%w: signing_key_id 与 signature 都必须非空", ErrUnsigned)
	}
	if keys == nil {
		return Verified{}, fmt.Errorf("%w: 没有内置公钥表", ErrUnknownKey)
	}
	key, ok := keys.Lookup(manifest.SigningKeyID)
	if !ok {
		return Verified{}, fmt.Errorf("%w: %q", ErrUnknownKey, manifest.SigningKeyID)
	}
	// 作废线按**清单版本**判定：与 pinmanifest 里"按内容版本"同一个口径。
	// 阈值是 pinmanifest.KeySet 的 int64（major*1e6 + minor*1e3 + patch），这里还原成
	// Version 再用 Version.Compare：预发布版本（0.5.0-rc1）低于同号正式版（0.5.0），
	// 旧的整数压缩会把它误判成 >= 作废线（S-14⑥）。
	if revokedFrom, revoked := keys.RevokedFrom(key.ID); revoked && manifest.Version.Compare(revokedVersion(revokedFrom)) >= 0 {
		return Verified{}, fmt.Errorf("%w: %s 自版本 %s 起作废，本清单 version=%s",
			ErrKeyRevoked, key.ID, revokedVersion(revokedFrom).String(), manifest.Version.String())
	}
	digest := sha256.Sum256(manifest.SigningScope())
	if err := ecdsasig.Verify(key.Public, digest[:], manifest.Signature); err != nil {
		return Verified{}, fmt.Errorf("%w: %v", ErrBadSignature, err)
	}
	return Verified{Manifest: manifest, KeyID: key.ID, KeyFingerprint: key.Fingerprint()}, nil
}

// revokedVersion 把作废线整数（major*1e6 + minor*1e3 + patch）还原成 Version。
// 只用于与 Version.Compare 配合；minor/patch 超过 999 时编码本身会碰撞（当前版本号远小于此）。
func revokedVersion(key int64) Version {
	return Version{
		Major: int(key / 1_000_000),
		Minor: int((key / 1_000) % 1_000),
		Patch: int(key % 1_000),
	}
}

// Options 一次判定的输入。
type Options struct {
	Keys     *pinmanifest.KeySet
	Platform string
	Channel  string
	Current  Version
	Now      time.Time
}

// Evaluate 是调用方唯一该用的入口：验签 + 渠道 + 平台 + 版本回退 + 最低可升级版本。
//
// 当前版本等于清单版本时返回 Upgrade=false（幂等：定时检查不该每次都报"有更新"）；
// 低于当前版本是**拒绝**而不是"不升级"——清单回退本身就是需要人看一眼的事件
// （发布机拿错了清单、CDN 缓存了旧的、或者有人在试探降级）。
func Evaluate(doc []byte, opts Options) (Plan, error) {
	verified, err := Verify(doc, opts.Keys)
	if err != nil {
		return Plan{}, err
	}
	manifest := verified.Manifest
	if opts.Channel != "" && manifest.Channel != opts.Channel {
		return Plan{}, fmt.Errorf("%w: 清单 channel=%s，请求的是 %s", ErrChannel, manifest.Channel, opts.Channel)
	}
	now := opts.Now
	if now.IsZero() {
		now = time.Now()
	}
	if manifest.ReleasedAt.After(now.Add(24 * time.Hour)) {
		// 发布机时钟跑飞了会签出"未来"的清单；接受它等于接受一份无法解释的版本线。
		return Plan{}, fmt.Errorf("%w: released_at=%s 在未来（当前 %s）", ErrMalformed,
			manifest.ReleasedAt.Format(rfc3339Seconds), now.UTC().Format(rfc3339Seconds))
	}
	plan := Plan{Manifest: manifest, KeyID: verified.KeyID, KeyFingerprint: verified.KeyFingerprint}
	for _, artifact := range manifest.Artifacts {
		if artifact.Platform == opts.Platform {
			plan.Artifact = artifact
			break
		}
	}
	if plan.Artifact.Platform == "" {
		return Plan{}, fmt.Errorf("%w: %s（清单 %s 里只有 %s）", ErrPlatform, opts.Platform,
			manifest.Version.String(), platformList(manifest.Artifacts))
	}
	switch current := opts.Current.Compare(manifest.Version); {
	case current < 0:
		plan.Upgrade = true
	case current == 0:
		plan.Upgrade = false
	default:
		return Plan{}, fmt.Errorf("%w: 清单 %s < 当前 %s", ErrVersionRegression,
			manifest.Version.String(), opts.Current.String())
	}
	if opts.Current.Compare(manifest.MinFromVersion) < 0 {
		return Plan{}, fmt.Errorf("%w: 当前 %s < min_from_version %s（需要先重装到该版本或更高）",
			ErrTooOldToUpgrade, opts.Current.String(), manifest.MinFromVersion.String())
	}
	return plan, nil
}

func platformList(artifacts []Artifact) string {
	names := make([]string, 0, len(artifacts))
	for _, artifact := range artifacts {
		names = append(names, artifact.Platform)
	}
	return strings.Join(names, ",")
}
