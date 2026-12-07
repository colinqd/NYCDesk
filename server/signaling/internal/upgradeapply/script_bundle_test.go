package upgradeapply

// 生产者 × 消费者：打包脚本与解包器必须一起测（2026-12-07 生产 `--apply` 失败）。
//
// `build-upgrade-bundle.sh` 用 `cd stage && sha256sum bin/* > SHA256SUMS` 生成包内清单；
// `sha256sum` 的**二进制模式**（MSYS/Windows 的默认）在文件名前加 `*`：
//
//	a19bf775…ccb *bin/muxd-linux-amd64
//
// 第一版解析器按 `strings.Fields` 取第二段，于是 `*bin/muxd-linux-amd64` 被当成字面文件名，
// 查不到就报"SHA256SUMS 提到它，但包里没有它"。而当时的用例里 SHA256SUMS 是**手写**的
// （`<hex>  ./bin/x`，文本模式、带 `./`），所以两边各自全绿 —— 单测证明不了接缝。
//
// 这组用例的规矩：SHA256SUMS **一律由真的 sha256sum 生成**（找不到就明说 skip），
// 再从它打个与脚本同构的 tarball 跑完整 Apply。

import (
	"archive/tar"
	"bytes"
	"compress/gzip"
	"context"
	"errors"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"
)

// newContents 是"包里的新二进制"内容；apply_test.go 与这里共用同一份，避免两处各写一遍后漂移。
func newContents() map[string][]byte {
	return map[string][]byte{
		"signaling-linux-amd64":     []byte("new-signaling\n"),
		"muxd-linux-amd64":          []byte("new-muxd\n"),
		"nycdesk-relay-linux-amd64": []byte("new-relay\n"),
	}
}

// scriptSums 用**真的** sha256sum 生成 SHA256SUMS，与打包脚本逐字一致（同一条命令、同样的文件名）。
// 返回错误时调用方 skip：没有 sha256sum 的机器上无法证明这件事，写死不等于验证。
func scriptSums(t *testing.T, dir string, names []string) (string, error) {
	t.Helper()
	tool, err := exec.LookPath("sha256sum")
	if err != nil {
		return "", err
	}
	args := make([]string, 0, len(names))
	for _, name := range names {
		args = append(args, filepath.Join("bin", name))
	}
	command := exec.Command(tool, args...)
	command.Dir = dir
	output, err := command.Output()
	if err != nil {
		return "", fmt.Errorf("sha256sum 失败：%w", err)
	}
	return string(output), nil
}

// scriptBundle 打一个与 build-upgrade-bundle.sh 同构的 tarball：
// bin/<三个二进制>（内容来自 contents）+ 真 sha256sum 生成的 SHA256SUMS + VERSION。
func scriptBundle(t *testing.T, contents map[string][]byte) []byte {
	t.Helper()
	stage := t.TempDir()
	bin := filepath.Join(stage, "bin")
	if err := os.MkdirAll(bin, 0o755); err != nil {
		t.Fatalf("建目录失败：%v", err)
	}
	names := make([]string, 0, len(contents))
	for name, body := range contents {
		names = append(names, name)
		if err := os.WriteFile(filepath.Join(bin, name), body, 0o755); err != nil {
			t.Fatalf("写 %s 失败：%v", name, err)
		}
	}
	sums, err := scriptSums(t, stage, names)
	if err != nil {
		t.Skipf("本机没有可用的 sha256sum，无法证明「生产者 × 消费者」这条接缝：%v", err)
	}
	if err := os.WriteFile(filepath.Join(stage, "SHA256SUMS"), []byte(sums), 0o644); err != nil {
		t.Fatalf("写 SHA256SUMS 失败：%v", err)
	}
	if err := os.WriteFile(filepath.Join(stage, "VERSION"), []byte("app_version=0.4.1\n"), 0o644); err != nil {
		t.Fatalf("写 VERSION 失败：%v", err)
	}
	return tarStage(t, stage)
}

// tarStage 把 stage 目录打成 tar.gz（成员名与脚本的 `-C stage bin SHA256SUMS VERSION` 一致）。
func tarStage(t *testing.T, stage string) []byte {
	t.Helper()
	var buffer bytes.Buffer
	gzipWriter := gzip.NewWriter(&buffer)
	tarWriter := tar.NewWriter(gzipWriter)
	entries := []string{"bin", "SHA256SUMS", "VERSION"}
	var walk func(rel string) error
	walk = func(rel string) error {
		full := filepath.Join(stage, filepath.FromSlash(rel))
		info, err := os.Stat(full)
		if err != nil {
			return err
		}
		if info.IsDir() {
			if err := tarWriter.WriteHeader(&tar.Header{
				Name: rel + "/", Mode: 0o755, Typeflag: tar.TypeDir,
			}); err != nil {
				return err
			}
			children, err := os.ReadDir(full)
			if err != nil {
				return err
			}
			for _, child := range children {
				if err := walk(rel + "/" + child.Name()); err != nil {
					return err
				}
			}
			return nil
		}
		data, err := os.ReadFile(full)
		if err != nil {
			return err
		}
		if err := tarWriter.WriteHeader(&tar.Header{
			Name: rel, Mode: 0o755, Size: int64(len(data)), Typeflag: tar.TypeReg,
		}); err != nil {
			return err
		}
		_, err = tarWriter.Write(data)
		return err
	}
	for _, entry := range entries {
		if err := walk(entry); err != nil {
			t.Fatalf("打包失败：%v", err)
		}
	}
	if err := tarWriter.Close(); err != nil {
		t.Fatalf("关闭 tar 失败：%v", err)
	}
	if err := gzipWriter.Close(); err != nil {
		t.Fatalf("关闭 gzip 失败：%v", err)
	}
	return buffer.Bytes()
}

// sumsEntry 必须同时收两种格式；`*` 与 `./` 都只是前缀，不是文件名的一部分。
func TestSumsEntryAcceptsBothSha256SumModes(t *testing.T) {
	digest := strings.Repeat("a", 64)
	cases := map[string]string{
		digest + "  bin/muxd-linux-amd64":   "bin/muxd-linux-amd64", // 文本模式
		digest + " *bin/muxd-linux-amd64":   "bin/muxd-linux-amd64", // 二进制模式（MSYS/Windows）
		digest + "  ./bin/muxd-linux-amd64": "bin/muxd-linux-amd64", // 带 ./ 前缀
		digest + "\t*bin/muxd-linux-amd64":  "bin/muxd-linux-amd64", // tab 分隔
		digest + " *bin/muxd-linux-amd64\r": "bin/muxd-linux-amd64", // CRLF
		digest + " *./bin/muxd-linux-amd64": "bin/muxd-linux-amd64", // 两种前缀叠加
	}
	for line, want := range cases {
		gotDigest, gotName, ok := sumsEntry(line)
		if !ok || gotName != want || gotDigest != digest {
			t.Fatalf("%q：得到 digest=%q name=%q ok=%v，期望 name=%q", line, gotDigest, gotName, ok, want)
		}
	}
	for _, bad := range []string{"", "# 注释", "not-a-digest  bin/x", digest, digest + "  "} {
		if _, _, ok := sumsEntry(bad); ok {
			t.Fatalf("%q 不该被当成条目", bad)
		}
	}
}

// 真 sha256sum 的输出必须能被 verifySumsFile 认下来（这是生产上翻车的那一步）。
func TestVerifySumsFileAcceptsRealSha256SumOutput(t *testing.T) {
	dir := t.TempDir()
	bin := filepath.Join(dir, "bin")
	if err := os.MkdirAll(bin, 0o755); err != nil {
		t.Fatal(err)
	}
	bodies := map[string][]byte{"muxd-linux-amd64": []byte("muxd\n"), "signaling-linux-amd64": []byte("sig\n")}
	actual := map[string]string{}
	names := make([]string, 0, len(bodies))
	for name, body := range bodies {
		if err := os.WriteFile(filepath.Join(bin, name), body, 0o755); err != nil {
			t.Fatal(err)
		}
		actual["bin/"+name] = sha256Hex(body)
		names = append(names, name)
	}
	sums, err := scriptSums(t, dir, names)
	if err != nil {
		t.Skipf("本机没有可用的 sha256sum：%v", err)
	}
	sumsPath := filepath.Join(dir, "SHA256SUMS")
	if err := os.WriteFile(sumsPath, []byte(sums), 0o644); err != nil {
		t.Fatal(err)
	}
	if err := verifySumsFile(sumsPath, actual); err != nil {
		t.Fatalf("真 sha256sum 生成的清单必须能核对通过，实际：%v\n清单内容：\n%s", err, sums)
	}
	// 反向：内容对但摘要错，必须报出来（否则这个"能通过"是空断言）。
	broken := map[string]string{"bin/muxd-linux-amd64": sha256Hex([]byte("tampered"))}
	if err := verifySumsFile(sumsPath, broken); err == nil {
		t.Fatal("摘要不一致必须报错")
	}
}

// 端到端：脚本同构的真 tarball（真 sha256sum 清单）→ 假 install dir + 假 systemctl 跑完 Apply。
func TestApplySucceedsWithScriptGeneratedBundle(t *testing.T) {
	f := newFixture(t)
	f.archive = scriptBundle(t, newContents())
	runner := &fakeRunner{}
	result, err := Apply(context.Background(), f.options(t, runner, &fakeHealth{}))
	if err != nil {
		t.Fatalf("由打包脚本同构产物驱动的升级必须成功，实际：%v", err)
	}
	if len(result.Replaced) != 3 || len(result.Restarted) != 3 {
		t.Fatalf("替换/重启数量不对：%+v", result)
	}
	for _, file := range f.files {
		if got := f.content(t, file.Name); !strings.HasPrefix(got, "new-") {
			t.Fatalf("%s 没换成新内容：%q", file.Name, got)
		}
	}
	record, present, err := Inspect(f.work)
	if err != nil || !present || record.Phase != phaseHealthy {
		t.Fatalf("journal 应为 healthy：present=%v phase=%s err=%v", present, record.Phase, err)
	}
	if _, err := os.Stat(filepath.Join(f.work, "staging-"+f.options(t, runner, &fakeHealth{}).Version.String())); !os.IsNotExist(err) {
		t.Fatalf("成功路径应清掉 staging：%v", err)
	}
}

// 预检失败（包里少一个 SHA256SUMS 提到的成员）→ 不许换文件、不许重启、不留半升级态外观。
func TestApplyBundleFailureLeavesInstalledBinariesUntouched(t *testing.T) {
	f := newFixture(t)
	// 先打一个正常的脚本同构包，再把 SHA256SUMS 改成"多提一个包里没有的成员"。
	broken := scriptBundle(t, newContents())
	broken = appendMissingEntry(t, broken, "bin/ghost-linux-amd64")
	f.archive = broken

	runner := &fakeRunner{}
	_, err := Apply(context.Background(), f.options(t, runner, &fakeHealth{}))
	if err == nil {
		t.Fatal("包里缺成员时必须失败")
	}
	if !errors.Is(err, ErrUnpack) {
		t.Fatalf("应当是 ErrUnpack，实际 %v", err)
	}
	if len(runner.calls) != 0 {
		t.Fatalf("还没换文件就失败时不许碰任何单元，实际调用了 %v", runner.calls)
	}
	for _, file := range f.files {
		if got := f.content(t, file.Name); !strings.HasPrefix(got, "old-") {
			t.Fatalf("%s 被改动了：%q", file.Name, got)
		}
	}
	if _, present, _ := Inspect(f.work); present {
		t.Fatal("预检失败不该写 journal")
	}
	if _, err := os.Stat(f.work); !os.IsNotExist(err) {
		t.Fatalf("预检失败应把自建的空 work 目录一起删掉，实际：%v", err)
	}
}

// appendMissingEntry 往包内 SHA256SUMS 追加一条指向不存在成员的记录，然后重新打包。
func appendMissingEntry(t *testing.T, archive []byte, name string) []byte {
	t.Helper()
	stage := t.TempDir()
	if err := unpackVerified(writeTemp(t, archive), stage); err != nil {
		// 这里不能用 unpackVerified（它会因为清单缺成员而失败），改为手工解包：
		// 直接用 tar 读出来写盘，保留原始 SHA256SUMS。
		if extractErr := extractForTest(t, archive, stage); extractErr != nil {
			t.Fatalf("解包失败：%v（另一路：%v）", extractErr, err)
		}
	}
	sumsPath := filepath.Join(stage, "SHA256SUMS")
	content, err := os.ReadFile(sumsPath)
	if err != nil {
		t.Fatalf("读 SHA256SUMS 失败：%v", err)
	}
	extra := fmt.Sprintf("%s  *%s\n", strings.Repeat("b", 64), name)
	if err := os.WriteFile(sumsPath, append(content, []byte(extra)...), 0o644); err != nil {
		t.Fatalf("写 SHA256SUMS 失败：%v", err)
	}
	return tarStage(t, stage)
}

// extractForTest 只负责把 tar 里的文件摊到目录（不做摘要核对）。
func extractForTest(t *testing.T, archive []byte, dest string) error {
	t.Helper()
	reader, err := gzip.NewReader(bytes.NewReader(archive))
	if err != nil {
		return err
	}
	defer reader.Close()
	tarReader := tar.NewReader(reader)
	for {
		header, err := tarReader.Next()
		if errors.Is(err, io.EOF) {
			return nil
		}
		if err != nil {
			return err
		}
		if header.Typeflag != tar.TypeReg {
			continue
		}
		target := filepath.Join(dest, filepath.FromSlash(header.Name))
		if err := os.MkdirAll(filepath.Dir(target), 0o755); err != nil {
			return err
		}
		data := make([]byte, header.Size)
		if _, err := io.ReadFull(tarReader, data); err != nil {
			return err
		}
		if err := os.WriteFile(target, data, 0o755); err != nil {
			return err
		}
	}
}
