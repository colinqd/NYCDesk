// Package pinmanifest 验签「端点配置签名」（manifest v1，契约见 docs/pin-manifest.md）。
//
// 为什么单独成包而不是塞进 endpointconfig：解析层只回答「这份文档合不合法」，
// 而验签要回答三个解析层刻意不参与的问题——签名字节覆盖了什么、签发者是不是内置的公钥、
// 这份内容比客户端已经接受的那份新吗。把「合法性」与「可信性」分开，才能让
// docs/endpoint-config.md 的三级来源语义保持原样，也才能让读盘层（Store）单独测回退链。
//
// 本包**不**做自研密码学：只用 crypto/ecdsa、crypto/sha256、crypto/x509、encoding/asn1、
// encoding/json。曲线固定 P-256（理由见契约 §5：Android minSdk=24 没有平台 Ed25519）。
package pinmanifest

import (
	"bytes"
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/sha256"
	"encoding/asn1"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"math/big"
	"strconv"
	"strings"
	"time"

	"nycdesk/signaling/internal/endpointconfig"
)

// domainPrefix 签名范围的域分隔前缀（契约 §2）。
//
// 没有它，同一把密钥为别的用途签的报文就可能被当成 manifest 重放；末尾的 \0 让前缀无歧义：
// 合法的 canonical JSON 以 '{' 开头，永远不可能以它开头。
const domainPrefix = "NYCDESK-PIN-MANIFEST-v1\x00"

// rfc3339Seconds 规范化后的时间写法：UTC、秒精度。带小数秒的 manifest 一律拒绝（§2.1 规则 6）。
const rfc3339Seconds = "2006-01-02T15:04:05Z"

// 哨兵错误的名字就是契约里的分类（§7）：调用方（客户端 UI、运维脚本）必须能区分
// 「签名不对」「过期」「没有可用配置」，三者在用户眼里都是"连不上"，处置动作却完全不同。
var (
	ErrMalformed          = errors.New("pinmanifest: manifest 结构非法")
	ErrUnsigned           = errors.New("pinmanifest: manifest 没有签名")
	ErrUnknownKey         = errors.New("pinmanifest: signing_key_id 不在内置公钥表里")
	ErrKeyRevoked         = errors.New("pinmanifest: signing_key_id 已作废")
	ErrBadSignature       = errors.New("pinmanifest: 签名校验失败")
	ErrWindow             = errors.New("pinmanifest: manifest 不在有效时间窗口内")
	ErrRollback           = errors.New("pinmanifest: manifest 版本低于已接受的最低版本")
	ErrNoVerifiedManifest = errors.New("pinmanifest: 没有任何一份通过验签的 manifest")
)

// Verified 一次成功验签的结果。
type Verified struct {
	Config *endpointconfig.Config
	// KeyID 签发这份 manifest 的 key_id（已通过表内匹配）。
	KeyID string
	// KeyFingerprint 公钥 SPKI SHA-256 的 hex；日志只打前 16 位（§1.1）。
	KeyFingerprint string
}

// ecdsaSignature ASN.1 DER 的 ECDSA-Sig-Value，与 JCA / CNG / Go 的原生输出一致。
type ecdsaSignature struct {
	R, S *big.Int
}

// Canonical 返回规范化后的 JSON（不含域分隔前缀，§2.1）。
//
// 签名与验签都走这一个函数：如果签发端和验签端各写一份规范化逻辑，
// 「验签失败」与「两边写法不一致」就再也分不开。
func Canonical(doc []byte) ([]byte, error) {
	config, err := parseManifest(doc)
	if err != nil {
		return nil, err
	}
	return canonicalJSON(config)
}

// SigningScope 返回真正被签名的字节：域前缀 + canonical JSON（§2）。
func SigningScope(doc []byte) ([]byte, error) {
	config, err := parseManifest(doc)
	if err != nil {
		return nil, err
	}
	return signingScope(config)
}

// signingScope 已解析文档的签名范围。Verify 走这条，避免同一份文档解析两遍
// ——「验签用的字节」与「签发时算的字节」只能是同一个函数的输出。
func signingScope(config *endpointconfig.Config) ([]byte, error) {
	canonical, err := canonicalJSON(config)
	if err != nil {
		return nil, err
	}
	scope := make([]byte, 0, len(domainPrefix)+len(canonical))
	scope = append(scope, domainPrefix...)
	return append(scope, canonical...), nil
}

// Sign 用 P-256 私钥对 manifest 签名，返回 DER 签名的 hex（低 S，§1.2）。
//
// 低 S 归一化放在签发端：验签端一律拒绝高 S，若签发端不归一，同一份内容的签名会随机
// 有一半被自己拒掉。
func Sign(key *ecdsa.PrivateKey, doc []byte) (string, error) {
	if key == nil {
		return "", fmt.Errorf("%w: 没有私钥", ErrUnsigned)
	}
	if key.Curve != elliptic.P256() {
		return "", fmt.Errorf("%w: 签名密钥必须是 P-256", ErrMalformed)
	}
	scope, err := SigningScope(doc)
	if err != nil {
		return "", err
	}
	digest := sha256.Sum256(scope)
	r, s, err := ecdsa.Sign(rand.Reader, key, digest[:])
	if err != nil {
		return "", fmt.Errorf("pinmanifest: 签名失败：%w", err)
	}
	order := key.Curve.Params().N
	if half := new(big.Int).Rsh(new(big.Int).Set(order), 1); s.Cmp(half) > 0 {
		s = new(big.Int).Sub(order, s)
	}
	der, err := asn1.Marshal(ecdsaSignature{R: r, S: s})
	if err != nil {
		return "", fmt.Errorf("pinmanifest: 签名编码失败：%w", err)
	}
	return hex.EncodeToString(der), nil
}

// Verify 验签并按契约 §6 的顺序判定：结构 → 签名 → 时间。
//
// 顺序不能反：先判过期再验签，会让「攻击者塞的过期垃圾」与「运维下发的过期正品」
// 在日志里长得一模一样。
func Verify(doc []byte, keys *KeySet, now time.Time) (Verified, error) {
	config, err := parseManifest(doc)
	if err != nil {
		return Verified{}, err
	}
	if config.SigningKeyID == nil || *config.SigningKeyID == "" || config.Signature == nil || *config.Signature == "" {
		return Verified{}, fmt.Errorf("%w：需要 signing_key_id 与 signature 两个字段都非空", ErrUnsigned)
	}
	scope, err := signingScope(config)
	if err != nil {
		return Verified{}, err
	}
	if keys == nil {
		return Verified{}, fmt.Errorf("%w: 没有内置公钥表", ErrUnknownKey)
	}
	key, ok := keys.Lookup(*config.SigningKeyID)
	if !ok {
		return Verified{}, fmt.Errorf("%w: %q", ErrUnknownKey, *config.SigningKeyID)
	}
	if revokedFrom, revoked := keys.RevokedFrom(key.ID); revoked && config.Version >= revokedFrom {
		return Verified{}, fmt.Errorf("%w: %s 自内容版本 %d 起作废，本 manifest version=%d",
			ErrKeyRevoked, key.ID, revokedFrom, config.Version)
	}
	if err := verifySignature(key.Public, scope, *config.Signature); err != nil {
		return Verified{}, err
	}
	if err := config.CheckWindow(now); err != nil {
		return Verified{}, fmt.Errorf("%w: %v", ErrWindow, err)
	}
	return Verified{Config: config, KeyID: key.ID, KeyFingerprint: key.Fingerprint()}, nil
}

// parseManifest 结构校验。重复键必须先于 endpointconfig.Parse 检查：
// 后者用 encoding/json 反序列化，会静默取「最后一个同名键」，于是「验签看到的内容」
// 与「实际生效的内容」可以不同。
func parseManifest(doc []byte) (*endpointconfig.Config, error) {
	if err := rejectDuplicateKeys(doc); err != nil {
		return nil, err
	}
	if err := rejectUnknownFields(doc); err != nil {
		return nil, err
	}
	config, err := endpointconfig.Parse(doc)
	if err != nil {
		return nil, fmt.Errorf("%w: %v", ErrMalformed, err)
	}
	if config.SigningKeyID == nil || *config.SigningKeyID == "" {
		return nil, fmt.Errorf("%w: 缺少 signing_key_id（规范化需要它参与签名）", ErrUnsigned)
	}
	if err := rejectFractionalSeconds(doc); err != nil {
		return nil, err
	}
	return config, nil
}

// canonicalJSON 按契约 §2.1 的七条规则输出字节。
//
// 字段顺序在这里是**字面量**而不是排序代码：契约把顺序写死成一张表，
// 三端照表写就不会因为「各自的排序实现差一个规则」而验签失败。
func canonicalJSON(config *endpointconfig.Config) ([]byte, error) {
	if config.SigningKeyID == nil || *config.SigningKeyID == "" {
		return nil, fmt.Errorf("%w: 缺少 signing_key_id", ErrUnsigned)
	}
	var out strings.Builder
	out.Grow(256)
	out.WriteString(`{"endpoints":[`)
	for index, endpoint := range config.Endpoints {
		if index > 0 {
			out.WriteString(",")
		}
		out.WriteString(`{"host":`)
		writeJSONString(&out, strings.ToLower(endpoint.Host))
		out.WriteString(`,"pins":[`)
		for pinIndex, pin := range endpoint.Pins {
			if pinIndex > 0 {
				out.WriteString(",")
			}
			writeJSONString(&out, pin)
		}
		out.WriteString(`],"port":`)
		out.WriteString(strconv.Itoa(endpoint.Port))
		// session_pins 是会话通道（P2P 媒体/键鼠）对端证书的 pin，属于**信任判定**的一部分，
		// 必须在签名范围内（契约 §2.1 规则 7 的推论）：漏掉它等于允许在签名之外替换会话身份。
		// 缺省与空数组规范化成同一段字节——两者语义相同（会话身份未配置），没有可区分的判定。
		if len(endpoint.SessionPins) > 0 {
			out.WriteString(`,"session_pins":[`)
			for pinIndex, pin := range endpoint.SessionPins {
				if pinIndex > 0 {
					out.WriteString(",")
				}
				writeJSONString(&out, pin)
			}
			out.WriteString("]")
		}
		out.WriteString("}")
	}
	out.WriteString(`],"schema":`)
	out.WriteString(strconv.Itoa(endpointconfig.Schema))
	out.WriteString(`,"signing_key_id":`)
	writeJSONString(&out, *config.SigningKeyID)
	if !config.ValidFrom.IsZero() {
		out.WriteString(`,"valid_from":"`)
		out.WriteString(config.ValidFrom.UTC().Format(rfc3339Seconds))
		out.WriteString(`"`)
	}
	out.WriteString(`,"valid_until":"`)
	out.WriteString(config.ValidUntil.UTC().Format(rfc3339Seconds))
	out.WriteString(`","version":`)
	out.WriteString(strconv.FormatInt(config.Version, 10))
	out.WriteString("}")
	return []byte(out.String()), nil
}

// writeJSONString 最小转义：只有 " \ 与控制字符需要转义，其余原样输出 UTF-8（§2.1 规则 3）。
func writeJSONString(out *strings.Builder, text string) {
	out.WriteByte('"')
	for _, ch := range text {
		switch {
		case ch == '"':
			out.WriteString(`\"`)
		case ch == '\\':
			out.WriteString(`\\`)
		case ch < 0x20:
			out.WriteString(`\u00`)
			out.WriteByte("0123456789abcdef"[ch>>4])
			out.WriteByte("0123456789abcdef"[ch&0x0f])
		default:
			out.WriteRune(ch)
		}
	}
	out.WriteByte('"')
}

func verifySignature(public *ecdsa.PublicKey, scope []byte, signatureHex string) error {
	raw, err := hex.DecodeString(signatureHex)
	if err != nil {
		return fmt.Errorf("%w: 签名不是 hex：%v", ErrBadSignature, err)
	}
	var signature ecdsaSignature
	rest, err := asn1.Unmarshal(raw, &signature)
	if err != nil || len(rest) > 0 || signature.R == nil || signature.S == nil {
		return fmt.Errorf("%w: 签名不是合法的 DER ECDSA-Sig-Value", ErrBadSignature)
	}
	if public == nil {
		return fmt.Errorf("%w: 公钥为空", ErrBadSignature)
	}
	order := public.Curve.Params().N
	half := new(big.Int).Rsh(new(big.Int).Set(order), 1)
	if signature.R.Sign() <= 0 || signature.R.Cmp(order) >= 0 ||
		signature.S.Sign() <= 0 || signature.S.Cmp(half) > 0 {
		// 高 S 不是"另一段坏签名"，而是同一签名的第二种合法编码：放行它就等于允许
		// 同一份内容有两种字节表示（契约 §1.2）。
		return fmt.Errorf("%w: 签名标量越界或非低 S", ErrBadSignature)
	}
	digest := sha256.Sum256(scope)
	if !ecdsa.Verify(public, digest[:], signature.R, signature.S) {
		return fmt.Errorf("%w: ECDSA 校验不通过", ErrBadSignature)
	}
	return nil
}

// rejectDuplicateKeys 遍历 token 流，拒绝任何一层对象里的同名键。
//
// 为什么不用 map[string]json.RawMessage 自己解：那只能覆盖顶层，而攻击者会把重复键
// 塞进 endpoints[0] 里。token 流能覆盖任意深度，且不依赖字段名。
func rejectDuplicateKeys(doc []byte) error {
	decoder := json.NewDecoder(bytes.NewReader(doc))
	// 每层一个帧：keys 只在该层是对象时使用，wantKey 表示「下一个字符串是不是键」。
	type frame struct {
		keys    map[string]struct{}
		object  bool
		wantKey bool
	}
	var stack []frame
	for {
		token, err := decoder.Token()
		if errors.Is(err, io.EOF) {
			return nil
		}
		if err != nil {
			return fmt.Errorf("%w: JSON 解析失败：%v", ErrMalformed, err)
		}
		delim, isDelim := token.(json.Delim)
		top := len(stack) - 1
		switch {
		case isDelim && (delim == '{' || delim == '['):
			stack = append(stack, frame{
				keys: map[string]struct{}{}, object: delim == '{', wantKey: delim == '{',
			})
		case isDelim:
			stack = stack[:top]
			if top > 0 && stack[top-1].object {
				stack[top-1].wantKey = true // 嵌套值结束，父对象等着下一个键
			}
		case top >= 0 && stack[top].object && stack[top].wantKey:
			name, isName := token.(string)
			if !isName {
				return fmt.Errorf("%w: JSON 对象出现了非字符串键", ErrMalformed)
			}
			if _, duplicate := stack[top].keys[name]; duplicate {
				return fmt.Errorf("%w: 重复键 %q（同名键会让验签内容与生效内容不一致）", ErrMalformed, name)
			}
			stack[top].keys[name] = struct{}{}
			stack[top].wantKey = false
		default:
			if top >= 0 && stack[top].object {
				stack[top].wantKey = true
			}
		}
	}
}

// 签名 manifest 认识的**全部**字段。多一个都不行——见 rejectUnknownFields 的理由。
var (
	manifestFields = map[string]struct{}{
		"schema": {}, "version": {}, "endpoints": {}, "valid_from": {},
		"valid_until": {}, "signing_key_id": {}, "signature": {},
	}
	endpointFields = map[string]struct{}{
		"host": {}, "port": {}, "pins": {}, "session_pins": {},
	}
)

// rejectUnknownFields 拒绝任何不在契约字段表里的键（顶层与每个 endpoint）。
//
// 为什么是拒绝而不是「不签名但放过」（这与 docs/endpoint-config.md 的向前兼容口径**相反**，
// 冲突点写在这里）：
//   - 忽略未知字段时，客户端无法区分「未来版本的合法字段」与「攻击者塞进来的字段」，
//     而后者在文件可写的前提下是可以随意加的。契约里那条「能改变信任判定的新字段必须升
//     schema」于是只剩一句口号：没有人会在加字段时记得它，而检查它需要人肉评审。
//   - 拒绝未知字段把那条规则变成**可执行的检查**：契约字段表就在上面，多一个键即失败。
//     代价是 v1 manifest 不能「加法式演进」——任何新字段（哪怕只用于展示）都要把 schema
//     升到 2，并随客户端一起发布。manifest 本来就随包/运维下发，这个代价是零。
//   - 展示性元数据不要塞进 manifest（它必须被签名才有意义，而被签名的东西就该被判定）。
//
// 未签名的普通端点配置（用户层、命令行）仍按 endpointconfig 的宽松口径解析：
// 严格性只属于「要被信任的那一份」。
func rejectUnknownFields(doc []byte) error {
	var top map[string]json.RawMessage
	if err := json.Unmarshal(doc, &top); err != nil {
		return fmt.Errorf("%w: JSON 解析失败：%v", ErrMalformed, err)
	}
	for name := range top {
		if _, known := manifestFields[name]; !known {
			return fmt.Errorf("%w: 未知字段 %q（签名 manifest 只认契约字段表；新字段必须升 schema）",
				ErrMalformed, name)
		}
	}
	var endpoints []map[string]json.RawMessage
	rawEndpoints, present := top["endpoints"]
	if !present {
		return nil
	}
	if err := json.Unmarshal(rawEndpoints, &endpoints); err != nil {
		return fmt.Errorf("%w: endpoints 不是对象数组：%v", ErrMalformed, err)
	}
	for index, endpoint := range endpoints {
		for name := range endpoint {
			if _, known := endpointFields[name]; !known {
				return fmt.Errorf("%w: endpoints[%d] 的未知字段 %q", ErrMalformed, index, name)
			}
		}
	}
	return nil
}

// rejectFractionalSeconds 拒绝带小数秒的时间。
//
// 规范化把时间统一成秒精度（§2.1 规则 6），带小数秒的输入要么丢精度要么不确定；
// 而是丢 0.5 秒还是进位，三端很难写一致——这类"差不多对"的地方正是验签失败的高发区。
func rejectFractionalSeconds(doc []byte) error {
	var raw map[string]json.RawMessage
	if err := json.Unmarshal(doc, &raw); err != nil {
		return fmt.Errorf("%w: JSON 解析失败：%v", ErrMalformed, err)
	}
	for _, field := range []string{"valid_from", "valid_until"} {
		value, present := raw[field]
		if !present {
			continue
		}
		var text string
		if err := json.Unmarshal(value, &text); err != nil {
			continue // 类型错误由 endpointconfig.Parse 报出，这里只管小数秒。
		}
		if strings.Contains(text, ".") {
			return fmt.Errorf("%w: %s 带小数秒（规范化只到秒）", ErrMalformed, field)
		}
	}
	return nil
}
