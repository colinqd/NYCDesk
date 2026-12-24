package main

import (
	"os"
	"path/filepath"
	"strings"
	"testing"
)

// S-14⑤：gen-key 不得静默覆盖已存在的私钥文件（覆盖 = 直接毁掉生产签名私钥）。
func TestGenKeyRefusesToOverwriteExistingKey(t *testing.T) {
	path := filepath.Join(t.TempDir(), "existing.key")
	const sentinel = "do-not-overwrite"
	if err := os.WriteFile(path, []byte(sentinel), 0o600); err != nil {
		t.Fatalf("写哨兵文件失败：%v", err)
	}
	if code := runGenKey([]string{"--out", path}); code != exitUsage {
		t.Fatalf("已存在的私钥文件必须被拒（exitUsage=%d），实际 %d", exitUsage, code)
	}
	content, err := os.ReadFile(path)
	if err != nil {
		t.Fatalf("读回文件失败：%v", err)
	}
	if string(content) != sentinel {
		t.Fatalf("已存在的私钥文件被覆盖了：%q", string(content))
	}
}

func writeUpgradeManifest(t *testing.T, keyID string) string {
	t.Helper()
	path := filepath.Join(t.TempDir(), "manifest.unsigned.json")
	body := `{"schema":1,"channel":"prod","version":"0.5.0","released_at":"2026-12-06T12:00:00Z",` +
		`"min_from_version":"0.4.0","signing_key_id":"` + keyID + `","artifacts":[{"platform":"linux-amd64",` +
		`"url":"https://signal.example.com/upgrade/x.tar.gz","sha256":"` + strings.Repeat("ab", 32) + `","size":4096}]}`
	if err := os.WriteFile(path, []byte(body), 0o600); err != nil {
		t.Fatalf("写清单失败：%v", err)
	}
	return path
}

func genTestKey(t *testing.T) string {
	t.Helper()
	path := filepath.Join(t.TempDir(), "upgrade.key")
	if code := runGenKey([]string{"--out", path}); code != exitOK {
		t.Fatalf("生成测试私钥失败：%d", code)
	}
	return path
}

// S-14⑤：upgrade-sign 必须显式给 --key-id，否则「标签写着 A、实际由 B 签」无从核对。
func TestUpgradeSignRequiresKeyID(t *testing.T) {
	keyPath := genTestKey(t)
	manifestPath := writeUpgradeManifest(t, "nycd-upgrade-test")
	if code := runUpgradeSign([]string{"--key", keyPath, "--in", manifestPath}); code != exitUsage {
		t.Fatalf("缺 --key-id 必须按用法错拒绝（%d），实际 %d", exitUsage, code)
	}
}

// S-14⑤：--key-id 与清单 signing_key_id 不一致必须拒绝签发。
func TestUpgradeSignRejectsKeyIDMismatch(t *testing.T) {
	keyPath := genTestKey(t)
	manifestPath := writeUpgradeManifest(t, "nycd-upgrade-test")
	code := runUpgradeSign([]string{"--key", keyPath, "--in", manifestPath, "--key-id", "nycd-upgrade-other"})
	if code != exitReject {
		t.Fatalf("key-id 不一致必须拒绝（%d），实际 %d", exitReject, code)
	}
}

// 正对照：--key-id 一致时能签出带 signature 的清单。
func TestUpgradeSignAcceptsMatchingKeyID(t *testing.T) {
	keyPath := genTestKey(t)
	manifestPath := writeUpgradeManifest(t, "nycd-upgrade-test")
	outPath := filepath.Join(t.TempDir(), "manifest.json")
	code := runUpgradeSign([]string{"--key", keyPath, "--in", manifestPath, "--key-id", "nycd-upgrade-test", "--out", outPath})
	if code != exitOK {
		t.Fatalf("key-id 一致应签发成功（%d），实际 %d", exitOK, code)
	}
	signed, err := os.ReadFile(outPath)
	if err != nil {
		t.Fatalf("读签名结果失败：%v", err)
	}
	if !strings.Contains(string(signed), `"signature"`) {
		t.Fatalf("签名结果缺 signature 字段：%s", string(signed))
	}
}
