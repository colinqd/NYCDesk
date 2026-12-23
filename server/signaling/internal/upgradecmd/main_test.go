package upgradecmd

import (
	"context"
	"crypto/ecdsa"
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"nycdesk/signaling/internal/upgradeapply"
	"nycdesk/signaling/internal/upgrademanifest"
	"nycdesk/signaling/internal/upgradetest"
)

const (
	testKeyID = "nycd-upgrade-test"
	shaA      = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
)

type fakeFetcher struct {
	doc []byte
	err error
}

func (f fakeFetcher) Fetch(context.Context, string) ([]byte, error) {
	return f.doc, f.err
}

type fakeProber struct {
	versions map[string]string
	err      error
}

func (p fakeProber) Version(_ context.Context, path string) (string, error) {
	if p.err != nil {
		return "", p.err
	}
	if version, ok := p.versions[path]; ok {
		return version, nil
	}
	return "", errors.New("no such file")
}

var testNow = time.Date(2026, 12, 7, 0, 0, 0, 0, time.UTC)

// signManifest 用给定内容签一份清单。平台/版本可调，sha256 是常量（--check 不下载产物）。
func signManifest(t *testing.T, key *ecdsa.PrivateKey, version, minFrom, platform string) []byte {
	t.Helper()
	body := map[string]any{
		"schema": 1, "channel": "prod", "version": version,
		"released_at": "2026-12-06T12:00:00Z", "min_from_version": minFrom,
		"signing_key_id": testKeyID,
		"artifacts": []map[string]any{{
			"platform": platform, "url": "https://signal.example.com/upgrade/server-" + version + ".tar.gz",
			"sha256": shaA, "size": 4096,
		}},
	}
	unsigned, err := json.Marshal(body)
	if err != nil {
		t.Fatalf("构造清单失败：%v", err)
	}
	return upgradetest.Signed(t, key, unsigned, upgrademanifest.Sign)
}

func checker(t *testing.T, key *ecdsa.PrivateKey, doc []byte, versions map[string]string) Checker {
	t.Helper()
	return Checker{
		Fetch: fakeFetcher{doc: doc},
		Probe: fakeProber{versions: versions},
		Keys:  upgradetest.KeySet(t, testKeyID, key, 0),
		Components: []Component{
			{Name: "signaling", Path: "/fake/signaling"},
			{Name: "muxd", Path: "/fake/muxd"},
			{Name: "relay", Path: "/fake/relay"},
		},
		Platform: "linux-amd64",
		Channel:  "prod",
		Now:      testNow,
	}
}

func uniform(version string) map[string]string {
	return map[string]string{"/fake/signaling": version, "/fake/muxd": version, "/fake/relay": version}
}

func upgradeResult(t *testing.T, manifestRef string) Result {
	t.Helper()
	key := upgradetest.Key(t)
	result, err := checker(t, key, signManifest(t, key, "0.5.0", "0.4.0", "linux-amd64"), uniform("0.4.0")).
		Run(context.Background(), manifestRef)
	if err != nil {
		t.Fatalf("检查应通过：%v", err)
	}
	return result
}

func TestCheckReportsUpgradeAvailable(t *testing.T) {
	result := upgradeResult(t, "https://signal.example.com/upgrade/manifest.json")
	if !result.Plan.Upgrade || result.Current.String() != "0.4.0" {
		t.Fatalf("结论不对：%+v", result)
	}
	if result.Plan.Artifact.SHA256 != shaA {
		t.Fatalf("产物摘要不对：%+v", result.Plan.Artifact)
	}
}

func TestCheckUpToDateIsNotAnUpgrade(t *testing.T) {
	key := upgradetest.Key(t)
	result, err := checker(t, key, signManifest(t, key, "0.5.0", "0.4.0", "linux-amd64"), uniform("0.5.0")).
		Run(context.Background(), "manifest.json")
	if err != nil || result.Plan.Upgrade {
		t.Fatalf("同版本应判已最新：plan=%+v err=%v", result.Plan, err)
	}
}

func TestCheckRefusesVersionRegression(t *testing.T) {
	key := upgradetest.Key(t)
	_, err := checker(t, key, signManifest(t, key, "0.4.0", "0.3.0", "linux-amd64"), uniform("0.5.0")).
		Run(context.Background(), "manifest.json")
	if !errors.Is(err, upgrademanifest.ErrVersionRegression) {
		t.Fatalf("必须拒绝回退：%v", err)
	}
	if classify(err) != ExitReject {
		t.Fatalf("版本回退必须归类为拒绝（3），实际 %d", classify(err))
	}
}

func TestCheckRefusesTamperedManifest(t *testing.T) {
	key := upgradetest.Key(t)
	doc := signManifest(t, key, "0.5.0", "0.4.0", "linux-amd64")
	// 改一个字节的 sha256（签名不动）：这正是"下载到被别人改过的清单"的样子。
	tampered := strings.Replace(string(doc), shaA, strings.Repeat("a", 63)+"b", 1)
	_, err := checker(t, key, []byte(tampered), uniform("0.4.0")).Run(context.Background(), "manifest.json")
	if !errors.Is(err, upgrademanifest.ErrBadSignature) {
		t.Fatalf("必须报签名失败：%v", err)
	}
	if classify(err) != ExitReject {
		t.Fatalf("签名失败必须归类为拒绝（3），实际 %d", classify(err))
	}
}

func TestCheckRefusesPlatformMismatch(t *testing.T) {
	key := upgradetest.Key(t)
	_, err := checker(t, key, signManifest(t, key, "0.5.0", "0.4.0", "android-arm64"), uniform("0.4.0")).
		Run(context.Background(), "manifest.json")
	if !errors.Is(err, upgrademanifest.ErrPlatform) {
		t.Fatalf("必须拒绝平台不匹配：%v", err)
	}
}

func TestCheckRefusesMixedOrUnversionedComponents(t *testing.T) {
	key := upgradetest.Key(t)
	doc := signManifest(t, key, "0.5.0", "0.4.0", "linux-amd64")

	mixed := uniform("0.4.0")
	mixed["/fake/muxd"] = "0.4.1"
	if _, err := checker(t, key, doc, mixed).Run(context.Background(), "manifest.json"); !errors.Is(err, ErrMixedVersions) {
		t.Fatalf("混合版本必须拒绝：%v", err)
	}

	// "dev" 是手工构建的默认值：比较它没有意义，必须拒绝而不是当成 0.0.0。
	if _, err := checker(t, key, doc, uniform("dev")).Run(context.Background(), "manifest.json"); !errors.Is(err, ErrUnversioned) {
		t.Fatalf("dev 版本必须拒绝：%v", err)
	}

	// 少一个组件（例如 relay 还没装）：不能拿剩下两个的版本继续判定。
	if _, err := checker(t, key, doc, map[string]string{"/fake/signaling": "0.4.0"}).
		Run(context.Background(), "manifest.json"); !errors.Is(err, ErrComponentUnreadable) {
		t.Fatalf("组件缺失必须拒绝：%v", err)
	}
}

func TestCheckSeparatesNetworkFromPolicy(t *testing.T) {
	key := upgradetest.Key(t)
	base := checker(t, key, nil, uniform("0.4.0"))
	base.Fetch = fakeFetcher{err: errors.New("dial tcp: connection refused")}
	_, err := base.Run(context.Background(), "https://signal.example.com/upgrade/manifest.json")
	if !errors.Is(err, ErrManifestUnreachable) {
		t.Fatalf("网络错误必须归类为 manifest_unreachable：%v", err)
	}
	if classify(err) != ExitFailure {
		t.Fatalf("网络错误必须是可重试档（1），实际 %d", classify(err))
	}
}

func TestPlatformOf(t *testing.T) {
	cases := map[[2]string]string{
		{"linux", "amd64"}:   "linux-amd64",
		{"linux", "arm64"}:   "linux-arm64",
		{"android", "arm64"}: "android-arm64",
		{"android", "arm"}:   "android-armv7",
	}
	for input, want := range cases {
		if got := platformOf(input[0], input[1]); got != want {
			t.Fatalf("platformOf(%v)=%q，期望 %q", input, got, want)
		}
	}
}

func TestClassifyApplySeparatesRollbackOutcomes(t *testing.T) {
	cases := []struct {
		err  error
		want int
	}{
		{fmt.Errorf("wrap: %w", upgradeapply.ErrRolledBack), ExitRolledBack},
		{fmt.Errorf("wrap: %w", upgradeapply.ErrRollbackFailed), ExitRollbackFailed},
		{fmt.Errorf("wrap: %w", upgradeapply.ErrManualRecovery), ExitRollbackFailed},
		{fmt.Errorf("wrap: %w", upgradeapply.ErrPendingUpgrade), ExitPending},
		{fmt.Errorf("wrap: %w", upgrademanifest.ErrBadSignature), ExitReject},
		{fmt.Errorf("wrap: %w", upgradeapply.ErrDownload), ExitFailure},
		// 产物包本身坏了：没换过文件 → 7；与"已回滚"的 4 必须分开。
		{fmt.Errorf("wrap: %w", upgradeapply.ErrUnpack), ExitBundle},
		{fmt.Errorf("wrap: %w", upgrademanifest.ErrBadSHA256), ExitBundle},
	}
	for _, item := range cases {
		if got := classifyApply(item.err); got != item.want {
			t.Fatalf("%v：期望 %d，实际 %d", item.err, item.want, got)
		}
	}
}

// 半升级态必须在拉清单之前就被拦住：此时清单说什么都不重要。
func TestMainRefusesPendingUpgrade(t *testing.T) {
	install := t.TempDir()
	work := filepath.Join(install, "upgrade")
	if err := os.MkdirAll(work, 0o755); err != nil {
		t.Fatal(err)
	}
	record := `{"version":"0.5.0","phase":"swapped","files":[],"units":[]}`
	if err := os.WriteFile(filepath.Join(work, "journal.json"), []byte(record), 0o644); err != nil {
		t.Fatal(err)
	}
	// --apply --dry-run 也必须先被半升级态拦住：预演不许绕过"上次没走完"这件事
	// （它会去读 journal 判断，但绝不改写它）。
	for _, mode := range [][]string{
		{"--check"},
		{"--apply", "--dry-run"},
	} {
		// --apply 会在读 journal 之前先建 https 客户端，所以这里得给一个能用的信任锚
		// （证书内容不重要：半升级态在取清单之前就退出）。
		args := append(append([]string{}, mode...), "--install-dir", install,
			"--manifest", "unused.json", "--key-id", "ignored", "--ca", foreignCA(t))
		if code := Main("nycdesk-upgrade", args); code != ExitPending {
			t.Fatalf("%v：有半升级态必须返回 %d，实际 %d", mode, ExitPending, code)
		}
	}
}

// S-09：--allow-downgrade 是假开关，已删除；再传它必须按未知参数拒绝（退出码 2）。
func TestMainRejectsRemovedAllowDowngradeFlag(t *testing.T) {
	if code := Main("nycdesk-upgrade", []string{"--check", "--allow-downgrade"}); code != ExitUsage {
		t.Fatalf("--allow-downgrade 已删除，应返回用法错 %d，实际 %d", ExitUsage, code)
	}
}

// 终态 journal（上次成功）不该挡住新的检查。
func TestMainIgnoresHealthyJournal(t *testing.T) {
	install := t.TempDir()
	work := filepath.Join(install, "upgrade")
	if err := os.MkdirAll(work, 0o755); err != nil {
		t.Fatal(err)
	}
	record := `{"version":"0.5.0","phase":"healthy","files":[],"units":[]}`
	if err := os.WriteFile(filepath.Join(work, "journal.json"), []byte(record), 0o644); err != nil {
		t.Fatal(err)
	}
	// 清单与公钥都不存在：应当走到"公钥不可用"（拒绝），而不是被 pending 挡住。
	code := Main("nycdesk-upgrade", []string{
		"--check", "--install-dir", install,
		"--manifest", filepath.Join(install, "missing.json"),
		"--key-id", "ignored", "--pub", filepath.Join(install, "missing.pem"),
	})
	if code != ExitReject {
		t.Fatalf("终态 journal 不应被当成 pending（期望 %d），实际 %d", ExitReject, code)
	}
}
