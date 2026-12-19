// 内置 manifest 验签公钥表（契约 §3：客户端内置 `key_id → P-256 公钥`，最多 4 把）。
//
// **这里是生产构建唯一的信任锚位置。** 真密钥材料就位前它是空的——空表的语义是
// 「本构建不接受任何签名 manifest」，于是 Go 工具链在拿到随版本内置公钥之前只能
// 用 `--tls-pin` 联调（那条路走的是命令行显式给的 pin，不是信任集）。
//
// 空表**不是**"回退到开发 pin"的入口：manifesttrust.Resolve 在验签失败时一律硬失败，
// 只有「一个 manifest 都没有 + 显式 devtrust（开发构建）」才允许用未签名的开发值。
package manifesttrust

import (
	"crypto/ecdsa"
	"crypto/x509"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"os"

	"nycdesk/signaling/internal/pinmanifest"
)

// BuiltinKey 一条内置公钥：key_id + SPKI DER（hex）。
//
// 存 SPKI DER 而不是 PEM：三端（Go / Kotlin / Dart-FFI）传递的都是 DER，
// 少一层 PEM 解析就少一处"某端多啃了个头尾"的差异。
type BuiltinKey struct {
	KeyID   string `json:"key_id"`
	SPKIHex string `json:"spki_hex"`
}

// keyFile 额外的验签公钥文件（**仅开发构建**可读，见 cmd/signtool）。
//
// 生产构建里这张表的唯一来源是 BuiltinKeys()；允许从文件加载等于允许本地管理员
// 增加信任锚——那与"manifest 私钥离线"的设计前提直接冲突。
type keyFile struct {
	Keys        []BuiltinKey     `json:"keys"`
	RevokedFrom map[string]int64 `json:"revoked_from"`
}

// productionKeys 随版本发布的公钥表。
//
// 唯一一把是 `pki/manifest-pub.pem`（2026-12-19 生成，指纹 4f897f560fb8bba4）。
// 旧 key `nycd-prod-2026a` 的私钥已丢失、无法再签发，因此不留在表里：
// 留一把签不出新文档的公钥只会多一条没人能轮换的信任路径。
func productionKeys() []BuiltinKey {
	return []BuiltinKey{{
		KeyID: "nycd-prod-2026b",
		// 91 字节 P-256 SPKI DER（与 pki/manifest-pub.pem 逐字节一致）。
		SPKIHex: "3059301306072a8648ce3d020106082a8648ce3d030107034200" +
			"0420b7859cdefc3a81b5570080f29bcff5f1643abdb42e2fcf865893f446400b0e1ca895c05f" +
			"64dec348832cc5d426dfc2f32322d62a5a7d650ac44b7b2afe9b23",
	}}
}

// productionRevoked 随版本发布的作废表（`key_id → 从哪个内容版本起作废`）。
//
// 为空：旧 key 已从表里删掉，作废线对不在表里的 key_id 没有意义（匹配不到就是 unknownKey）。
func productionRevoked() map[string]int64 { return nil }

// BuiltinKeys 构造内置公钥表。空表（`Len() == 0`）表示本构建不信任任何签名 manifest。
func BuiltinKeys() (*pinmanifest.KeySet, error) {
	return NewKeySet(productionKeys(), productionRevoked())
}

// NewKeySet 由明文表构造 KeySet（生产内置表与开发文件共用一条构造路径：
// 曲线校验、key_id 形式、上限、重复 id 都只在这里判一次）。
func NewKeySet(keys []BuiltinKey, revokedFrom map[string]int64) (*pinmanifest.KeySet, error) {
	built := make([]pinmanifest.Key, 0, len(keys))
	for _, entry := range keys {
		der, err := hex.DecodeString(entry.SPKIHex)
		if err != nil {
			return nil, fmt.Errorf("公钥 %s 的 spki_hex 不是 hex：%w", entry.KeyID, err)
		}
		parsed, err := x509.ParsePKIXPublicKey(der)
		if err != nil {
			return nil, fmt.Errorf("公钥 %s 的 SPKI DER 解析失败：%w", entry.KeyID, err)
		}
		public, ok := parsed.(*ecdsa.PublicKey)
		if !ok {
			return nil, fmt.Errorf("公钥 %s 不是 ECDSA（契约 §5 只认 P-256）", entry.KeyID)
		}
		key, err := pinmanifest.NewKey(entry.KeyID, public)
		if err != nil {
			return nil, err
		}
		built = append(built, key)
	}
	return pinmanifest.NewKeySet(built, revokedFrom)
}

// LoadKeyFile 读一份额外的验签公钥文件（开发构建的 `--manifest-keys`）。
func LoadKeyFile(path string) (*pinmanifest.KeySet, error) {
	doc, err := os.ReadFile(path)
	if err != nil {
		return nil, fmt.Errorf("读取验签公钥 %s 失败：%w", path, err)
	}
	var file keyFile
	if err := json.Unmarshal(doc, &file); err != nil {
		return nil, fmt.Errorf("验签公钥 %s 不是合法 JSON：%w", path, err)
	}
	if len(file.Keys) == 0 {
		return nil, fmt.Errorf("验签公钥 %s 里没有任何公钥", path)
	}
	return NewKeySet(file.Keys, file.RevokedFrom)
}
