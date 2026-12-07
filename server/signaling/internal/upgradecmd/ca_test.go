package upgradecmd

// 私有 PKI 的信任锚（NYCD-162 第三轮缺陷 2）。
//
// 线上实测：更新机用的是自签 CA，`--check` 用系统根，于是每次检查都是
// `x509: certificate signed by unknown authority` + exit 1 —— 脚本据此判定"网络故障"
// 并退避重试，永远重试不到成功。所以 --ca 是必需的，而且必须真的只认它。
//
// 这里的核心断言是"错 CA 必须被拒"：只证明"对 CA 能通"的话，一个设置 RootCAs 但
// 同时又回落系统根的实现（InsecureSkipVerify、或把系统池并进 RootCAs）也会全绿。

import (
	"context"
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/pem"
	"errors"
	"math/big"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"testing"
	"time"

	"nycdesk/signaling/internal/upgradetest"
)

// writePEM 把证书写成 PEM 文件（CA 文件就是这个形状）。
func writePEM(t *testing.T, dir, name string, blocks ...*pem.Block) string {
	t.Helper()
	path := filepath.Join(dir, name)
	var out []byte
	for _, block := range blocks {
		out = append(out, pem.EncodeToMemory(block)...)
	}
	if err := os.WriteFile(path, out, 0o644); err != nil {
		t.Fatalf("写 %s 失败：%v", name, err)
	}
	return path
}

// foreignCA 造一张**与更新机无关**的自签 CA：用它当 --ca 必须验不过。
func foreignCA(t *testing.T) string {
	t.Helper()
	key, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatalf("生成密钥失败：%v", err)
	}
	template := &x509.Certificate{
		SerialNumber:          big.NewInt(424242),
		Subject:               pkix.Name{CommonName: "not-the-update-host"},
		NotBefore:             time.Now().Add(-time.Hour),
		NotAfter:              time.Now().Add(24 * time.Hour),
		KeyUsage:              x509.KeyUsageCertSign | x509.KeyUsageDigitalSignature,
		BasicConstraintsValid: true,
		IsCA:                  true,
	}
	raw, err := x509.CreateCertificate(rand.Reader, template, template, &key.PublicKey, key)
	if err != nil {
		t.Fatalf("自签 CA 失败：%v", err)
	}
	return writePEM(t, t.TempDir(), "wrong-ca.pem", &pem.Block{Type: "CERTIFICATE", Bytes: raw})
}

// serverCA 把 httptest 自签证书（含 127.0.0.1 SAN）写成 PEM：这就是"对的 CA"。
func serverCA(t *testing.T, server *httptest.Server) string {
	t.Helper()
	leaf := server.Certificate()
	if leaf == nil {
		t.Fatal("httptest TLS 服务端没有证书")
	}
	return writePEM(t, t.TempDir(), "ca.pem", &pem.Block{Type: "CERTIFICATE", Bytes: leaf.Raw})
}

func TestTLSClientTrustsConfiguredCA(t *testing.T) {
	server := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		_, _ = w.Write([]byte(`{"ok":1}`))
	}))
	defer server.Close()
	client, err := newTLSClient(serverCA(t, server), 5*time.Second)
	if err != nil {
		t.Fatalf("用正确 CA 构造客户端不该失败：%v", err)
	}
	response, err := client.Get(server.URL)
	if err != nil {
		t.Fatalf("拿对的信任锚必须能通：%v", err)
	}
	response.Body.Close()
}

func TestTLSClientRejectsUnknownCA(t *testing.T) {
	server := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, _ *http.Request) {
		_, _ = w.Write([]byte("this must never be served"))
	}))
	defer server.Close()
	client, err := newTLSClient(foreignCA(t), 5*time.Second)
	if err != nil {
		t.Fatalf("构造客户端不该失败：%v", err)
	}
	response, err := client.Get(server.URL)
	if err == nil {
		response.Body.Close()
		t.Fatal("错 CA 必须被拒：能连上说明信任锚没生效（系统根或 InsecureSkipVerify 在放行）")
	}
	var unknown x509.UnknownAuthorityError
	if !errors.As(err, &unknown) {
		t.Fatalf("应当是 unknown authority，实际 %v", err)
	}
}

func TestTLSClientRejectsUnusableCA(t *testing.T) {
	dir := t.TempDir()
	junk := filepath.Join(dir, "junk.pem")
	if err := os.WriteFile(junk, []byte("not a pem at all"), 0o644); err != nil {
		t.Fatal(err)
	}
	cases := map[string]string{
		"不存在":  filepath.Join(dir, "missing.pem"),
		"不是证书": junk,
	}
	for name, path := range cases {
		_, err := newTLSClient(path, time.Second)
		if !errors.Is(err, ErrCABundle) {
			t.Fatalf("%s 的 CA 文件必须报 ErrCABundle，实际 %v", name, err)
		}
		if got := classify(err); got != ExitReject {
			t.Fatalf("%s：信任锚不可用必须归类为拒绝（3），实际 %d", name, got)
		}
	}
}

// 空 --ca 是"用系统根"：对着 httptest 的自签证书必须失败 —— 证明默认并没有偷偷放行。
func TestTLSClientEmptyCAUsesSystemRootsOnly(t *testing.T) {
	server := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, _ *http.Request) {}))
	defer server.Close()
	client, err := newTLSClient("", 5*time.Second)
	if err != nil {
		t.Fatalf("空 CA 不该构造失败：%v", err)
	}
	response, err := client.Get(server.URL)
	if err == nil {
		response.Body.Close()
		t.Fatal("系统根不认识自签证书，这次请求必须失败")
	}
}

// 端到端一段：整条 --check 的取回都走私有 PKI 的 TLS 连接（不是只有客户端啧啧能用）。
func TestCheckFetchesManifestOverPrivatePKI(t *testing.T) {
	key := upgradetest.Key(t)
	doc := signManifest(t, key, "0.5.0", "0.4.0", "linux-amd64")
	server := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path != "/upgrade/manifest.json" {
			http.NotFound(w, r)
			return
		}
		w.Header().Set("Cache-Control", "no-store")
		_, _ = w.Write(doc)
	}))
	defer server.Close()
	client, err := newTLSClient(serverCA(t, server), 5*time.Second)
	if err != nil {
		t.Fatalf("构造客户端失败：%v", err)
	}
	checked := checker(t, key, nil, uniform("0.4.0"))
	checked.Fetch = HTTPSFetcher{Client: &netHTTPClient{Client: client}}
	result, err := checked.Run(context.Background(), server.URL+"/upgrade/manifest.json")
	if err != nil {
		t.Fatalf("私有 PKI 下检查必须通过：%v", err)
	}
	if !result.Plan.Upgrade {
		t.Fatalf("应当判定可升级：%+v", result.Plan)
	}

	// 同一份清单换成错 CA：必须在取回这一步就失败，且归类为"可重试"（网络/信任类），
	// 而不是"清单坏了"。
	checked.Fetch = HTTPSFetcher{Client: &netHTTPClient{Client: mustClient(t, foreignCA(t))}}
	_, err = checked.Run(context.Background(), server.URL+"/upgrade/manifest.json")
	if !errors.Is(err, ErrManifestUnreachable) {
		t.Fatalf("错 CA 应当被归为 manifest_unreachable，实际 %v", err)
	}
	if got := classify(err); got != ExitFailure {
		t.Fatalf("取回失败应是可重试档（1），实际 %d", got)
	}
}

func mustClient(t *testing.T, caPath string) *http.Client {
	t.Helper()
	client, err := newTLSClient(caPath, 5*time.Second)
	if err != nil {
		t.Fatalf("构造客户端失败：%v", err)
	}
	return client
}

// Main 层的守卫：https 清单 + 缺 --ca 必须在发请求之前就拒绝（退出码 3）。
// 这条是缺陷 2 的直接回归：修复前这里会走到系统根，报未知 CA 并退 1。
func TestMainRefusesUnusableCAForHTTPSManifest(t *testing.T) {
	install := t.TempDir()
	key := upgradetest.Key(t)
	pub, err := x509.MarshalPKIXPublicKey(&key.PublicKey)
	if err != nil {
		t.Fatalf("序列化公钥失败：%v", err)
	}
	pubPath := writePEM(t, install, "upgrade-pub.pem", &pem.Block{Type: "PUBLIC KEY", Bytes: pub})
	code := Main("nycdesk-upgrade", []string{
		"--check", "--install-dir", install,
		"--manifest", "https://127.0.0.1:1/upgrade/manifest.json",
		"--key-id", testKeyID, "--pub", pubPath,
		"--ca", filepath.Join(install, "missing-ca.pem"),
	})
	if code != ExitReject {
		t.Fatalf("缺信任锚必须返回 %d，实际 %d", ExitReject, code)
	}
}

// 离线看本机路径清单时，--ca 不存在不该制造假红（那条路径根本不建 TLS 连接）。
func TestMainIgnoresCAForLocalManifest(t *testing.T) {
	install := t.TempDir()
	key := upgradetest.Key(t)
	pub, err := x509.MarshalPKIXPublicKey(&key.PublicKey)
	if err != nil {
		t.Fatalf("序列化公钥失败：%v", err)
	}
	pubPath := writePEM(t, install, "upgrade-pub.pem", &pem.Block{Type: "PUBLIC KEY", Bytes: pub})
	// 清单路径不存在：走到"取回失败"（1）就说明已经越过了信任锚这一关。
	code := Main("nycdesk-upgrade", []string{
		"--check", "--install-dir", install,
		"--manifest", filepath.Join(install, "missing.json"),
		"--key-id", testKeyID, "--pub", pubPath,
		"--ca", filepath.Join(install, "missing-ca.pem"),
	})
	if code != ExitFailure {
		t.Fatalf("本机路径清单不该被 --ca 挡住（期望 %d），实际 %d", ExitFailure, code)
	}
}
