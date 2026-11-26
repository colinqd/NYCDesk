package pinmanifest

import (
	"crypto/ecdsa"
	"crypto/x509"
	"encoding/hex"
	"encoding/json"
	"os"
	"path/filepath"
	"testing"
)

// 契约 §11 的跨语言对拍向量：Dart/Kotlin 的验签器第一条测试就是拿它验签。
// 这些文件只含公钥、签名与内容，不含私钥，因此可以入库。
type vectorFile struct {
	KeyID            string          `json:"key_id"`
	PublicKeySPKIHex string          `json:"public_key_spki_hex"`
	SigningScopeUTF8 string          `json:"signing_scope_utf8"`
	Manifest         json.RawMessage `json:"manifest"`
}

// loadVectors 收 testdata 下所有向量：加一份新形态（例如带 session_pins）时
// 不需要改测试代码，漏掉的向量也就不会变成"没人验"的文件。
func loadVectors(t *testing.T) map[string]vectorFile {
	t.Helper()
	paths, err := filepath.Glob("testdata/vector-*.json")
	if err != nil {
		t.Fatalf("列 testdata 失败：%v", err)
	}
	if len(paths) == 0 {
		t.Fatalf("testdata 下没有对拍向量")
	}
	vectors := make(map[string]vectorFile, len(paths))
	for _, path := range paths {
		data, readErr := os.ReadFile(path)
		if readErr != nil {
			t.Fatalf("读向量 %s 失败：%v", path, readErr)
		}
		var vector vectorFile
		if err := json.Unmarshal(data, &vector); err != nil {
			t.Fatalf("向量 %s JSON 解析失败：%v", path, err)
		}
		vectors[filepath.Base(path)] = vector
	}
	return vectors
}

func keysOf(t *testing.T, vector vectorFile) *KeySet {
	t.Helper()
	der, err := hex.DecodeString(vector.PublicKeySPKIHex)
	if err != nil {
		t.Fatalf("公钥不是 hex：%v", err)
	}
	parsed, err := x509.ParsePKIXPublicKey(der)
	if err != nil {
		t.Fatalf("公钥不是 PKIX：%v", err)
	}
	public, ok := parsed.(*ecdsa.PublicKey)
	if !ok {
		t.Fatalf("公钥不是 ECDSA")
	}
	key, err := NewKey(vector.KeyID, public)
	if err != nil {
		t.Fatalf("NewKey 失败：%v", err)
	}
	keys, err := NewKeySet([]Key{key}, nil)
	if err != nil {
		t.Fatalf("NewKeySet 失败：%v", err)
	}
	return keys
}

// 向量必须验签通过，且"我们算出的签名范围"与向量里逐字节相同——
// 后者才是跨语言对拍的真正目标：三端各写一遍规范化，必然有人写歪。
func TestCrossLanguageVectorsVerify(t *testing.T) {
	for name, vector := range loadVectors(t) {
		t.Run(name, func(t *testing.T) {
			keys := keysOf(t, vector)
			verified, err := Verify(vector.Manifest, keys, verifyNow)
			if err != nil {
				t.Fatalf("向量验签失败：%v", err)
			}
			if verified.KeyID != vector.KeyID {
				t.Fatalf("KeyID = %q，期望 %q", verified.KeyID, vector.KeyID)
			}
			scope, err := SigningScope(vector.Manifest)
			if err != nil {
				t.Fatalf("计算签名范围失败：%v", err)
			}
			if string(scope) != vector.SigningScopeUTF8 {
				t.Fatalf("签名范围与向量不一致\n want=%q\n got =%q", vector.SigningScopeUTF8, scope)
			}
		})
	}
}

// 向量自带的字节也要能被标准库独立验签：证明「我们算的字节」与「实际被签的字节」是同一段。
func TestCrossLanguageVectorSignatureIsIndependent(t *testing.T) {
	for name, vector := range loadVectors(t) {
		t.Run(name, func(t *testing.T) {
			var document struct {
				Signature string `json:"signature"`
			}
			if err := json.Unmarshal(vector.Manifest, &document); err != nil {
				t.Fatalf("manifest 解析失败：%v", err)
			}
			der, err := hex.DecodeString(vector.PublicKeySPKIHex)
			if err != nil {
				t.Fatalf("公钥不是 hex：%v", err)
			}
			parsed, err := x509.ParsePKIXPublicKey(der)
			if err != nil {
				t.Fatalf("公钥不是 PKIX：%v", err)
			}
			if err := verifySignature(parsed.(*ecdsa.PublicKey), []byte(vector.SigningScopeUTF8), document.Signature); err != nil {
				t.Fatalf("向量签名独立验签失败：%v", err)
			}
		})
	}
}

// 向量也要能证明「改内容就过不去」，否则它对客户端实现没有约束力。
func TestCrossLanguageVectorDetectsTampering(t *testing.T) {
	for name, vector := range loadVectors(t) {
		t.Run(name, func(t *testing.T) {
			keys := keysOf(t, vector)

			// 尾部空白不是内容：规范化把它吃掉，因此仍然验得过。
			// 这是契约要求的"书写无关"，不是漏洞。
			padded := []byte(string(vector.Manifest) + "\r\n\t ")
			if _, err := Verify(padded, keys, verifyNow); err != nil {
				t.Fatalf("尾部空白不该影响验签：%v", err)
			}

			document := map[string]any{}
			if err := json.Unmarshal(vector.Manifest, &document); err != nil {
				t.Fatalf("manifest 解析失败：%v", err)
			}
			document["version"] = 20261202
			mutated, err := json.Marshal(document)
			if err != nil {
				t.Fatalf("重新编码失败：%v", err)
			}
			if _, err := Verify(mutated, keys, verifyNow); !isErr(err, ErrBadSignature) {
				t.Fatalf("改版本号应被签名拒绝，实际 %v", err)
			}
		})
	}
}
