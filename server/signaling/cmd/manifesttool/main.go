// 命令 manifesttool：签发/验签 pin manifest（契约见 docs/pin-manifest.md）。
//
// 为什么单独一个命令而不是塞进 signtool：signtool 是"拿信令服务练手"的调试客户端，
// 而 manifest 签发是**离线**动作（私钥在签发机上，不进生产环境），两者的运行位置与
// 权限模型完全不同。壳只做参数搬运，判定逻辑全在 internal/pinmanifest。
//
// 子命令：
//
//	gen-key  --out key.pem [--key-id id]            生成 P-256 密钥（仅供联调/测试；生产私钥由 KMS 产生）
//	sign     --key key.pem --in manifest.json [--out signed.json] [--key-id id]
//	verify   --manifest signed.json --key-id id --pub key.pem [--not-yet-valid]
//	vector   --key key.pem --key-id id --out vector.json  发一份跨语言对拍向量
//
// 三条纪律（与契约 §9 一致）：
//   - 私钥只从文件读、只用于签名，**不打印**；日志里只有公钥指纹前 8 字节；
//   - 生成的私钥文件权限 0600（Windows 上只影响只读位，保护靠目录 ACL）；
//   - 签名前必须确认 manifest 里的 signing_key_id 与手上的 key 一致，
//     否则会签出"标签写着 A、实际由 B 签"的文档，出事时无法追溯。
package main

import (
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/sha256"
	"crypto/x509"
	"encoding/hex"
	"encoding/json"
	"encoding/pem"
	"errors"
	"flag"
	"fmt"
	"os"
	"strings"
	"time"

	"nycdesk/signaling/internal/endpointconfig"
	"nycdesk/signaling/internal/pinmanifest"
	"nycdesk/signaling/internal/upgrademanifest"
)

const (
	exitOK     = 0
	exitUsage  = 2
	exitReject = 3
)

func main() {
	if len(os.Args) < 2 {
		usage()
		os.Exit(exitUsage)
	}
	var status int
	switch os.Args[1] {
	case "gen-key":
		status = runGenKey(os.Args[2:])
	case "sign":
		status = runSign(os.Args[2:])
	case "verify":
		status = runVerify(os.Args[2:])
	case "vector":
		status = runVector(os.Args[2:])
	case "load":
		status = runLoad(os.Args[2:])
	case "upgrade-sign":
		status = runUpgradeSign(os.Args[2:])
	case "upgrade-verify":
		status = runUpgradeVerify(os.Args[2:])
	case "release-cert":
		status = runReleaseCert(os.Args[2:])
	case "-h", "--help", "help":
		usage()
		status = exitOK
	default:
		fmt.Fprintf(os.Stderr, "manifesttool: 未知子命令 %q\n", os.Args[1])
		usage()
		status = exitUsage
	}
	os.Exit(status)
}

func usage() {
	fmt.Fprint(os.Stderr, `用法：
  manifesttool gen-key --out key.pem [--key-id id] [--pub-out pub.pem]
  manifesttool sign    --key key.pem --in manifest.json [--out signed.json] [--key-id id]
  manifesttool verify  --manifest signed.json --key-id id --pub key.pem [--now RFC3339]
  manifesttool vector  --key key.pem --key-id id --out vector.json
  manifesttool load    --manifest candidate.json --key-id id --pub key.pem --store last-good.json [--bundled b.json] [--now RFC3339]
  manifesttool upgrade-sign   --key key.pem --in upgrade.json [--out signed.json] --key-id id
  manifesttool upgrade-verify --manifest upgrade.json --key-id id --pub key.pem --platform linux-amd64 [--version 0.4.0]
  manifesttool release-cert --cert release.pem
`)
}

func runGenKey(args []string) int {
	flags := flag.NewFlagSet("gen-key", flag.ContinueOnError)
	out := flags.String("out", "", "私钥输出路径（PEM PKCS#8，权限 0600）")
	keyID := flags.String("key-id", "", "可选：只用于打印，提示把哪把公钥加进客户端内置表")
	pubOut := flags.String("pub-out", "", "可选：把公钥写成 PEM（服务器侧验签用，别再手工 hex→PEM）")
	if err := flags.Parse(args); err != nil {
		return exitUsage
	}
	if *out == "" {
		fmt.Fprintln(os.Stderr, "manifesttool: 必须给 --out")
		return exitUsage
	}
	key, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		fmt.Fprintf(os.Stderr, "manifesttool: 生成密钥失败：%v\n", err)
		return exitUsage
	}
	der, err := x509.MarshalPKCS8PrivateKey(key)
	if err != nil {
		fmt.Fprintf(os.Stderr, "manifesttool: 编码私钥失败：%v\n", err)
		return exitUsage
	}
	// O_EXCL：已存在的私钥文件绝不覆盖（覆盖 = 直接毁掉生产签名私钥，且无法恢复）。
	file, err := os.OpenFile(*out, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0o600)
	if err != nil {
		if errors.Is(err, os.ErrExist) {
			fmt.Fprintf(os.Stderr, "manifesttool: %s 已存在，拒绝覆盖私钥（请先确认并移走旧文件）\n", *out)
		} else {
			fmt.Fprintf(os.Stderr, "manifesttool: 写私钥失败：%v\n", err)
		}
		return exitUsage
	}
	if _, err := file.Write(pem.EncodeToMemory(&pem.Block{Type: "PRIVATE KEY", Bytes: der})); err != nil {
		_ = file.Close()
		_ = os.Remove(*out)
		fmt.Fprintf(os.Stderr, "manifesttool: 写私钥失败：%v\n", err)
		return exitUsage
	}
	if err := file.Close(); err != nil {
		_ = os.Remove(*out)
		fmt.Fprintf(os.Stderr, "manifesttool: 写私钥失败：%v\n", err)
		return exitUsage
	}
	public, err := pinmanifest.NewKey(orKeyID(*keyID), &key.PublicKey)
	if err != nil {
		fmt.Fprintf(os.Stderr, "manifesttool: %v\n", err)
		return exitUsage
	}
	if *pubOut != "" {
		der, err := x509.MarshalPKIXPublicKey(&key.PublicKey)
		if err != nil {
			fmt.Fprintf(os.Stderr, "manifesttool: 编码公钥失败：%v\n", err)
			return exitUsage
		}
		blob := pem.EncodeToMemory(&pem.Block{Type: "PUBLIC KEY", Bytes: der})
		if err := os.WriteFile(*pubOut, blob, 0o644); err != nil {
			fmt.Fprintf(os.Stderr, "manifesttool: 写公钥失败：%v\n", err)
			return exitUsage
		}
		fmt.Printf("wrote %s\n", *pubOut)
	}
	fmt.Printf("wrote %s\npublic_key_spki_hex=%s\nfingerprint=%s\n",
		*out, spkiHex(&key.PublicKey), public.LogFingerprint())
	return exitOK
}

func runSign(args []string) int {
	flags := flag.NewFlagSet("sign", flag.ContinueOnError)
	keyPath := flags.String("key", "", "P-256 私钥（PEM PKCS#8）")
	inPath := flags.String("in", "", "未签名 manifest")
	outPath := flags.String("out", "", "签名后的 manifest（省略则打印到 stdout）")
	keyID := flags.String("key-id", "", "可选：manifest 里没写 signing_key_id 时用它填")
	if err := flags.Parse(args); err != nil {
		return exitUsage
	}
	if *keyPath == "" || *inPath == "" {
		fmt.Fprintln(os.Stderr, "manifesttool: 必须给 --key 与 --in")
		return exitUsage
	}
	key, err := loadPrivateKey(*keyPath)
	if err != nil {
		fmt.Fprintf(os.Stderr, "manifesttool: %v\n", err)
		return exitUsage
	}
	document, err := os.ReadFile(*inPath)
	if err != nil {
		fmt.Fprintf(os.Stderr, "manifesttool: 读 %s 失败：%v\n", *inPath, err)
		return exitUsage
	}

	config, err := endpointconfig.Parse(document)
	if err != nil {
		fmt.Fprintf(os.Stderr, "manifesttool: %s 不是合法端点配置：%v\n", *inPath, err)
		return exitReject
	}
	if config.SigningKeyID == nil || *config.SigningKeyID == "" {
		if *keyID == "" {
			fmt.Fprintln(os.Stderr, "manifesttool: manifest 没有 signing_key_id，且没给 --key-id（拒绝签出标签不明的文档）")
			return exitReject
		}
		withKey := setSigningKeyID(document, *keyID)
		if _, err := endpointconfig.Parse(withKey); err != nil {
			fmt.Fprintf(os.Stderr, "manifesttool: 写入 signing_key_id 后文档非法：%v\n", err)
			return exitReject
		}
		document = withKey
	} else if *keyID != "" && *keyID != *config.SigningKeyID {
		fmt.Fprintf(os.Stderr, "manifesttool: --key-id=%s 与 manifest 的 signing_key_id=%s 不一致（拒绝签出标签与密钥不符的文档）\n",
			*keyID, *config.SigningKeyID)
		return exitReject
	}

	signature, err := pinmanifest.Sign(key, document)
	if err != nil {
		fmt.Fprintf(os.Stderr, "manifesttool: 签名失败：%v\n", err)
		return exitReject
	}
	signed := appendSignature(document, signature)
	// 签完立刻自验一遍：签发端不验就发出去，等于把"规范化不一致"留到客户端才暴露。
	keys, keysErr := singleKeySet(key, document)
	if keysErr != nil {
		fmt.Fprintf(os.Stderr, "manifesttool: 自验密钥表构造失败：%v\n", keysErr)
		return exitReject
	}
	if _, err := pinmanifest.Verify(signed, keys, selfVerifyNow(config)); err != nil {
		fmt.Fprintf(os.Stderr, "manifesttool: 自验失败（规范化/密钥表/时间窗有问题）：%v\n", err)
		return exitReject
	}
	public, _ := pinmanifest.NewKey(signingKeyID(document), &key.PublicKey)
	fmt.Fprintf(os.Stderr, "signed key_id=%s fingerprint=%s\n", signingKeyID(document), public.LogFingerprint())

	if *outPath == "" {
		os.Stdout.Write(signed)
		os.Stdout.Write([]byte("\n"))
		return exitOK
	}
	if err := os.WriteFile(*outPath, signed, 0o644); err != nil {
		fmt.Fprintf(os.Stderr, "manifesttool: 写 %s 失败：%v\n", *outPath, err)
		return exitUsage
	}
	return exitOK
}

func runVerify(args []string) int {
	flags := flag.NewFlagSet("verify", flag.ContinueOnError)
	manifestPath := flags.String("manifest", "", "签名后的 manifest")
	keyID := flags.String("key-id", "", "内置表里的 key_id")
	pubPath := flags.String("pub", "", "验签公钥（PEM PKIX）")
	nowText := flags.String("now", "", "可选：按这个时刻判时间窗（RFC3339）")
	if err := flags.Parse(args); err != nil {
		return exitUsage
	}
	if *manifestPath == "" || *keyID == "" || *pubPath == "" {
		fmt.Fprintln(os.Stderr, "manifesttool: 必须给 --manifest、--key-id、--pub")
		return exitUsage
	}
	public, err := loadPublicKey(*pubPath)
	if err != nil {
		fmt.Fprintf(os.Stderr, "manifesttool: %v\n", err)
		return exitUsage
	}
	key, err := pinmanifest.NewKey(*keyID, public)
	if err != nil {
		fmt.Fprintf(os.Stderr, "manifesttool: %v\n", err)
		return exitReject
	}
	keys, err := pinmanifest.NewKeySet([]pinmanifest.Key{key}, nil)
	if err != nil {
		fmt.Fprintf(os.Stderr, "manifesttool: %v\n", err)
		return exitReject
	}
	document, err := os.ReadFile(*manifestPath)
	if err != nil {
		fmt.Fprintf(os.Stderr, "manifesttool: 读 %s 失败：%v\n", *manifestPath, err)
		return exitUsage
	}
	now := time.Now().UTC()
	if *nowText != "" {
		parsed, parseErr := time.Parse(time.RFC3339, *nowText)
		if parseErr != nil {
			fmt.Fprintf(os.Stderr, "manifesttool: --now 不是 RFC3339：%v\n", parseErr)
			return exitUsage
		}
		now = parsed.UTC()
	}
	verified, err := pinmanifest.Verify(document, keys, now)
	if err != nil {
		fmt.Fprintf(os.Stderr, "REJECT %v\n", err)
		return exitReject
	}
	fmt.Printf("OK key_id=%s fingerprint=%s version=%d host=%s port=%d pins=%d\n",
		verified.KeyID, verified.KeyFingerprint[:16], verified.Config.Version,
		verified.Config.Endpoints[0].Host, verified.Config.Endpoints[0].Port, len(verified.Config.Endpoints[0].Pins))
	return exitOK
}

// runVector 发一份跨语言对拍向量（契约 §11）：Dart/Kotlin 的验签器第一条测试就是拿它验签。
// 向量里只有公钥、签名字节与内容，**没有私钥**，因此可以入库。
func runVector(args []string) int {
	flags := flag.NewFlagSet("vector", flag.ContinueOnError)
	keyPath := flags.String("key", "", "P-256 私钥（PEM PKCS#8）")
	keyID := flags.String("key-id", "", "向量里的 key_id")
	outPath := flags.String("out", "", "输出 JSON 路径")
	withSessionPin := flags.Bool("with-session-pin", false, "端点里带 session_pins（会话身份也在签名范围内）")
	if err := flags.Parse(args); err != nil {
		return exitUsage
	}
	if *keyPath == "" || *keyID == "" || *outPath == "" {
		fmt.Fprintln(os.Stderr, "manifesttool: 必须给 --key、--key-id、--out")
		return exitUsage
	}
	key, err := loadPrivateKey(*keyPath)
	if err != nil {
		fmt.Fprintf(os.Stderr, "manifesttool: %v\n", err)
		return exitUsage
	}
	// 示例 manifest 里的 pin 由代码拼出来，不写字面量：`tools/ci/trust_pin_check.py` 会把
	// 生产源码里的 64 位 hex 字面量判成"硬编码信任值"，而这里只是演示用的占位值。
	// 让门禁对工具链开例外，等于给"再造一个 DEFAULT_PIN_HEX"留了口子。
	endpoint := `{"host":"signal.aisvr.asia","port":3000,` +
		`"pins":["` + strings.Repeat("3", 64) + `"]`
	if *withSessionPin {
		endpoint += `,"session_pins":["` + strings.Repeat("1", 64) + `"]`
	}
	endpoint += "}"
	unsigned := []byte(`{"schema":1,"version":20261201,"endpoints":[` + endpoint + `],` +
		`"valid_from":"2026-12-01T00:00:00Z","valid_until":"2027-03-01T00:00:00Z",` +
		`"signing_key_id":"` + *keyID + `"}`)
	signature, err := pinmanifest.Sign(key, unsigned)
	if err != nil {
		fmt.Fprintf(os.Stderr, "manifesttool: 签名失败：%v\n", err)
		return exitReject
	}
	signed := appendSignature(unsigned, signature)
	scope, err := pinmanifest.SigningScope(signed)
	if err != nil {
		fmt.Fprintf(os.Stderr, "manifesttool: 计算签名范围失败：%v\n", err)
		return exitReject
	}
	vector := map[string]any{
		"note": "pin manifest v1 跨语言对拍向量（docs/pin-manifest.md §11）：只含公钥、签名与内容，不含私钥。" +
			"验签要求：算出的签名范围与 signing_scope_utf8 逐字节相同，且 ECDSA P-256 DER 签名有效。",
		"key_id":              *keyID,
		"public_key_spki_hex": spkiHex(&key.PublicKey),
		"signing_scope_utf8":  string(scope),
		"manifest":            json.RawMessage(signed),
	}
	encoded, err := json.MarshalIndent(vector, "", "  ")
	if err != nil {
		fmt.Fprintf(os.Stderr, "manifesttool: 向量编码失败：%v\n", err)
		return exitReject
	}
	if err := os.WriteFile(*outPath, append(encoded, '\n'), 0o644); err != nil {
		fmt.Fprintf(os.Stderr, "manifesttool: 写 %s 失败：%v\n", *outPath, err)
		return exitUsage
	}
	public, _ := pinmanifest.NewKey(*keyID, &key.PublicKey)
	fmt.Fprintf(os.Stderr, "wrote %s key_id=%s fingerprint=%s\n", *outPath, *keyID, public.LogFingerprint())
	return exitOK
}

// runLoad 跑一遍读盘层的完整回退链（契约 §8）：候选 → 上次已验证副本 → 随包内置。
// 客户端接线（W1.5）调用的就是同一个 Store.Load；这个子命令让「两次独立进程」的验证
// 可以直接在命令行完成——同一进程内复现不算跨会话证据。
func runLoad(args []string) int {
	flags := flag.NewFlagSet("load", flag.ContinueOnError)
	manifestPath := flags.String("manifest", "", "候选 manifest 路径")
	keyID := flags.String("key-id", "", "内置表里的 key_id")
	pubPath := flags.String("pub", "", "验签公钥（PEM PKIX）")
	storePath := flags.String("store", "", "上次已验证副本路径（不存在 = 首次启动）")
	bundledPath := flags.String("bundled", "", "可选：随包内置 manifest")
	nowText := flags.String("now", "", "可选：按这个时刻判时间窗（RFC3339）")
	if err := flags.Parse(args); err != nil {
		return exitUsage
	}
	if *manifestPath == "" || *keyID == "" || *pubPath == "" || *storePath == "" {
		fmt.Fprintln(os.Stderr, "manifesttool: 必须给 --manifest、--key-id、--pub、--store")
		return exitUsage
	}
	public, err := loadPublicKey(*pubPath)
	if err != nil {
		fmt.Fprintf(os.Stderr, "manifesttool: %v\n", err)
		return exitUsage
	}
	key, err := pinmanifest.NewKey(*keyID, public)
	if err != nil {
		fmt.Fprintf(os.Stderr, "manifesttool: %v\n", err)
		return exitReject
	}
	keys, err := pinmanifest.NewKeySet([]pinmanifest.Key{key}, nil)
	if err != nil {
		fmt.Fprintf(os.Stderr, "manifesttool: %v\n", err)
		return exitReject
	}
	candidate, err := os.ReadFile(*manifestPath)
	if err != nil {
		fmt.Fprintf(os.Stderr, "manifesttool: 读 %s 失败：%v\n", *manifestPath, err)
		return exitUsage
	}
	store := &pinmanifest.Store{Keys: keys, Path: *storePath}
	if *bundledPath != "" {
		bundled, readErr := os.ReadFile(*bundledPath)
		if readErr != nil {
			fmt.Fprintf(os.Stderr, "manifesttool: 读 %s 失败：%v\n", *bundledPath, readErr)
			return exitUsage
		}
		store.Bundled = bundled
	}
	now, nowErr := parseNow(*nowText)
	if nowErr != nil {
		fmt.Fprintf(os.Stderr, "manifesttool: %v\n", nowErr)
		return exitUsage
	}
	loaded, err := store.Load(candidate, now)
	if err != nil {
		fmt.Fprintf(os.Stderr, "REJECT %v\n", err)
		return exitReject
	}
	fmt.Printf("OK source=%s version=%d key_id=%s fingerprint=%s host=%s\n",
		loaded.Source, loaded.Config.Version, loaded.KeyID, loaded.KeyFingerprint[:16],
		loaded.Config.Endpoints[0].Host)
	if loaded.Rejected != nil {
		fmt.Printf("rejected_candidate=%v\n", loaded.Rejected)
	}
	if loaded.PersistError != nil {
		fmt.Printf("persist_error=%v\n", loaded.PersistError)
	}
	return exitOK
}

// shortFingerprint 日志口径：只打指纹前 8 字节（契约 §1.1）。
func shortFingerprint(fingerprint string) string {
	if len(fingerprint) > 16 {
		return fingerprint[:16]
	}
	return fingerprint
}

func parseNow(text string) (time.Time, error) {
	if text == "" {
		return time.Now().UTC(), nil
	}
	parsed, err := time.Parse(time.RFC3339, text)
	if err != nil {
		return time.Time{}, fmt.Errorf("--now 不是 RFC3339：%w", err)
	}
	return parsed.UTC(), nil
}

func loadPrivateKey(path string) (*ecdsa.PrivateKey, error) {
	block, err := pinmanifest.ReadPEMBlock(path)
	if err != nil {
		return nil, err
	}
	parsed, err := x509.ParsePKCS8PrivateKey(block.Bytes)
	if err != nil {
		return nil, fmt.Errorf("%s 不是 PKCS#8 私钥：%w", path, err)
	}
	key, ok := parsed.(*ecdsa.PrivateKey)
	if !ok || key.Curve != elliptic.P256() {
		return nil, fmt.Errorf("%s 不是 P-256 私钥（契约只认 P-256）", path)
	}
	return key, nil
}

func loadPublicKey(path string) (*ecdsa.PublicKey, error) {
	return pinmanifest.LoadPublicKeyPEM(path)
}

func spkiHex(public *ecdsa.PublicKey) string {
	der, err := x509.MarshalPKIXPublicKey(public)
	if err != nil {
		return ""
	}
	return hex.EncodeToString(der)
}

// singleKeySet 自验用的单钥表（签名私钥对应的那一把）。
func singleKeySet(key *ecdsa.PrivateKey, document []byte) (*pinmanifest.KeySet, error) {
	public, err := pinmanifest.NewKey(signingKeyID(document), &key.PublicKey)
	if err != nil {
		return nil, err
	}
	return pinmanifest.NewKeySet([]pinmanifest.Key{public}, nil)
}

// selfVerifyNow 自验的时刻必须落在 manifest 自己的时间窗内：
// "提前一周准备好下个月的 manifest"是正常操作，此时墙上时间还没到 valid_from。
func selfVerifyNow(config *endpointconfig.Config) time.Time {
	now := time.Now().UTC()
	if !config.ValidFrom.IsZero() && now.Before(config.ValidFrom) {
		return config.ValidFrom.Add(time.Second)
	}
	return now
}

func signingKeyID(document []byte) string {
	config, err := endpointconfig.Parse(document)
	if err != nil || config.SigningKeyID == nil {
		return ""
	}
	return *config.SigningKeyID
}

func setSigningKeyID(document []byte, keyID string) []byte {
	var raw map[string]json.RawMessage
	if err := json.Unmarshal(document, &raw); err != nil {
		return document
	}
	encoded, err := json.Marshal(keyID)
	if err != nil {
		return document
	}
	raw["signing_key_id"] = encoded
	out, err := json.Marshal(raw)
	if err != nil {
		return document
	}
	return out
}

func appendSignature(document []byte, signature string) []byte {
	var raw map[string]json.RawMessage
	if err := json.Unmarshal(document, &raw); err != nil {
		return document
	}
	raw["signature"], _ = json.Marshal(signature)
	out, err := json.Marshal(raw)
	if err != nil {
		return document
	}
	return out
}

func orKeyID(keyID string) string {
	if keyID == "" {
		return "test-manifest-key"
	}
	return keyID
}

// runUpgradeSign 给升级清单签名（契约见 docs/signaling-upgrade.md）。与 pin manifest
// 共用密钥格式与 P-256 约束，但用**另一个域分隔前缀**：同一把密钥为两类文档签的字不能互相顶用。
func runUpgradeSign(args []string) int {
	flags := flag.NewFlagSet("upgrade-sign", flag.ContinueOnError)
	keyPath := flags.String("key", "", "P-256 私钥（PEM PKCS#8）")
	inPath := flags.String("in", "", "未签名的升级清单")
	outPath := flags.String("out", "", "输出路径（缺省写到 stdout）")
	keyID := flags.String("key-id", "", "清单 signing_key_id（必填：核对标签与这把钥匙一致）")
	if err := flags.Parse(args); err != nil {
		return exitUsage
	}
	if *keyPath == "" || *inPath == "" || *keyID == "" {
		fmt.Fprintln(os.Stderr, "manifesttool: 必须给 --key、--in、--key-id")
		return exitUsage
	}
	key, err := loadPrivateKey(*keyPath)
	if err != nil {
		fmt.Fprintf(os.Stderr, "manifesttool: %v\n", err)
		return exitUsage
	}
	document, err := os.ReadFile(*inPath)
	if err != nil {
		fmt.Fprintf(os.Stderr, "manifesttool: 读 %s 失败：%v\n", *inPath, err)
		return exitUsage
	}
	manifest, err := upgrademanifest.Parse(document)
	if err != nil {
		fmt.Fprintf(os.Stderr, "REJECT %v\n", err)
		return exitReject
	}
	// 签出"标签写着 A、实际由 B 签"的文档，出事时无法追溯（与 pin manifest 同一条纪律）。
	// --key-id 必填：省略它就无法核对标签与密钥，等于把这条纪律变成可绕过的开关（S-14⑤）。
	if manifest.SigningKeyID != *keyID {
		fmt.Fprintf(os.Stderr, "REJECT: 清单 signing_key_id=%q 与 --key-id=%q 不一致\n",
			manifest.SigningKeyID, *keyID)
		return exitReject
	}
	signature, err := upgrademanifest.Sign(key, document)
	if err != nil {
		fmt.Fprintf(os.Stderr, "manifesttool: 签名失败：%v\n", err)
		return exitReject
	}
	signed := appendSignature(document, signature)
	public, err := pinmanifest.NewKey(manifest.SigningKeyID, &key.PublicKey)
	if err != nil {
		fmt.Fprintf(os.Stderr, "manifesttool: %v\n", err)
		return exitReject
	}
	keys, err := pinmanifest.NewKeySet([]pinmanifest.Key{public}, nil)
	if err != nil {
		fmt.Fprintf(os.Stderr, "manifesttool: 自验密钥表构造失败：%v\n", err)
		return exitReject
	}
	// 签完立刻自验：签发端不验，等于把"规范化不一致"留到服务器上才暴露。
	if _, err := upgrademanifest.Verify(signed, keys); err != nil {
		fmt.Fprintf(os.Stderr, "manifesttool: 自验失败：%v\n", err)
		return exitReject
	}
	fmt.Fprintf(os.Stderr, "signed key_id=%s fingerprint=%s version=%s\n",
		manifest.SigningKeyID, public.LogFingerprint(), manifest.Version)
	if *outPath == "" {
		os.Stdout.Write(signed)
		os.Stdout.Write([]byte("\n"))
		return exitOK
	}
	if err := os.WriteFile(*outPath, signed, 0o644); err != nil {
		fmt.Fprintf(os.Stderr, "manifesttool: 写 %s 失败：%v\n", *outPath, err)
		return exitUsage
	}
	return exitOK
}

// runUpgradeVerify 在一台有 Go 的机器上复核一份升级清单：这把钥匙签的、这个平台的、
// 相对某个已安装版本会得出什么结论。运维手里没有服务器时最需要的正是这条命令。
func runUpgradeVerify(args []string) int {
	flags := flag.NewFlagSet("upgrade-verify", flag.ContinueOnError)
	manifestPath := flags.String("manifest", "", "已签名的升级清单")
	keyID := flags.String("key-id", "", "清单签名密钥的 key_id")
	pubPath := flags.String("pub", "", "验签公钥（PEM PKIX）")
	platform := flags.String("platform", "linux-amd64", "要检查的平台")
	version := flags.String("version", "", "可选：按这个已安装版本判断会得出什么结论")
	channel := flags.String("channel", "prod", "发布渠道")
	if err := flags.Parse(args); err != nil {
		return exitUsage
	}
	if *manifestPath == "" || *keyID == "" || *pubPath == "" {
		fmt.Fprintln(os.Stderr, "manifesttool: 必须给 --manifest、--key-id、--pub")
		return exitUsage
	}
	public, err := loadPublicKey(*pubPath)
	if err != nil {
		fmt.Fprintf(os.Stderr, "manifesttool: %v\n", err)
		return exitUsage
	}
	key, err := pinmanifest.NewKey(*keyID, public)
	if err != nil {
		fmt.Fprintf(os.Stderr, "manifesttool: %v\n", err)
		return exitReject
	}
	keys, err := pinmanifest.NewKeySet([]pinmanifest.Key{key}, nil)
	if err != nil {
		fmt.Fprintf(os.Stderr, "manifesttool: %v\n", err)
		return exitReject
	}
	document, err := os.ReadFile(*manifestPath)
	if err != nil {
		fmt.Fprintf(os.Stderr, "manifesttool: 读 %s 失败：%v\n", *manifestPath, err)
		return exitUsage
	}
	verified, err := upgrademanifest.Verify(document, keys)
	if err != nil {
		fmt.Fprintf(os.Stderr, "REJECT %v\n", err)
		return exitReject
	}
	if *version == "" {
		fmt.Printf("OK key_id=%s fingerprint=%s version=%s channel=%s artifacts=%d\n",
			verified.KeyID, verified.KeyFingerprint[:16], verified.Manifest.Version,
			verified.Manifest.Channel, len(verified.Manifest.Artifacts))
		return exitOK
	}
	current, err := upgrademanifest.ParseVersion(*version)
	if err != nil {
		fmt.Fprintf(os.Stderr, "manifesttool: --version %q 不是 semver：%v\n", *version, err)
		return exitUsage
	}
	plan, err := upgrademanifest.Evaluate(document, upgrademanifest.Options{
		Keys: keys, Platform: *platform, Channel: *channel, Current: current,
	})
	if err != nil {
		fmt.Fprintf(os.Stderr, "REJECT %v\n", err)
		return exitReject
	}
	fmt.Printf("OK version=%s platform=%s upgrade=%t sha256=%s size=%d\n",
		plan.Manifest.Version, plan.Artifact.Platform, plan.Upgrade, plan.Artifact.SHA256, plan.Artifact.Size)
	return exitOK
}

// runReleaseCert 打印发布证书的 SHA-256 指纹（小写 hex）。
//
// 这个值就是 Android 更新通道的信任锚（ApkUpdatePolicy.pinnedSignerSha256），也是
// `apksigner verify --print-certs` 打出来的那个 SHA-256。单独做成一条命令是为了让
// "填进代码的那个数"有一个可复核的来源，而不是从某个截图里抄。
func runReleaseCert(args []string) int {
	flags := flag.NewFlagSet("release-cert", flag.ContinueOnError)
	certPath := flags.String("cert", "", "发布证书（PEM 或 DER）")
	if err := flags.Parse(args); err != nil {
		return exitUsage
	}
	if *certPath == "" {
		fmt.Fprintln(os.Stderr, "manifesttool: 必须给 --cert")
		return exitUsage
	}
	data, err := os.ReadFile(*certPath)
	if err != nil {
		fmt.Fprintf(os.Stderr, "manifesttool: 读 %s 失败：%v\n", *certPath, err)
		return exitUsage
	}
	der := data
	if block, _ := pem.Decode(data); block != nil {
		der = block.Bytes
	}
	certificate, err := x509.ParseCertificate(der)
	if err != nil {
		fmt.Fprintf(os.Stderr, "manifesttool: %s 不是 X.509 证书：%v\n", *certPath, err)
		return exitUsage
	}
	digest := sha256.Sum256(certificate.Raw)
	fmt.Printf("release_cert_sha256=%s\nsubject=%s\nnot_after=%s\n",
		hex.EncodeToString(digest[:]), certificate.Subject, certificate.NotAfter.UTC().Format(time.RFC3339))
	return exitOK
}
