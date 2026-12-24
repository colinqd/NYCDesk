// Package upgradeapply 是 `nycdesk-upgrade --apply` 的事务核心：下载 → 校验 → 原子替换
// → 重启单元 → 健康检查 → 失败整批回滚。
//
// 为什么把这件事做成「事务」而不是一串命令：升级会在几秒内处于「一半新一半旧」的状态，
// 而信令/入口/中继是互相依赖的三个进程。中途断电、被 kill、健康检查不过，都会留下
// 一个**看起来在跑**的混合版本。所以每一步都先写 journal，再动文件；重启之后必须
// 用协议层探针确认新进程真的活着，而不是只看 `systemctl is-active`。
//
// 依赖（执行命令 / 健康探针 / rename）全部注入：五类失败路径必须在临时目录里能复现，
// 而不是"在线上撞一次才知道"。
package upgradeapply

import (
	"archive/tar"
	"bufio"
	"compress/gzip"
	"context"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"os"
	"path"
	"path/filepath"
	"sort"
	"strings"
	"time"

	"nycdesk/signaling/internal/upgrademanifest"
)

// 失败分类。它们是退出码的依据：网络可重试、校验拒绝、已回滚、回滚失败必须能分开。
var (
	ErrPendingUpgrade   = errors.New("upgradeapply: 有未完成的升级（journal 不是终态）")
	ErrDownload         = errors.New("upgradeapply: 下载失败")
	ErrUnpack           = errors.New("upgradeapply: 解包失败")
	ErrSwap             = errors.New("upgradeapply: 替换二进制失败")
	ErrRestart          = errors.New("upgradeapply: 重启单元失败")
	ErrHealth           = errors.New("upgradeapply: 升级后健康检查失败")
	ErrRolledBack       = errors.New("upgradeapply: 升级失败，已回滚到旧版本")
	ErrRollbackFailed   = errors.New("upgradeapply: 升级失败，回滚也失败（需要人工）")
	ErrManualRecovery   = errors.New("upgradeapply: 半升级态只能人工处理（journal 记录不完整）")
	ErrNothingToRecover = errors.New("upgradeapply: 没有需要恢复的升级")
)

// journalPhase 是 journal 的状态机。只有 Healthy / RolledBack 是终态。
// Phase 是 journal 的状态机取值；导出成字符串是为了让 --check 能直接打印。
type phase string

const (
	phaseStaging        = "staging"         // 已下载/校验，尚未动二进制
	phaseSwapping       = "swapping"        // 正在逐个 rename（最危险的窗口）
	phaseSwapped        = "swapped"         // 二进制已换完，尚未重启
	phaseRestarted      = "restarted"       // 已重启，尚未做健康检查
	phaseHealthy        = "healthy"         // 终态：成功
	phaseRolledBack     = "rolled_back"     // 终态：已回滚
	phaseRollbackFailed = "rollback_failed" // 需要人工
)

// File 一个要替换的文件。Unit 是它所属的 systemd 单元（空 = 不需要重启）。
type File struct {
	Name   string // 产物里的文件名（tarball 内 basename）
	Target string // 线上路径
	Unit   string
}

// Options 一次升级的全部输入。
type Options struct {
	Version  upgrademanifest.Version
	Artifact upgrademanifest.Artifact
	Files    []File
	WorkDir  string // <install-dir>/upgrade

	Download func(ctx context.Context, url string) (io.ReadCloser, error)
	Runner   Runner
	Health   Health
	Now      func() time.Time
	// HealthTimeout 是升级后等待三个探针全部通过的上限；0 表示只查一次（测试用）。
	HealthTimeout time.Duration

	// Rename/Remove 默认为 os.Rename/os.Remove。测试注入失败点用。
	Rename func(oldPath, newPath string) error
	Remove func(path string) error
}

// Runner 执行 systemctl（或测试里的假实现）。
type Runner interface {
	Run(ctx context.Context, name string, args ...string) error
}

// Health 是升级后的协议层探针。三件事各自回答"这个进程真的在接受连接吗"。
type Health interface {
	Signaling(ctx context.Context) error
	Entry(ctx context.Context) error
	Relay(ctx context.Context) error
}

// Result 一次 Apply 的结果。
type Result struct {
	Replaced  []string
	Restarted []string
	// NoChanges 为新旧内容完全一致（幂等：同一版本重跑不重启任何东西）。
	NoChanges bool
}

// journal 落盘记录。它必须能在"进程被杀"之后回答两个问题：
// 哪些文件已经被换掉、旧文件放在哪里。
// Journal 是落盘记录（导出：--check 要读 Version/Phase 报给运维）。
type Journal struct {
	Version   string        `json:"version"`
	Phase     string        `json:"phase"`
	Files     []journalFile `json:"files"`
	Units     []string      `json:"units"`
	UpdatedAt string        `json:"updated_at"`
}

type journalFile struct {
	Name   string `json:"name"`
	Target string `json:"target"`
	Backup string `json:"backup"`
	Unit   string `json:"unit"`
	// Swapped 表示"新的已经就位、旧的已在 Backup"；false 且 Backup 存在表示
	// "旧的被挪走了但新的还没到位"（崩溃发生在两次 rename 之间）。
	Swapped bool `json:"swapped"`
	Skip    bool `json:"skip"`
}

func (o Options) now() time.Time {
	if o.Now != nil {
		return o.Now()
	}
	return time.Now()
}

func (o Options) rename() func(string, string) error {
	if o.Rename != nil {
		return o.Rename
	}
	return os.Rename
}

func (o Options) remove() func(string) error {
	if o.Remove != nil {
		return o.Remove
	}
	return os.Remove
}

func (o Options) journalPath() string { return filepath.Join(o.WorkDir, "journal.json") }

// cleanupPreflight 收尾"还没动任何线上文件"的失败路径。
func cleanupPreflight(opts Options, workDirExisted bool) {
	cleanupDir(opts, opts.stagingDir())
	if !workDirExisted {
		_ = os.Remove(opts.WorkDir)
	}
}

func (o Options) stagingDir() string {
	return filepath.Join(o.WorkDir, "staging-"+o.Version.String())
}

func (o Options) rollbackDir() string { return filepath.Join(o.WorkDir, "rollback") }

// Inspect 回答"有没有半升级态"，不修改任何东西（--check 用）。
func Inspect(workDir string) (Journal, bool, error) {
	data, err := os.ReadFile(filepath.Join(workDir, "journal.json"))
	if errors.Is(err, os.ErrNotExist) {
		return Journal{}, false, nil
	}
	if err != nil {
		return Journal{}, false, err
	}
	var record Journal
	if err := json.Unmarshal(data, &record); err != nil {
		return Journal{}, true, fmt.Errorf("%w: journal 解析失败：%v", ErrManualRecovery, err)
	}
	return record, true, nil
}

func writeJournal(opts Options, record Journal) error {
	if err := os.MkdirAll(opts.WorkDir, 0o755); err != nil {
		return err
	}
	record.UpdatedAt = opts.now().UTC().Format(time.RFC3339)
	data, err := json.MarshalIndent(record, "", "  ")
	if err != nil {
		return err
	}
	tmp := opts.journalPath() + ".tmp"
	if err := os.WriteFile(tmp, data, 0o644); err != nil {
		return err
	}
	return os.Rename(tmp, opts.journalPath())
}

// Apply 执行整批升级。任何失败都会尝试整批回滚，并把结果写进 journal。
func Apply(ctx context.Context, opts Options) (Result, error) {
	if existing, present, err := Inspect(opts.WorkDir); err != nil {
		return Result{}, err
	} else if present && !isTerminal(existing.Phase) {
		return Result{}, fmt.Errorf("%w: version=%s phase=%s（先跑 --recover）",
			ErrPendingUpgrade, existing.Version, existing.Phase)
	}
	if opts.Download == nil || opts.Runner == nil || opts.Health == nil {
		return Result{}, fmt.Errorf("upgradeapply: 缺少 Download/Runner/Health")
	}
	// 预检阶段（下载/解包/包内摘要）失败时，把**自己刚建出来的**空 work 目录一起删掉：
	// 生产上第一次失败留下了一个 root 所有的空 /opt/nycdesk/signaling/upgrade/，
	// 运维看不出它是不是半升级态。journal 还没写，所以删掉是安全的（os.Remove 只删空目录）。
	workDirExisted := true
	if _, statErr := os.Stat(opts.WorkDir); statErr != nil {
		workDirExisted = false
	}
	if err := os.MkdirAll(opts.stagingDir(), 0o755); err != nil {
		return Result{}, err
	}
	staging := opts.stagingDir()
	archive := filepath.Join(staging, "artifact.tar.gz")

	// 1) 下载并按清单校验（size 先于 sha256）。
	if err := downloadVerified(ctx, opts, opts.Artifact.URL, archive); err != nil {
		cleanupPreflight(opts, workDirExisted)
		return Result{}, err
	}
	// 2) 解包并逐个核对包内 SHA256SUMS —— 清单的摘要只覆盖 tarball 本身，
	//    包内逐个文件的摘要由 tar 内的 SHA256SUMS 负责。
	unpacked := filepath.Join(staging, "unpacked")
	if err := os.MkdirAll(unpacked, 0o755); err != nil {
		return Result{}, err
	}
	if err := unpackVerified(archive, unpacked); err != nil {
		cleanupPreflight(opts, workDirExisted)
		return Result{}, err
	}

	// 3) 计划：内容没变的文件不替换、不重启（幂等重跑不该断会话）。
	record := Journal{Version: opts.Version.String(), Phase: phaseStaging}
	for _, file := range opts.Files {
		staged := filepath.Join(unpacked, "bin", file.Name)
		entry := journalFile{Name: file.Name, Target: file.Target, Unit: file.Unit,
			Backup: filepath.Join(opts.rollbackDir(), opts.Version.String(), file.Name)}
		same, err := sameContent(staged, file.Target)
		if err != nil {
			cleanupPreflight(opts, workDirExisted)
			return Result{}, err
		}
		entry.Skip = same
		record.Files = append(record.Files, entry)
	}
	if err := writeJournal(opts, record); err != nil {
		return Result{}, err
	}

	var result Result
	for index := range record.Files {
		entry := &record.Files[index]
		if entry.Skip {
			continue
		}
		staged := filepath.Join(unpacked, "bin", entry.Name)
		if err := os.MkdirAll(filepath.Dir(entry.Backup), 0o755); err != nil {
			return rollbackAfter(opts, record, fmt.Errorf("%w: %v", ErrSwap, err))
		}
		// 先把旧文件挪进 rollback 目录：这两次 rename 之间是唯一的"目标可能不存在"窗口，
		// journal 在每次 rename 之后落盘，所以崩溃后 Recover 能判断到底走到哪一步。
		if err := opts.rename()(entry.Target, entry.Backup); err != nil {
			return rollbackAfter(opts, record, fmt.Errorf("%w: 备份 %s：%v", ErrSwap, entry.Target, err))
		}
		record.Phase = phaseSwapping
		if err := writeJournal(opts, record); err != nil {
			return rollbackAfter(opts, record, err)
		}
		if err := opts.rename()(staged, entry.Target); err != nil {
			return rollbackAfter(opts, record, fmt.Errorf("%w: 放入 %s：%v", ErrSwap, entry.Target, err))
		}
		entry.Swapped = true
		result.Replaced = append(result.Replaced, entry.Name)
		if err := writeJournal(opts, record); err != nil {
			return rollbackAfter(opts, record, err)
		}
	}
	record.Phase = phaseSwapped
	if err := writeJournal(opts, record); err != nil {
		return rollbackAfter(opts, record, err)
	}
	if len(result.Replaced) == 0 {
		record.Phase = phaseHealthy
		if err := writeJournal(opts, record); err != nil {
			return Result{}, err
		}
		cleanupDir(opts, staging)
		return Result{NoChanges: true}, nil
	}

	// 4) 只重启真的换过文件的单元。
	units := changedUnits(record)
	record.Units = units
	if err := restartAll(ctx, opts.Runner, units); err != nil {
		return rollbackAfter(opts, record, fmt.Errorf("%w: %v", ErrRestart, err))
	}
	result.Restarted = units
	record.Phase = phaseRestarted
	if err := writeJournal(opts, record); err != nil {
		return rollbackAfter(opts, record, err)
	}

	// 5) 协议层健康检查。`systemctl is-active` 只说明进程没退出，不说明它在服务。
	if err := WaitHealthy(ctx, opts.Health, opts.HealthTimeout); err != nil {
		return rollbackAfter(opts, record, fmt.Errorf("%w: %v", ErrHealth, err))
	}
	record.Phase = phaseHealthy
	if err := writeJournal(opts, record); err != nil {
		return Result{}, err
	}
	cleanupDir(opts, staging)
	pruneRollback(opts, record)
	return result, nil
}

// rollbackAfter 把整批恢复到旧版本并重启旧版本，然后返回带 RolledBack/RollbackFailed 的错误。
func rollbackAfter(opts Options, record Journal, cause error) (Result, error) {
	if err := rollbackFiles(opts, &record); err != nil {
		record.Phase = phaseRollbackFailed
		_ = writeJournal(opts, record)
		return Result{}, fmt.Errorf("%w（回滚失败：%v；起因：%v）", ErrRollbackFailed, err, cause)
	}
	record.Phase = phaseRolledBack
	_ = writeJournal(opts, record)
	units := changedUnits(record)
	if err := restartAll(context.Background(), opts.Runner, units); err != nil {
		return Result{}, fmt.Errorf("%w（回滚后重启失败：%v；起因：%v）", ErrRollbackFailed, err, cause)
	}
	if err := WaitHealthy(context.Background(), opts.Health, opts.HealthTimeout); err != nil {
		return Result{}, fmt.Errorf("%w（回滚后健康检查失败：%v；起因：%v）", ErrRollbackFailed, err, cause)
	}
	return Result{}, fmt.Errorf("%w: %v", ErrRolledBack, cause)
}

// rollbackFiles 逐个把旧文件放回原位。它必须对"已换过"和"只挪走了一半"两种形态都成立。
func rollbackFiles(opts Options, record *Journal) error {
	var firstErr error
	// 倒序恢复：最后的替换最先撤销，语义上更接近"回到替换前那一瞬间"。
	for index := len(record.Files) - 1; index >= 0; index-- {
		entry := &record.Files[index]
		if entry.Skip {
			continue
		}
		backupExists := fileExists(entry.Backup)
		targetExists := fileExists(entry.Target)
		switch {
		case !backupExists && !targetExists:
			if firstErr == nil {
				firstErr = fmt.Errorf("%s 既没有旧文件也没有新文件", entry.Target)
			}
		case !backupExists:
			// 旧文件从没被挪过（崩溃发生在第一次 rename 之前）：什么都不用做。
			continue
		case entry.Swapped && targetExists:
			// 新文件已就位：先把它挪到失败目录，再把旧文件放回去。
			failed := filepath.Join(opts.WorkDir, "failed-"+opts.Version.String())
			if err := os.MkdirAll(failed, 0o755); err != nil && firstErr == nil {
				firstErr = err
			}
			if err := opts.rename()(entry.Target, filepath.Join(failed, entry.Name)); err != nil && firstErr == nil {
				firstErr = err
			}
		}
		if err := opts.rename()(entry.Backup, entry.Target); err != nil && firstErr == nil {
			firstErr = fmt.Errorf("恢复 %s：%v", entry.Target, err)
		}
		entry.Swapped = false
	}
	return firstErr
}

// Recover 处理半升级态：
//   - staging/swapping/swapped/restarted：回滚到旧版本（可能只是清理，见 rollbackFiles）；
//   - healthy/rolled_back：清理，无需动作；
//   - rollback_failed：拒绝，人工介入。
func Recover(ctx context.Context, opts Options) error {
	record, present, err := Inspect(opts.WorkDir)
	if err != nil {
		return err
	}
	if !present {
		return ErrNothingToRecover
	}
	switch record.Phase {
	case phaseHealthy, phaseRolledBack:
		cleanupDir(opts, opts.stagingDir())
		return nil
	case phaseRollbackFailed:
		return fmt.Errorf("%w: phase=%s（上一次回滚失败过，先核对文件再手工处理）",
			ErrManualRecovery, record.Phase)
	}
	if err := rollbackFiles(opts, &record); err != nil {
		record.Phase = phaseRollbackFailed
		_ = writeJournal(opts, record)
		return fmt.Errorf("%w: %v", ErrRollbackFailed, err)
	}
	record.Phase = phaseRolledBack
	if err := writeJournal(opts, record); err != nil {
		return err
	}
	if len(changedUnits(record)) > 0 {
		if err := restartAll(ctx, opts.Runner, changedUnits(record)); err != nil {
			return fmt.Errorf("%w（恢复后重启失败）：%v", ErrRollbackFailed, err)
		}
	}
	if opts.Health != nil {
		if err := WaitHealthy(ctx, opts.Health, opts.HealthTimeout); err != nil {
			return fmt.Errorf("%w（恢复后健康检查失败）：%v", ErrRollbackFailed, err)
		}
	}
	cleanupDir(opts, opts.stagingDir())
	return nil
}

// IsTerminal 回答"这个 phase 还需要人管吗"。--check 用它决定是否报警。
func IsTerminal(phase string) bool { return isTerminal(phase) }

func isTerminal(phase string) bool {
	return phase == phaseHealthy || phase == phaseRolledBack
}

func changedUnits(record Journal) []string {
	seen := map[string]struct{}{}
	var units []string
	for _, entry := range record.Files {
		if entry.Skip || entry.Unit == "" {
			continue
		}
		if _, ok := seen[entry.Unit]; ok {
			continue
		}
		seen[entry.Unit] = struct{}{}
		units = append(units, entry.Unit)
	}
	sort.Strings(units)
	return units
}

func restartAll(ctx context.Context, runner Runner, units []string) error {
	for _, unit := range units {
		if err := runner.Run(ctx, "systemctl", "restart", unit); err != nil {
			return fmt.Errorf("%s: %w", unit, err)
		}
	}
	return nil
}

func cleanupDir(_ Options, dir string) {
	if dir == "" {
		return
	}
	_ = os.RemoveAll(dir)
}

// pruneRollback 只留最近一版回滚点：留太多会把 C: 式的小磁盘吃满（本仓库踩过）。
func pruneRollback(opts Options, keep Journal) {
	root := opts.rollbackDir()
	entries, err := os.ReadDir(root)
	if err != nil {
		return
	}
	keepName := keep.Version
	for _, entry := range entries {
		if !entry.IsDir() || entry.Name() == keepName {
			continue
		}
		_ = os.RemoveAll(filepath.Join(root, entry.Name()))
	}
}

func fileExists(path string) bool {
	info, err := os.Stat(path)
	return err == nil && !info.IsDir()
}

func sameContent(left, right string) (bool, error) {
	staged, err := os.ReadFile(left)
	if err != nil {
		return false, fmt.Errorf("%w: %v", ErrUnpack, err)
	}
	current, err := os.ReadFile(right)
	if errors.Is(err, os.ErrNotExist) {
		return false, nil
	}
	if err != nil {
		return false, err
	}
	return string(staged) == string(current), nil
}

// downloadVerified 边下边算，先比 size 再比 sha256。空文件/短读都在这里被挡住。
//
// 读取上限是清单声明的 Size+1：多读一个字节就足以让 Verify 报 ErrSizeMismatch，
// 同时保证一个错误/被攻破的源在拒绝之前不能把磁盘写满（S-10）。
func downloadVerified(ctx context.Context, opts Options, url, dest string) error {
	body, err := opts.Download(ctx, url)
	if err != nil {
		return fmt.Errorf("%w: %v", ErrDownload, err)
	}
	defer body.Close()
	file, err := os.Create(dest)
	if err != nil {
		return err
	}
	hasher := sha256.New()
	size, err := io.Copy(io.MultiWriter(file, hasher), io.LimitReader(body, opts.Artifact.Size+1))
	closeErr := file.Close()
	if err != nil {
		return fmt.Errorf("%w: %v", ErrDownload, err)
	}
	if closeErr != nil {
		return closeErr
	}
	return opts.Artifact.Verify(size, hex.EncodeToString(hasher.Sum(nil)))
}

// unpackVerified 解包到 dest，并用包内 SHA256SUMS 逐个核对成员。
//
// 拒绝路径逃逸（`../` 与绝对路径）：升级包由我们签，但"签名过的东西"也可能因为
// 打包脚本的 bug 带出 `../` —— 那时候它会写到 install 目录外面去。
//
// 解压上限按归档文件大小推导：gzip 炸弹可以把几 MB 的包解出 GB 级成员，而校验发生在
// 解包之后 —— 上限必须挡在写盘之前（S-10）。
func unpackVerified(archive, dest string) error {
	info, err := os.Stat(archive)
	if err != nil {
		return err
	}
	size := info.Size()
	return unpackVerifiedWithLimits(archive, dest, size*4+(64<<20), size*8+(128<<20))
}

func unpackVerifiedWithLimits(archive, dest string, maxMember, maxTotal int64) error {
	file, err := os.Open(archive)
	if err != nil {
		return err
	}
	defer file.Close()
	reader, err := gzip.NewReader(file)
	if err != nil {
		return fmt.Errorf("%w: %v", ErrUnpack, err)
	}
	defer reader.Close()

	sums := map[string]string{}
	var extracted []string
	var total int64
	tarReader := tar.NewReader(reader)
	for {
		header, err := tarReader.Next()
		if errors.Is(err, io.EOF) {
			break
		}
		if err != nil {
			return fmt.Errorf("%w: %v", ErrUnpack, err)
		}
		clean := path.Clean(strings.TrimPrefix(header.Name, "./"))
		if strings.HasPrefix(clean, "..") || path.IsAbs(clean) {
			return fmt.Errorf("%w: 条目 %q 逃出目标目录", ErrUnpack, header.Name)
		}
		if header.Typeflag == tar.TypeDir {
			continue
		}
		if header.Size < 0 || header.Size > maxMember {
			return fmt.Errorf("%w: 条目 %q 大小 %d 超过单成员上限 %d", ErrUnpack, header.Name, header.Size, maxMember)
		}
		if total+header.Size > maxTotal {
			return fmt.Errorf("%w: 解压总量超过上限 %d", ErrUnpack, maxTotal)
		}
		data, err := io.ReadAll(io.LimitReader(tarReader, maxMember+1))
		if err != nil {
			return fmt.Errorf("%w: %v", ErrUnpack, err)
		}
		if int64(len(data)) > maxMember {
			return fmt.Errorf("%w: 条目 %q 实际大小超过单成员上限 %d", ErrUnpack, header.Name, maxMember)
		}
		total += int64(len(data))
		if total > maxTotal {
			return fmt.Errorf("%w: 解压总量超过上限 %d", ErrUnpack, maxTotal)
		}
		sums[clean] = sha256Hex(data)
		target := filepath.Join(dest, filepath.FromSlash(clean))
		if err := os.MkdirAll(filepath.Dir(target), 0o755); err != nil {
			return err
		}
		if err := os.WriteFile(target, data, 0o755); err != nil {
			return err
		}
		extracted = append(extracted, clean)
	}
	if len(sums) == 0 {
		return fmt.Errorf("%w: 包是空的", ErrUnpack)
	}
	if _, ok := sums["SHA256SUMS"]; !ok {
		return fmt.Errorf("%w: 包里没有 SHA256SUMS（无法逐个核对成员）", ErrUnpack)
	}
	if err := verifySumsFile(filepath.Join(dest, "SHA256SUMS"), sums); err != nil {
		return err
	}
	if len(extracted) < 2 {
		return fmt.Errorf("%w: 包内文件过少", ErrUnpack)
	}
	return nil
}

func verifySumsFile(sumsPath string, actual map[string]string) error {
	content, err := os.ReadFile(sumsPath)
	if err != nil {
		return err
	}
	lines := strings.Split(strings.TrimSpace(string(content)), "\n")
	if len(lines) == 0 {
		return fmt.Errorf("%w: SHA256SUMS 为空", ErrUnpack)
	}
	checked := 0
	for _, line := range lines {
		digest, name, ok := sumsEntry(line)
		if !ok {
			continue
		}
		if name == "SHA256SUMS" {
			continue
		}
		got, ok := actual[name]
		if !ok {
			return fmt.Errorf("%w: SHA256SUMS 提到 %s，但包里没有它", ErrUnpack, name)
		}
		if got != digest {
			return fmt.Errorf("%w: %s 的 sha256 与包内清单不一致", ErrUnpack, name)
		}
		checked++
	}
	if checked == 0 {
		return fmt.Errorf("%w: SHA256SUMS 里没有任何可核对的条目", ErrUnpack)
	}
	return nil
}

// sumsEntry 解析 `sha256sum` 的一行。
//
// sha256sum 有**两种**输出格式，而打包脚本用的是它的默认模式，Linux 上是文本模式
// （`<hex>  <name>`）、MSYS/Windows 上是二进制模式（`<hex> *<name>`）。第一版按
// strings.Fields 取第二段，于是二进制模式下的 `*bin/muxd-linux-amd64` 被当成字面文件名，
// 查不到就报"包里没有它" —— 生产上第一次真 --apply 就是这么失败的。
// 生产者（脚本里的 sha256sum）与消费者（这里）必须一起测，各测各的会永远绿。
func sha256Hex(data []byte) string {
	digest := sha256.Sum256(data)
	return hex.EncodeToString(digest[:])
}

// HTTPSource 生产用的下载器：https only，超时由 ctx 控制。
func HTTPSource(client *http.Client) func(context.Context, string) (io.ReadCloser, error) {
	return func(ctx context.Context, url string) (io.ReadCloser, error) {
		if !strings.HasPrefix(url, "https://") {
			return nil, fmt.Errorf("产物只允许 https：%s", url)
		}
		request, err := http.NewRequestWithContext(ctx, http.MethodGet, url, nil)
		if err != nil {
			return nil, err
		}
		response, err := client.Do(request)
		if err != nil {
			return nil, err
		}
		if response.StatusCode != http.StatusOK {
			response.Body.Close()
			return nil, fmt.Errorf("HTTP %d", response.StatusCode)
		}
		return response.Body, nil
	}
}

// ExecRunner 生产用的 systemctl 执行器。
type ExecRunner struct{}

func (ExecRunner) Run(ctx context.Context, name string, args ...string) error {
	command := execCommand(ctx, name, args...)
	output, err := command.CombinedOutput()
	if err != nil {
		return fmt.Errorf("%s %s: %v（%s）", name, strings.Join(args, " "), err, strings.TrimSpace(string(output)))
	}
	return nil
}

// 单独一层函数变量：ExecRunner 的单测要用假命令替换 exec.Command。
var execCommand = execCommandReal

func readLine(conn net.Conn) (string, error) {
	line, err := bufio.NewReader(conn).ReadString('\n')
	if err != nil {
		return "", err
	}
	return strings.TrimRight(line, "\r\n"), nil
}

// ProbeHealth 生产用健康探针。
type ProbeHealth struct {
	SignalingURL string
	EntryAddr    string
	RelayAddr    string
	HTTP         *http.Client
	// Timeout 是单次探针的超时（HTTP 请求与 TCP 拨号/读写的 deadline）；<=0 用 5s。
	// 它必须真正生效：以前字段被忽略、三处都写死 5s，配置项只是装饰（S-15③）。
	Timeout time.Duration
}

func (p ProbeHealth) timeout() time.Duration {
	if p.Timeout > 0 {
		return p.Timeout
	}
	return 5 * time.Second
}

func (p ProbeHealth) client() *http.Client {
	if p.HTTP != nil {
		return p.HTTP
	}
	return &http.Client{Timeout: p.timeout()}
}

func (p ProbeHealth) Signaling(ctx context.Context) error {
	request, err := http.NewRequestWithContext(ctx, http.MethodGet, p.SignalingURL, nil)
	if err != nil {
		return err
	}
	response, err := p.client().Do(request)
	if err != nil {
		return err
	}
	defer response.Body.Close()
	if response.StatusCode != http.StatusOK {
		return fmt.Errorf("/healthz 返回 %d", response.StatusCode)
	}
	return nil
}

func (p ProbeHealth) Entry(ctx context.Context) error {
	return dialOnce(ctx, p.EntryAddr, p.timeout(), nil)
}

// Relay 写一行中继前导，期望拿到 `ERR bad_token`。
//
// 为什么以"错误"为健康信号：能走到票据校验说明监听、分流、前导解析三层都活着；
// 反过来 `OK` 需要一个真票据，而为了健康检查去签一张票，等于让检查自己变成一个
// 能开会话的东西。错误码是这条路径上最强的"我还活着"证据。
func (p ProbeHealth) Relay(ctx context.Context) error {
	return dialOnce(ctx, p.RelayAddr, p.timeout(), func(conn net.Conn) error {
		if _, err := conn.Write([]byte("NYCDESK-RELAY/1 host healthcheck invalid-token\n")); err != nil {
			return err
		}
		reply, err := readLine(conn)
		if err != nil {
			return err
		}
		if !strings.HasPrefix(reply, "ERR bad_token") {
			return fmt.Errorf("中继应答 %q（期望 ERR bad_token）", reply)
		}
		return nil
	})
}

func dialOnce(ctx context.Context, addr string, timeout time.Duration, handshake func(net.Conn) error) error {
	if timeout <= 0 {
		timeout = 5 * time.Second
	}
	dialTimeout := 3 * time.Second
	if timeout < dialTimeout {
		dialTimeout = timeout
	}
	dialer := net.Dialer{Timeout: dialTimeout}
	conn, err := dialer.DialContext(ctx, "tcp", addr)
	if err != nil {
		return err
	}
	defer conn.Close()
	_ = conn.SetDeadline(time.Now().Add(timeout))
	if handshake == nil {
		return nil
	}
	return handshake(conn)
}

// WaitHealthy 在 deadline 之前反复问三个探针。
//
// 为什么要重试而不是"重启完立刻查"：systemd 的 restart 只保证进程被拉起，
// 监听套接字可能还在 bind 的路上。把"刚起来还没 listen"当成失败，会让每次
// 正常升级都触发一次回滚。
func WaitHealthy(ctx context.Context, health Health, timeout time.Duration) error {
	if timeout <= 0 {
		// 0 = 只查一次。测试与"人工确认现场"用；生产默认 30s。
		if err := health.Signaling(ctx); err != nil {
			return err
		}
		if err := health.Entry(ctx); err != nil {
			return err
		}
		return health.Relay(ctx)
	}
	deadline := time.Now().Add(timeout)
	var last error
	for {
		if err := health.Signaling(ctx); err == nil {
			if err := health.Entry(ctx); err == nil {
				if err := health.Relay(ctx); err == nil {
					return nil
				} else {
					last = err
				}
			} else {
				last = err
			}
		} else {
			last = err
		}
		if time.Now().After(deadline) {
			return fmt.Errorf("健康检查在 %s 内没有通过：%v", timeout, last)
		}
		select {
		case <-ctx.Done():
			return ctx.Err()
		case <-time.After(time.Second):
		}
	}
}
