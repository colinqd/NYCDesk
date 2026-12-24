package upgradeapply

import (
	"archive/tar"
	"bytes"
	"compress/gzip"
	"context"
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"fmt"
	"io"
	"net"
	"os"
	"path/filepath"
	"sort"
	"strings"
	"testing"
	"time"

	"nycdesk/signaling/internal/upgrademanifest"
)

type fakeRunner struct {
	calls []string
	// fail 匹配的单元**只失败一次**：这样"升级重启失败 → 回滚重启成功"能被测到，
	// 而"回滚时同一个单元还是起不来"由 TestApplyReportsRollbackFailure 覆盖。
	fail     string
	failedOn map[string]bool
}

func (f *fakeRunner) Run(_ context.Context, name string, args ...string) error {
	line := name + " " + strings.Join(args, " ")
	f.calls = append(f.calls, line)
	if f.fail != "" && strings.Contains(line, f.fail) {
		if f.failedOn == nil {
			f.failedOn = map[string]bool{}
		}
		if !f.failedOn[f.fail] {
			f.failedOn[f.fail] = true
			return fmt.Errorf("unit %s failed", f.fail)
		}
	}
	return nil
}

type fakeHealth struct {
	signalingErr error
	entryErr     error
	relayErr     error
	// relayFails > 0 时前 relayFails 次 Relay 调用失败（用来区分"升级后不健康但回滚后健康"
	// 与"回滚后仍然不健康"两种结局）。
	relayFails int
	relayCalls int
}

func (f *fakeHealth) Signaling(context.Context) error { return f.signalingErr }
func (f *fakeHealth) Entry(context.Context) error     { return f.entryErr }
func (f *fakeHealth) Relay(context.Context) error {
	f.relayCalls++
	if f.relayFails > 0 && f.relayCalls <= f.relayFails {
		return f.relayErr
	}
	return nil
}

// makeArchive 打一个与发布脚本同构的 tarball：bin/<name> + SHA256SUMS。
func makeArchive(t *testing.T, files map[string][]byte) []byte {
	t.Helper()
	var buffer bytes.Buffer
	gzipWriter := gzip.NewWriter(&buffer)
	tarWriter := tar.NewWriter(gzipWriter)
	sums := &bytes.Buffer{}
	names := make([]string, 0, len(files))
	for name := range files {
		names = append(names, name)
	}
	sort.Strings(names)
	for _, name := range names {
		body := files[name]
		if err := tarWriter.WriteHeader(&tar.Header{
			Name: "bin/" + name, Mode: 0o755, Size: int64(len(body)), Typeflag: tar.TypeReg,
		}); err != nil {
			t.Fatalf("写 tar 头失败：%v", err)
		}
		if _, err := tarWriter.Write(body); err != nil {
			t.Fatalf("写 tar 体失败：%v", err)
		}
		digest := sha256.Sum256(body)
		fmt.Fprintf(sums, "%s  ./bin/%s\n", hex.EncodeToString(digest[:]), name)
	}
	if err := tarWriter.WriteHeader(&tar.Header{
		Name: "SHA256SUMS", Mode: 0o644, Size: int64(sums.Len()), Typeflag: tar.TypeReg,
	}); err != nil {
		t.Fatalf("写摘要文件头失败：%v", err)
	}
	if _, err := tarWriter.Write(sums.Bytes()); err != nil {
		t.Fatalf("写摘要文件失败：%v", err)
	}
	return finishArchive(t, tarWriter, gzipWriter, &buffer)
}

// fixture 一套临时安装目录：三个二进制 + 假的 install-dir。
type fixture struct {
	root    string
	install string
	work    string
	files   []File
	archive []byte
	current map[string]string
}

func newFixture(t *testing.T) *fixture {
	t.Helper()
	root := t.TempDir()
	install := filepath.Join(root, "signaling")
	bin := filepath.Join(install, "bin")
	if err := os.MkdirAll(bin, 0o755); err != nil {
		t.Fatalf("建目录失败：%v", err)
	}
	current := map[string]string{
		"signaling-linux-amd64":     "old-signaling\n",
		"muxd-linux-amd64":          "old-muxd\n",
		"nycdesk-relay-linux-amd64": "old-relay\n",
	}
	files := []File{
		{Name: "signaling-linux-amd64", Target: filepath.Join(bin, "signaling-linux-amd64"), Unit: "nycdesk-signaling"},
		{Name: "muxd-linux-amd64", Target: filepath.Join(bin, "muxd-linux-amd64"), Unit: "nycdesk-muxd"},
		{Name: "nycdesk-relay-linux-amd64", Target: filepath.Join(root, "nycdesk-relay"), Unit: "nycdesk-relay"},
	}
	for _, file := range files {
		if err := os.WriteFile(file.Target, []byte(current[file.Name]), 0o755); err != nil {
			t.Fatalf("写旧二进制失败：%v", err)
		}
	}
	newContent := newContents()
	return &fixture{
		root: root, install: install, work: filepath.Join(install, "upgrade"),
		files: files, archive: makeArchive(t, newContent), current: current,
	}
}

func (f *fixture) artifact(t *testing.T) upgrademanifest.Artifact {
	t.Helper()
	digest := sha256.Sum256(f.archive)
	return upgrademanifest.Artifact{
		Platform: "linux-amd64",
		URL:      "https://signal.example.com/upgrade/server.tar.gz",
		SHA256:   hex.EncodeToString(digest[:]),
		Size:     int64(len(f.archive)),
	}
}

func (f *fixture) options(t *testing.T, runner Runner, health Health) Options {
	t.Helper()
	version, err := upgrademanifest.ParseVersion("0.5.0")
	if err != nil {
		t.Fatalf("解析版本失败：%v", err)
	}
	return Options{
		Version: version, Artifact: f.artifact(t), Files: f.files, WorkDir: f.work,
		Download: func(context.Context, string) (io.ReadCloser, error) {
			return io.NopCloser(bytes.NewReader(f.archive)), nil
		},
		Runner: runner, Health: health,
	}
}

func (f *fixture) content(t *testing.T, name string) string {
	t.Helper()
	for _, file := range f.files {
		if file.Name == name {
			data, err := os.ReadFile(file.Target)
			if err != nil {
				t.Fatalf("读 %s 失败：%v", name, err)
			}
			return string(data)
		}
	}
	t.Fatalf("未知文件 %s", name)
	return ""
}

// requireAllPrefixed 断言线上三个文件当前内容都以 prefix 开头。
// 「校验失败 / 预检失败 / 回滚都必须把文件留在原样」是 8 条用例共同的终点；
// 各写一遍会让口径分叉（一处写 old-、一处写 new-，两边都绿，但断言的不是一件事）。
func (f *fixture) requireAllPrefixed(t *testing.T, prefix string) {
	t.Helper()
	for _, file := range f.files {
		if got := f.content(t, file.Name); !strings.HasPrefix(got, prefix) {
			t.Fatalf("%s 当前内容不是 %s*：%q", file.Name, prefix, got)
		}
	}
}

// applyAndRequireHealthy 跑一次升级并断言成功终态：三个文件换新、三个单元重启、journal 落到 healthy。
// 合成包与脚本同构包两条入口的差别只在包怎么造，终点必须是同一份断言。
func (f *fixture) applyAndRequireHealthy(t *testing.T, runner *fakeRunner) Result {
	t.Helper()
	result, err := Apply(context.Background(), f.options(t, runner, &fakeHealth{}))
	if err != nil {
		t.Fatalf("升级应成功：%v", err)
	}
	if len(result.Replaced) != 3 || len(result.Restarted) != 3 {
		t.Fatalf("替换/重启数量不对：%+v", result)
	}
	f.requireAllPrefixed(t, "new-")
	record, present, err := Inspect(f.work)
	if err != nil || !present || record.Phase != phaseHealthy {
		t.Fatalf("journal 应为 healthy：present=%v phase=%s err=%v", present, record.Phase, err)
	}
	return result
}

// finishArchive 收尾 tar/gzip 并交回字节：合成包与脚本同构包两条打包路径共用这一步，
// 少写一遍就少一处「忘了 Close，读端看到截断包」的机会。
func finishArchive(t *testing.T, tarWriter *tar.Writer, gzipWriter *gzip.Writer, buffer *bytes.Buffer) []byte {
	t.Helper()
	if err := tarWriter.Close(); err != nil {
		t.Fatalf("关闭 tar 失败：%v", err)
	}
	if err := gzipWriter.Close(); err != nil {
		t.Fatalf("关闭 gzip 失败：%v", err)
	}
	return buffer.Bytes()
}

func TestApplyReplacesAndRestarts(t *testing.T) {
	f := newFixture(t)
	runner := &fakeRunner{}
	f.applyAndRequireHealthy(t, runner)
	if len(runner.calls) != 3 || !strings.Contains(runner.calls[0], "systemctl restart") {
		t.Fatalf("重启命令不对：%v", runner.calls)
	}
}

func TestApplyIsIdempotentWhenContentMatches(t *testing.T) {
	f := newFixture(t)
	// 把线上内容改成与包内一致：同一版本重跑不该重启任何单元。
	unpack := t.TempDir()
	if err := unpackVerified(writeTemp(t, f.archive), unpack); err != nil {
		t.Fatalf("解包失败：%v", err)
	}
	for _, file := range f.files {
		data, err := os.ReadFile(filepath.Join(unpack, "bin", file.Name))
		if err != nil {
			t.Fatalf("读包内文件失败：%v", err)
		}
		if err := os.WriteFile(file.Target, data, 0o755); err != nil {
			t.Fatalf("覆盖线上文件失败：%v", err)
		}
	}
	runner := &fakeRunner{}
	result, err := Apply(context.Background(), f.options(t, runner, &fakeHealth{}))
	if err != nil {
		t.Fatalf("重跑应成功：%v", err)
	}
	if !result.NoChanges || len(runner.calls) != 0 {
		t.Fatalf("内容一致时不该替换或重启：%+v calls=%v", result, runner.calls)
	}
}

func writeTemp(t *testing.T, data []byte) string {
	t.Helper()
	path := filepath.Join(t.TempDir(), "artifact.tar.gz")
	if err := os.WriteFile(path, data, 0o644); err != nil {
		t.Fatalf("写临时包失败：%v", err)
	}
	return path
}

func TestApplyRefusesBadChecksumBeforeTouchingAnything(t *testing.T) {
	f := newFixture(t)
	opts := f.options(t, &fakeRunner{}, &fakeHealth{})
	opts.Artifact.SHA256 = strings.Repeat("0", 64)
	_, err := Apply(context.Background(), opts)
	if !errors.Is(err, upgrademanifest.ErrBadSHA256) {
		t.Fatalf("必须报 bad_sha256：%v", err)
	}
	f.requireAllPrefixed(t, "old-")
	if _, present, _ := Inspect(f.work); present {
		t.Fatal("校验失败不该留下 journal（那是「有升级在路上」的信号）")
	}
}

func TestApplyRollsBackWhenRenameFails(t *testing.T) {
	f := newFixture(t)
	calls := 0
	opts := f.options(t, &fakeRunner{}, &fakeHealth{})
	realRename := os.Rename
	opts.Rename = func(oldPath, newPath string) error {
		calls++
		// 第 3 次 rename = 第二个文件"放入新文件"的那一步。
		if calls == 3 {
			return errors.New("模拟 rename 失败")
		}
		return realRename(oldPath, newPath)
	}
	_, err := Apply(context.Background(), opts)
	if !errors.Is(err, ErrRolledBack) {
		t.Fatalf("必须报已回滚：%v", err)
	}
	f.requireAllPrefixed(t, "old-")
}

func TestApplyRollsBackWhenRestartFails(t *testing.T) {
	f := newFixture(t)
	runner := &fakeRunner{fail: "nycdesk-muxd"}
	_, err := Apply(context.Background(), f.options(t, runner, &fakeHealth{}))
	if !errors.Is(err, ErrRolledBack) {
		t.Fatalf("重启失败必须回滚：%v", err)
	}
	f.requireAllPrefixed(t, "old-")
}

func TestApplyRollsBackWhenHealthFails(t *testing.T) {
	f := newFixture(t)
	runner := &fakeRunner{}
	_, err := Apply(context.Background(), f.options(t, runner, &fakeHealth{relayErr: errors.New("relay 不应答"), relayFails: 1}))
	if !errors.Is(err, ErrRolledBack) {
		t.Fatalf("健康检查失败必须回滚：%v", err)
	}
	f.requireAllPrefixed(t, "old-")
	// 回滚也要重启一次旧版本：只把文件换回去、不重启，跑着的还是新进程。
	if len(runner.calls) != 6 {
		t.Fatalf("应重启两次（升级一次 + 回滚一次），实际：%v", runner.calls)
	}
}

func TestApplyReportsUnhealthyAfterRollback(t *testing.T) {
	f := newFixture(t)
	// 回滚后仍然不健康：文件已经换回旧版，但服务站不起来 —— 这必须报"需要人工"，
	// 而不是"已回滚"（后者会让运维以为故障自己好了）。
	health := &fakeHealth{relayErr: errors.New("relay 不应答"), relayFails: 1 << 20}
	_, err := Apply(context.Background(), f.options(t, &fakeRunner{}, health))
	if !errors.Is(err, ErrRollbackFailed) {
		t.Fatalf("回滚后不健康必须报 ErrRollbackFailed：%v", err)
	}
	f.requireAllPrefixed(t, "old-")
}

func TestApplyReportsRollbackFailure(t *testing.T) {
	f := newFixture(t)
	health := &fakeHealth{relayErr: errors.New("relay 不应答"), relayFails: 1}
	opts := f.options(t, &fakeRunner{}, health)
	realRename := os.Rename
	calls := 0
	opts.Rename = func(oldPath, newPath string) error {
		calls++
		// 前 6 次是"备份 + 放入"三个文件；再往后的第一次 rename 就是回滚。
		if calls == 7 {
			return errors.New("模拟回滚 rename 失败")
		}
		return realRename(oldPath, newPath)
	}
	_, err := Apply(context.Background(), opts)
	if !errors.Is(err, ErrRollbackFailed) {
		t.Fatalf("回滚失败必须有独立错误：%v", err)
	}
	record, present, _ := Inspect(f.work)
	if !present || record.Phase != phaseRollbackFailed {
		t.Fatalf("journal 必须留下 rollback_failed：%+v", record)
	}
}

func TestApplyRefusesPendingUpgrade(t *testing.T) {
	f := newFixture(t)
	if err := os.MkdirAll(f.work, 0o755); err != nil {
		t.Fatal(err)
	}
	if err := writeJournal(f.options(t, &fakeRunner{}, &fakeHealth{}), Journal{
		Version: "0.5.0", Phase: phaseSwapped,
	}); err != nil {
		t.Fatal(err)
	}
	_, err := Apply(context.Background(), f.options(t, &fakeRunner{}, &fakeHealth{}))
	if !errors.Is(err, ErrPendingUpgrade) {
		t.Fatalf("半升级态必须拒绝继续：%v", err)
	}
}

func TestRecoverRestoresHalfSwappedState(t *testing.T) {
	f := newFixture(t)
	opts := f.options(t, &fakeRunner{}, &fakeHealth{})
	// 造一个"旧文件已经被挪走、新的还没放进来"的现场（崩溃窗口）。
	backup := filepath.Join(f.work, "rollback", "0.5.0")
	if err := os.MkdirAll(backup, 0o755); err != nil {
		t.Fatal(err)
	}
	record := Journal{Version: "0.5.0", Phase: phaseSwapping}
	for _, file := range f.files {
		if err := os.Rename(file.Target, filepath.Join(backup, file.Name)); err != nil {
			t.Fatal(err)
		}
		record.Files = append(record.Files, journalFile{
			Name: file.Name, Target: file.Target, Backup: filepath.Join(backup, file.Name),
			Unit: file.Unit, Swapped: false,
		})
	}
	if err := writeJournal(opts, record); err != nil {
		t.Fatal(err)
	}
	if err := Recover(context.Background(), opts); err != nil {
		t.Fatalf("恢复应成功：%v", err)
	}
	f.requireAllPrefixed(t, "old-")
	record, _, _ = Inspect(f.work)
	if record.Phase != phaseRolledBack {
		t.Fatalf("恢复后 journal 应为 rolled_back：%s", record.Phase)
	}
}

// S-10：下载读取上限 = 清单 Size+1，超长响应体在落盘前就被截住。
func TestDownloadRejectsOversizedBody(t *testing.T) {
	f := newFixture(t)
	opts := f.options(t, &fakeRunner{}, &fakeHealth{})
	oversized := append(append([]byte{}, f.archive...), []byte("extra")...)
	opts.Download = func(context.Context, string) (io.ReadCloser, error) {
		return io.NopCloser(bytes.NewReader(oversized)), nil
	}
	dest := filepath.Join(t.TempDir(), "artifact.tar.gz")
	err := downloadVerified(context.Background(), opts, opts.Artifact.URL, dest)
	if !errors.Is(err, upgrademanifest.ErrSizeMismatch) {
		t.Fatalf("超长响应体必须报 ErrSizeMismatch，实际 %v", err)
	}
	info, statErr := os.Stat(dest)
	if statErr != nil {
		t.Fatalf("stat 失败：%v", statErr)
	}
	if info.Size() > opts.Artifact.Size+1 {
		t.Fatalf("下载落盘 %d 字节，超过上限 %d", info.Size(), opts.Artifact.Size+1)
	}
}

// S-10：解包的单成员与累计上限必须挡住 gzip 炸弹。
func TestUnpackRejectsOversizedMemberAndTotal(t *testing.T) {
	archive := makeArchive(t, map[string][]byte{"signaling-linux-amd64": bytes.Repeat([]byte("a"), 2048)})
	if err := unpackVerifiedWithLimits(writeTemp(t, archive), t.TempDir(), 1024, 1<<20); !errors.Is(err, ErrUnpack) {
		t.Fatalf("单成员超限必须报 ErrUnpack，实际 %v", err)
	}
	archive = makeArchive(t, map[string][]byte{
		"signaling-linux-amd64": bytes.Repeat([]byte("a"), 600),
		"muxd-linux-amd64":      bytes.Repeat([]byte("b"), 600),
	})
	if err := unpackVerifiedWithLimits(writeTemp(t, archive), t.TempDir(), 1024, 1000); !errors.Is(err, ErrUnpack) {
		t.Fatalf("累计解压超限必须报 ErrUnpack，实际 %v", err)
	}
}

func TestUnpackRejectsTraversalAndBadSums(t *testing.T) {
	archive := makeArchive(t, map[string][]byte{"signaling-linux-amd64": []byte("x")})
	dest := t.TempDir()
	if err := unpackVerified(writeTemp(t, archive), dest); err != nil {
		t.Fatalf("正常包应能解：%v", err)
	}

	// 路径逃逸：条目名带 ../
	var buffer bytes.Buffer
	gzipWriter := gzip.NewWriter(&buffer)
	tarWriter := tar.NewWriter(gzipWriter)
	body := []byte("evil")
	_ = tarWriter.WriteHeader(&tar.Header{Name: "../evil", Mode: 0o755, Size: int64(len(body)), Typeflag: tar.TypeReg})
	_, _ = tarWriter.Write(body)
	_ = tarWriter.Close()
	_ = gzipWriter.Close()
	if err := unpackVerified(writeTemp(t, buffer.Bytes()), t.TempDir()); !errors.Is(err, ErrUnpack) {
		t.Fatalf("路径逃逸必须拒绝：%v", err)
	}

	// 包内摘要与 SHA256SUMS 不符。
	archive = makeArchive(t, map[string][]byte{"signaling-linux-amd64": []byte("x")})
	tampered := bytes.Replace(archive, []byte("x"), []byte("y"), 1)
	if err := unpackVerified(writeTemp(t, tampered), t.TempDir()); !errors.Is(err, ErrUnpack) {
		t.Fatalf("包内摘要不符必须拒绝：%v", err)
	}
}

// S-15③：ProbeHealth.Timeout 必须真正生效（client() 与 dialOnce 的 deadline 都吃它），
// 否则配置项只是装饰。
func TestProbeHealthTimeoutIsEffective(t *testing.T) {
	probe := ProbeHealth{Timeout: 50 * time.Millisecond}
	if got := probe.client().Timeout; got != 50*time.Millisecond {
		t.Fatalf("HTTP client 超时 = %s，期望 50ms", got)
	}
	listener, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatalf("监听失败：%v", err)
	}
	defer listener.Close()
	go func() {
		conn, acceptErr := listener.Accept()
		if acceptErr != nil {
			return
		}
		defer conn.Close()
		time.Sleep(2 * time.Second) // 收到连接后不说话，模拟僵死服务
	}()
	probe.RelayAddr = listener.Addr().String()
	start := time.Now()
	if err := probe.Relay(context.Background()); err == nil {
		t.Fatal("僵死服务不应通过 Relay 探针")
	}
	if elapsed := time.Since(start); elapsed > time.Second {
		t.Fatalf("Relay 探针用了 %s（期望受 Timeout=50ms 约束，而不是固定 5s）", elapsed)
	}
}
