package upgradecmd

// `--apply --dry-run`（第五批，NYCD-162 收口）。
//
// 预演的价值全在"零副作用"这一条上：只要它偷偷下载一次、建一次 work 目录、写一次 journal，
// 它就不再是预演，而是一个"看起来人畜无害的真 --apply"。所以这里的断言不是"看日志没做事"，
// 而是**用带计数器的替身把四个副作用入口堵死**：Download / Runner（rename+restart）/ Health /
// 以及 WorkDir 落盘，任何一处被调用都会计数或留下文件。

import (
	"context"
	"encoding/json"
	"io"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"nycdesk/signaling/internal/upgradeapply"
	"nycdesk/signaling/internal/upgrademanifest"
)

type countingRunner struct{ calls int }

func (r *countingRunner) Run(context.Context, string, ...string) error {
	r.calls++
	return nil
}

type countingHealth struct{ calls int }

func (h *countingHealth) Signaling(context.Context) error { h.calls++; return nil }
func (h *countingHealth) Entry(context.Context) error     { h.calls++; return nil }
func (h *countingHealth) Relay(context.Context) error     { h.calls++; return nil }

func dryRunOptions(t *testing.T) (upgradeapply.Options, *int, *countingRunner, *countingHealth) {
	t.Helper()
	downloads := 0
	runner := &countingRunner{}
	health := &countingHealth{}
	workDir := filepath.Join(t.TempDir(), "upgrade")
	options := upgradeapply.Options{
		Version: upgrademanifest.Version{Major: 0, Minor: 5, Patch: 0},
		Files: []upgradeapply.File{
			{Name: "signaling-linux-0.5.0", Target: "/opt/nycdesk/signaling/bin/signaling-linux-amd64", Unit: "nycdesk-signaling"},
			{Name: "muxd-linux-0.5.0", Target: "/opt/nycdesk/muxd", Unit: "nycdesk-muxd"},
			{Name: "nycdesk-relay-linux-0.5.0", Target: "/usr/local/bin/nycdesk-relay", Unit: "nycdesk-relay"},
		},
		WorkDir: workDir,
		Download: func(context.Context, string) (io.ReadCloser, error) {
			downloads++
			return io.NopCloser(strings.NewReader("")), nil
		},
		Runner: runner,
		Health: health,
	}
	return options, &downloads, runner, health
}

// 四个副作用入口的调用计数必须全是 0，且 work 目录不能被创建出来。
func TestPreviewApplyTouchesNoApplyPorts(t *testing.T) {
	options, downloads, runner, health := dryRunOptions(t)
	preview := previewApply(options)

	if *downloads != 0 {
		t.Fatalf("预演不许下载产物，实际调用了 %d 次 Download", *downloads)
	}
	if runner.calls != 0 {
		t.Fatalf("预演不许执行 systemctl（重启/reload），实际 %d 次", runner.calls)
	}
	if health.calls != 0 {
		t.Fatalf("预演不许做健康检查，实际 %d 次", health.calls)
	}
	if _, err := os.Stat(options.WorkDir); !os.IsNotExist(err) {
		t.Fatalf("预演不许建 work 目录（journal 会落在这里），实际存在：%v", err)
	}
	if len(preview.Files) != 3 {
		t.Fatalf("预演应列出 3 个候选替换，实际 %d", len(preview.Files))
	}
	want := "nycdesk-signaling,nycdesk-muxd,nycdesk-relay"
	if got := strings.Join(preview.Units, ","); got != want {
		t.Fatalf("将重启的单元不对：%q，期望 %q", got, want)
	}
}

func TestPreviewApplyDeduplicatesUnitsAndSkipsEmpty(t *testing.T) {
	preview := previewApply(upgradeapply.Options{Files: []upgradeapply.File{
		{Name: "a", Target: "/a", Unit: "nycdesk-signaling"},
		{Name: "b", Target: "/b", Unit: "nycdesk-signaling"},
		{Name: "c", Target: "/c"},
	}})
	if got := strings.Join(preview.Units, ","); got != "nycdesk-signaling" {
		t.Fatalf("同一单元只报一次、空单元不报：%q", got)
	}
}

// --dry-run 单独用必须报用法错：不许静默退化成一次 --check（"我以为只是看一眼，结果装了"）。
func TestMainRefusesDryRunWithoutApply(t *testing.T) {
	install := t.TempDir()
	for _, args := range [][]string{
		{"--dry-run", "--install-dir", install, "--manifest", "m.json", "--key-id", "k"},
		{"--check", "--dry-run", "--install-dir", install, "--manifest", "m.json", "--key-id", "k"},
		{"--recover", "--dry-run", "--install-dir", install},
	} {
		if code := Main("nycdesk-upgrade", args); code != ExitUsage {
			t.Fatalf("%v：--dry-run 缺 --apply 必须返回 %d，实际 %d", args, ExitUsage, code)
		}
	}
	// 也没有偷偷建 work 目录。
	if _, err := os.Stat(filepath.Join(install, "upgrade")); !os.IsNotExist(err) {
		t.Fatalf("用法错误时不该有任何落盘：%v", err)
	}
}

func dryRunResult(t *testing.T) Result { return upgradeResult(t, "manifest.json") }

func captureStdout(t *testing.T, run func()) string {
	t.Helper()
	reader, writer, err := os.Pipe()
	if err != nil {
		t.Fatalf("建管道失败：%v", err)
	}
	saved := os.Stdout
	os.Stdout = writer
	done := make(chan string, 1)
	go func() {
		content, _ := io.ReadAll(reader)
		done <- string(content)
	}()
	run()
	os.Stdout = saved
	_ = writer.Close()
	return <-done
}

// 预演输出要能当报告读：本机版本、清单版本、每个候选替换（源→目标）、将重启的单元。
func TestReportDryRunTextListsPlan(t *testing.T) {
	result := dryRunResult(t)
	options, _, _, _ := dryRunOptions(t)
	preview := previewApply(options)

	out := captureStdout(t, func() { report(result, false, &preview) })
	for _, want := range []string{
		"current_version=0.4.0",
		"manifest_version=0.5.0",
		"upgrade_available=yes",
		"dry_run=yes",
		"would_replace=signaling-linux-0.5.0 -> /opt/nycdesk/signaling/bin/signaling-linux-amd64",
		"would_restart=nycdesk-signaling,nycdesk-muxd,nycdesk-relay",
	} {
		if !strings.Contains(out, want) {
			t.Fatalf("预演输出缺 %q：\n%s", want, out)
		}
	}
	// 不许出现"已经做了"的字样：那几个词只在真跑时才有。
	for _, forbidden := range []string{"applied=yes", "applied=no", "restarted="} {
		if strings.Contains(out, forbidden) {
			t.Fatalf("预演输出里出现了真跑的结论 %q：\n%s", forbidden, out)
		}
	}
}

func TestReportDryRunJSONCarriesPlan(t *testing.T) {
	result := dryRunResult(t)
	options, _, _, _ := dryRunOptions(t)
	preview := previewApply(options)

	out := captureStdout(t, func() { report(result, true, &preview) })
	var parsed struct {
		Current   string            `json:"current"`
		Version   string            `json:"version"`
		Upgrade   bool              `json:"upgrade_available"`
		DryRun    bool              `json:"dry_run"`
		Replace   []json.RawMessage `json:"would_replace"`
		Restart   []string          `json:"would_restart"`
		Component map[string]string `json:"components"`
	}
	if err := json.Unmarshal([]byte(out), &parsed); err != nil {
		t.Fatalf("预演的 --json 不是合法 JSON：%v\n%s", err, out)
	}
	if !parsed.DryRun || !parsed.Upgrade {
		t.Fatalf("JSON 必须标明 dry_run 且 upgrade_available：%s", out)
	}
	if parsed.Current != "0.4.0" || parsed.Version != "0.5.0" {
		t.Fatalf("JSON 的本机/清单版本不对：%s", out)
	}
	if len(parsed.Replace) != 3 || len(parsed.Restart) != 3 {
		t.Fatalf("JSON 的替换/重启清单不完整：%s", out)
	}
	if parsed.Component["signaling"] != "0.4.0" {
		t.Fatalf("JSON 缺本机组件版本：%s", out)
	}
}

// 不给 --json 时那一行仍是纯 JSON（脚本按行取），不受预演字段影响。
func TestReportCheckJSONUnchangedWithoutPreview(t *testing.T) {
	result := dryRunResult(t)
	out := captureStdout(t, func() { report(result, true, nil) })
	if strings.Contains(out, "dry_run") {
		t.Fatalf("非预演的 --json 不该出现预演字段：%s", out)
	}
	var parsed map[string]any
	if err := json.Unmarshal([]byte(out), &parsed); err != nil {
		t.Fatalf("--json 不是合法 JSON：%v\n%s", err, out)
	}
}
