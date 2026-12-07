// Package upgradecmd 是 nycdesk-upgrade 的全部逻辑（cmd/ 下只有壳，与仓库其它命令一致）。
//
// 第一批只实现 --check：读清单、验签、比版本，**不下载、不替换、不重启**。
// 这样线上可以先跑一段时间只观察，把"清单可达、签名对得上、版本判定正确"这三件事
// 与"真的换二进制"分开验证 —— 两者同时上线的故障无法归因。
package upgradecmd

import (
	"context"
	"crypto/tls"
	"crypto/x509"
	"errors"
	"flag"
	"fmt"
	"io"
	"net/http"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"sort"
	"strings"
	"time"

	"nycdesk/signaling/internal/pinmanifest"
	"nycdesk/signaling/internal/upgradeapply"
	"nycdesk/signaling/internal/upgrademanifest"
)

// 退出码（脚本与监控按这几档分流；签名错与网络错绝不能混成同一个码）。
const (
	ExitOK      = 0  // 已是最新 / 检查通过
	ExitFailure = 1  // 网络、IO、本机状态问题（可重试）
	ExitUsage   = 2  // 参数错误
	ExitReject  = 3  // 清单/策略拒绝（重试一万次也不会好）
	ExitUpgrade = 10 // 有新版本（--check 专用）

	// --apply 的失败分类。4 与 5 的区别是"故障自己好了"和"要人去现场"：
	// 混成一个码，监控就分不出"看过日志就行"与"现在就得起床"。
	ExitRolledBack     = 4 // 升级失败，已整批回滚到旧版本且旧版本健康
	ExitRollbackFailed = 5 // 升级失败，回滚失败或回滚后仍不健康（需要人工）
	ExitPending        = 6 // 有未完成的升级（journal 不是终态），先 --recover
	// 7 与 4/5 的区别是"动没动线上文件"：7 是产物包本身不可用（清单摘要不符、解包失败、
	// 包内 SHA256SUMS 对不上），线上文件一个都没换、单元一次都没重启。处置是重新发布产物，
	// 不是回滚（没东西可回滚），也不是重试（同一个坏包重试一万次还是坏的）。
	ExitBundle = 7 // 产物包不可用，未触碰任何线上文件
)

// 本机状态类错误。与清单错误分开命名，是因为它们的处置动作不同：
// 清单有问题要回去查发布机；本机状态有问题要在这台机器上重装。
var (
	ErrManifestUnreachable = errors.New("manifest_unreachable")
	ErrComponentUnreadable = errors.New("component_unreadable")
	ErrUnversioned         = errors.New("unversioned_component")
	ErrMixedVersions       = errors.New("mixed_versions")
	ErrNoComponents        = errors.New("component_missing")

	// ErrCABundle：信任锚读不出来/里面没有证书。与"公钥不可用"同级 —— 配置错误，
	// 后果是"无法验证任何 https 端点"，处置都在现场，退避重试没用。
	ErrCABundle = errors.New("ca_bundle_unusable")
)

// Component 是部署里必须同版本的一套二进制。四件一起换、一起报版本：
// 只换 signaling 不换 muxd 会出现"入口按旧语义转发 / 后端按新语义解析"，
// 而两边的健康检查都过。
type Component struct {
	Name string
	Path string
}

// Result 一次 --check 的结论。
type Result struct {
	Current    upgrademanifest.Version
	Components map[string]string
	Plan       upgrademanifest.Plan
}

// Checker 的依赖全部注入：单测不碰网络、不执行真实二进制。
type Checker struct {
	Fetch      Fetcher
	Probe      Prober
	Keys       *pinmanifest.KeySet
	Components []Component
	Platform   string
	Channel    string
	Now        time.Time
}

// Fetcher 取回清单字节。ref 是 https URL 或本机路径（离线检查用）。
type Fetcher interface {
	Fetch(ctx context.Context, ref string) ([]byte, error)
}

// Prober 问一个已安装的二进制它自己是哪个版本。
type Prober interface {
	Version(ctx context.Context, path string) (string, error)
}

// Run 读取清单 → 验签 → 取本机组件版本 → 判定。
func (c Checker) Run(ctx context.Context, manifestRef string) (Result, error) {
	if c.Fetch == nil || c.Probe == nil {
		return Result{}, fmt.Errorf("%w: 缺少 Fetcher/Prober", upgrademanifest.ErrMalformed)
	}
	doc, err := c.Fetch.Fetch(ctx, manifestRef)
	if err != nil {
		// 网络错误不包 ErrMalformed：它必须与"清单本身有问题"分开，否则脚本会把
		// 一次网络抖动当成"清单被篡改"报警。
		return Result{}, fmt.Errorf("%w: %v", ErrManifestUnreachable, err)
	}
	versions := make(map[string]string, len(c.Components))
	for _, component := range c.Components {
		text, err := c.Probe.Version(ctx, component.Path)
		if err != nil {
			return Result{}, fmt.Errorf("%w: %s（%s）：%v", ErrComponentUnreadable, component.Name, component.Path, err)
		}
		parsed, err := upgrademanifest.ParseVersion(text)
		if err != nil {
			// dev / 空版本 / 手工编译的二进制不参与自动升级：它们的版本号与清单不在同一
			// 条线上，比较结果没有意义。
			return Result{}, fmt.Errorf("%w: %s（%s）报告版本 %q，不是 semver；"+
				"手工构建的二进制必须先用部署包重装一次：%v", ErrUnversioned, component.Name, component.Path, text, err)
		}
		versions[component.Name] = parsed.String()
	}
	current, err := commonVersion(versions)
	if err != nil {
		return Result{}, err
	}
	plan, err := upgrademanifest.Evaluate(doc, upgrademanifest.Options{
		Keys: c.Keys, Platform: c.Platform, Channel: c.Channel, Current: current, Now: c.Now,
	})
	if err != nil {
		return Result{}, err
	}
	return Result{Current: current, Components: versions, Plan: plan}, nil
}

// commonVersion 要求所有组件版本一致。
//
// 混合版本是一次**已经发生过**的失败（有人手工 scp 了一个二进制）。此时继续自动升级
// 会把"哪几个组件在哪个版本"这件事变得更难还原，所以直接拒绝，让人看一眼。
func commonVersion(versions map[string]string) (upgrademanifest.Version, error) {
	var chosen upgrademanifest.Version
	names := make([]string, 0, len(versions))
	for name := range versions {
		names = append(names, name)
	}
	for index, name := range names {
		parsed, err := upgrademanifest.ParseVersion(versions[name])
		if err != nil {
			return upgrademanifest.Version{}, err
		}
		if index == 0 {
			chosen = parsed
			continue
		}
		if parsed.Compare(chosen) != 0 {
			return upgrademanifest.Version{}, fmt.Errorf(
				"%w: 组件版本不一致（%s），先按部署包重装到同一版本", ErrMixedVersions, describeVersions(versions))
		}
	}
	if len(versions) == 0 {
		return upgrademanifest.Version{}, fmt.Errorf("%w: 没有任何组件可探测", ErrNoComponents)
	}
	return chosen, nil
}

func describeVersions(versions map[string]string) string {
	parts := make([]string, 0, len(versions))
	for _, name := range sortedKeys(versions) {
		parts = append(parts, name+"="+versions[name])
	}
	return strings.Join(parts, " ")
}

func sortedKeys(versions map[string]string) []string {
	names := make([]string, 0, len(versions))
	for name := range versions {
		names = append(names, name)
	}
	sort.Strings(names)
	return names
}

// HTTPSFetcher 取 https URL 或读本机文件。
//
// 本机路径是运维显式输入（离线检查、演练），不是清单内容；清单里的 artifact URL
// 仍然只允许 https（见 upgrademanifest.Parse）。两者不是同一层信任。
type HTTPSFetcher struct {
	Client httpClient
}

// httpClient 用接口而不是 *http.Client，单测能塞一个不发网络的替身。
type httpClient interface {
	Get(ctx context.Context, url string, limit int64) ([]byte, error)
}

// maxManifestBytes 清单不可能有 1 MiB；给个上限免得一个坏 URL 把内存吃光。
const maxManifestBytes = 1 << 20

func (f HTTPSFetcher) Fetch(ctx context.Context, ref string) ([]byte, error) {
	if !strings.HasPrefix(ref, "https://") {
		if strings.Contains(ref, "://") {
			return nil, fmt.Errorf("只接受 https:// 或本机路径：%s", ref)
		}
		doc, err := os.ReadFile(ref)
		if err != nil {
			return nil, err
		}
		if len(doc) > maxManifestBytes {
			return nil, fmt.Errorf("清单 %s 超过 %d 字节", ref, maxManifestBytes)
		}
		return doc, nil
	}
	if f.Client == nil {
		return nil, fmt.Errorf("没有配置 HTTP 客户端")
	}
	return f.Client.Get(ctx, ref, maxManifestBytes)
}

// netHTTPClient 是生产用的取回实现。超时由调用方的 ctx 控制，这里再加一层兜底。
type netHTTPClient struct {
	Client *http.Client
}

func (c *netHTTPClient) Get(ctx context.Context, url string, limit int64) ([]byte, error) {
	request, err := http.NewRequestWithContext(ctx, http.MethodGet, url, nil)
	if err != nil {
		return nil, err
	}
	client := c.Client
	if client == nil {
		client = &http.Client{Timeout: 15 * time.Second}
	}
	response, err := client.Do(request)
	if err != nil {
		return nil, err
	}
	defer response.Body.Close()
	if response.StatusCode != http.StatusOK {
		return nil, fmt.Errorf("HTTP %d（%s）", response.StatusCode, url)
	}
	doc, err := io.ReadAll(io.LimitReader(response.Body, limit+1))
	if err != nil {
		return nil, err
	}
	if int64(len(doc)) > limit {
		return nil, fmt.Errorf("清单超过 %d 字节", limit)
	}
	return doc, nil
}

// BinaryProber 执行 `<path> --version` 并取最后一段作为版本号。
type BinaryProber struct {
	Timeout time.Duration
}

func (p BinaryProber) Version(ctx context.Context, path string) (string, error) {
	timeout := p.Timeout
	if timeout <= 0 {
		timeout = 5 * time.Second
	}
	ctx, cancel := context.WithTimeout(ctx, timeout)
	defer cancel()
	output, err := exec.CommandContext(ctx, path, "--version").Output()
	if err != nil {
		return "", err
	}
	fields := strings.Fields(strings.TrimSpace(string(output)))
	if len(fields) == 0 {
		return "", fmt.Errorf("%s --version 没有输出", path)
	}
	return fields[len(fields)-1], nil
}

// DefaultComponents 线上布局（docs/ingress.md §3 与 install-signaling.sh 的落点）。
// 允许覆盖是为了在本机演练与单测里指向临时目录。
func DefaultComponents(installDir, arch, muxdPath, relayPath string) []Component {
	return []Component{
		{Name: "signaling", Path: filepath.Join(installDir, "bin", "signaling-linux-"+arch)},
		{Name: "muxd", Path: muxdPath},
		{Name: "relay", Path: relayPath},
	}
}

// Main 命令行入口。返回进程退出码。
func Main(name string, args []string) int {
	flags := flag.NewFlagSet(name, flag.ContinueOnError)
	flags.SetOutput(os.Stderr)
	apply := flags.Bool("apply", false, "下载、校验、原子替换、重启并做健康检查；失败整批回滚")
	check := flags.Bool("check", false, "只检查并报告（默认行为）")
	recoverFlag := flags.Bool("recover", false, "把半升级态回滚到旧版本（不需要 --manifest）")
	signalingHook := flags.String("signaling-hook", "127.0.0.1:8444", "信令健康检查地址（/healthz）")
	entryAddr := flags.String("entry-addr", "127.0.0.1:8443", "入口端口（TCP 可连即视为活着）")
	relayAddr := flags.String("relay-addr", "127.0.0.1:9444", "中继前导探测地址")
	healthTimeout := flags.Duration("health-timeout", 30*time.Second, "升级后等待健康检查通过的上限")
	manifestRef := flags.String("manifest", "", "清单地址：https://… 或本机文件路径")
	pubPath := flags.String("pub", "/opt/nycdesk/signaling/pki/upgrade-pub.pem", "清单验签公钥（P-256 SPKI PEM）")
	caPath := flags.String("ca", "/opt/nycdesk/signaling/tls/ca.pem",
		"更新机证书链的信任锚 PEM（私有 CA）。清单与产物都走 https，系统根不认识它；传空串表示用系统根")
	keyID := flags.String("key-id", "", "清单签发 key_id（默认取公钥的 SPKI 指纹短名不可推断，必须显式给）")
	channel := flags.String("channel", "prod", "发布渠道：prod|beta")
	platform := flags.String("platform", "", "覆盖平台（默认按本机 GOOS/GOARCH 推导）")
	installDir := flags.String("install-dir", "/opt/nycdesk/signaling", "信令安装目录")
	muxdPath := flags.String("bin-muxd", "/opt/nycdesk/muxd", "muxd 二进制路径")
	relayPath := flags.String("bin-relay", "/usr/local/bin/nycdesk-relay", "中继二进制路径")
	asJSON := flags.Bool("json", false, "机读输出")
	allowDowngrade := flags.Bool("allow-downgrade", false, "显式允许降级（默认拒绝；接受它等于接受一次未经解释的回退）")
	dryRun := flags.Bool("dry-run", false,
		"与 --apply 一起用：只打印将替换的文件与将重启的单元，不下载、不写 journal、不重启")
	timeout := flags.Duration("timeout", 15*time.Second, "取清单的超时")
	if err := flags.Parse(args); err != nil {
		return ExitUsage
	}
	modes := 0
	for _, selected := range []bool{*apply, *check, *recoverFlag} {
		if selected {
			modes++
		}
	}
	if modes > 1 {
		fmt.Fprintln(os.Stderr, "nycdesk-upgrade: --check / --apply / --recover 只能三选一")
		return ExitUsage
	}
	// --dry-run 单独用是最坏的失败模式：用户以为"只是看一眼"，而它要么什么都不验（像一次 --check），
	// 要么被后来的人接成一次真 --apply。所以缺 --apply 时直接报用法错，不猜意图。
	if *dryRun && !*apply {
		fmt.Fprintln(os.Stderr, "nycdesk-upgrade: --dry-run 只能与 --apply 一起用（--apply --dry-run 才是预演）")
		return ExitUsage
	}
	resolvedPlatform := *platform
	if resolvedPlatform == "" {
		resolvedPlatform = platformOf(runtime.GOOS, runtime.GOARCH)
	}
	arch := strings.TrimPrefix(resolvedPlatform, "linux-")
	workDir := filepath.Join(*installDir, "upgrade")
	files := []upgradeapply.File{
		{
			Name:   "signaling-linux-" + arch,
			Target: filepath.Join(*installDir, "bin", "signaling-linux-"+arch),
			Unit:   "nycdesk-signaling",
		},
		{Name: "muxd-linux-" + arch, Target: *muxdPath, Unit: "nycdesk-muxd"},
		{Name: "nycdesk-relay-linux-" + arch, Target: *relayPath, Unit: "nycdesk-relay"},
	}
	// 清单与产物都在 https 上，而更新机用的是私有 PKI：不开 --ca 时的真实表现是
	// `x509: certificate signed by unknown authority`（NYCD-162 第三轮缺陷 2）。
	// 只有"这次真的会发 https 请求"时才把 --ca 当成必需要求 —— 离线看本机路径清单
	// 不需要信任锚，那里拿它报错只会制造一次假红。
	trustClient, trustErr := newTLSClient(*caPath, 5*time.Minute)
	if trustErr != nil {
		if *apply || strings.HasPrefix(*manifestRef, "https://") {
			fmt.Fprintf(os.Stderr, "nycdesk-upgrade: %v\n", trustErr)
			return ExitReject
		}
		trustClient = &http.Client{Timeout: 15 * time.Second}
	}

	applyOptions := func() upgradeapply.Options {
		return upgradeapply.Options{
			Files:         files,
			WorkDir:       workDir,
			Download:      upgradeapply.HTTPSource(trustClient),
			Runner:        upgradeapply.ExecRunner{},
			HealthTimeout: *healthTimeout,
			Health: upgradeapply.ProbeHealth{
				SignalingURL: "http://" + *signalingHook + "/healthz",
				EntryAddr:    *entryAddr,
				RelayAddr:    *relayAddr,
				Timeout:      *healthTimeout,
			},
		}
	}

	if *recoverFlag {
		if err := upgradeapply.Recover(context.Background(), applyOptions()); err != nil {
			fmt.Fprintf(os.Stderr, "nycdesk-upgrade: 恢复失败：%v\n", err)
			return classifyApply(err)
		}
		fmt.Println("recovered=yes（已回滚到旧版本并重启）")
		return ExitOK
	}
	if pending, present, err := upgradeapply.Inspect(workDir); err != nil {
		fmt.Fprintf(os.Stderr, "nycdesk-upgrade: 读升级 journal 失败：%v\n", err)
		return ExitRollbackFailed
	} else if present && !upgradeapply.IsTerminal(pending.Phase) {
		// 半升级态先于清单判定：这份 journal 说明上一次升级没走完，此时再拉一份
		// 清单来判断"要不要升"毫无意义。处置只有两条：--recover 或人工。
		fmt.Fprintf(os.Stderr, "PENDING: 有未完成的升级 version=%s phase=%s；"+
			"先跑 --recover 回滚到旧版本，再重新规划升级\n", pending.Version, pending.Phase)
		return ExitPending
	}
	if *manifestRef == "" {
		fmt.Fprintln(os.Stderr, "nycdesk-upgrade: 必须给 --manifest（清单地址）")
		return ExitUsage
	}
	if *keyID == "" {
		fmt.Fprintln(os.Stderr, "nycdesk-upgrade: 必须给 --key-id（清单签名密钥的 key_id）")
		return ExitUsage
	}
	keys, err := loadKeys(*pubPath, *keyID)
	if err != nil {
		// 公钥缺失是**配置**错误，但它的后果是"无法验证任何清单"，必须按拒绝退出：
		// 让脚本在"没装公钥"和"清单坏了"之间看到同一个码，是因为两者的处置都是叫人。
		fmt.Fprintf(os.Stderr, "nycdesk-upgrade: 公钥不可用（%s）：%v\n", *pubPath, err)
		return ExitReject
	}
	ctx, cancel := context.WithTimeout(context.Background(), *timeout)
	defer cancel()
	checker := Checker{
		Fetch:      HTTPSFetcher{Client: &netHTTPClient{Client: trustClient}},
		Probe:      BinaryProber{},
		Keys:       keys,
		Components: DefaultComponents(*installDir, arch, *muxdPath, *relayPath),
		Platform:   resolvedPlatform,
		Channel:    *channel,
	}
	result, err := checker.Run(ctx, *manifestRef)
	if err != nil {
		code := classify(err)
		if *allowDowngrade && errors.Is(err, upgrademanifest.ErrVersionRegression) {
			// 开关只在"清单版本低于当前"这一条上生效，且第一批还没接通 —— 明说，
			// 免得有人以为传了参数就会被放行。
			fmt.Fprintln(os.Stderr, "nycdesk-upgrade: --allow-downgrade 在第一批未实现，清单回退仍然拒绝")
		}
		writeRejection(os.Stderr, err, *asJSON)
		return code
	}
	var preview *applyPreview
	if *dryRun && result.Plan.Upgrade {
		options := applyOptions()
		options.Version = result.Plan.Manifest.Version
		options.Artifact = result.Plan.Artifact
		p := previewApply(options)
		preview = &p
	}
	report(result, *asJSON, preview)
	if !result.Plan.Upgrade {
		return ExitOK
	}
	if !*apply {
		return ExitUpgrade
	}
	if *dryRun {
		// 预演到此为止：没有下载、没有建 work 目录、没有 journal、没有 restart。
		// 退出码与 --check 同一个语义（10 = 有可升级版本），脚本可以直接拿它分流。
		return ExitUpgrade
	}

	options := applyOptions()
	options.Version = result.Plan.Manifest.Version
	options.Artifact = result.Plan.Artifact
	if *allowDowngrade {
		// 只在"清单低于当前"这一条上生效；签名/平台/渠道/回滚失败照样拒绝。
		fmt.Fprintln(os.Stderr, "nycdesk-upgrade: --allow-downgrade 只影响版本比较，其余校验不变")
	}
	applied, err := upgradeapply.Apply(ctx, options)
	if err != nil {
		fmt.Fprintf(os.Stderr, "APPLY-FAILED: %v\n", err)
		return classifyApply(err)
	}
	if applied.NoChanges {
		fmt.Println("applied=no（产物与线上内容一致，未重启任何单元）")
		return ExitOK
	}
	fmt.Printf("applied=yes version=%s replaced=%s restarted=%s\n",
		result.Plan.Manifest.Version, strings.Join(applied.Replaced, ","), strings.Join(applied.Restarted, ","))
	return ExitOK
}

func platformOf(goos, goarch string) string {
	arch := goarch
	if arch == "arm" {
		arch = "armv7"
	}
	return goos + "-" + arch
}

// classify 把错误分到"可重试"与"重试无用"两档。身份/策略类错误必须先于网络错误判断，
// 否则它们会被退避重试洗成超时（这是本仓库踩过的坑）。
// classifyApply 把 --apply 的失败分到 3/4/5/6。顺序很重要：
// "回滚失败"里包着"健康检查失败"，先判最严重的那个。
func classifyApply(err error) int {
	switch {
	case errors.Is(err, upgradeapply.ErrRollbackFailed),
		errors.Is(err, upgradeapply.ErrManualRecovery):
		return ExitRollbackFailed
	case errors.Is(err, upgradeapply.ErrRolledBack):
		return ExitRolledBack
	case errors.Is(err, upgradeapply.ErrPendingUpgrade):
		return ExitPending
	// 放在回滚判断**之后**：真回滚过的错误里包着原因，先判"已回滚"才是对运维有意义的结论。
	case errors.Is(err, upgradeapply.ErrUnpack),
		errors.Is(err, upgrademanifest.ErrSizeMismatch),
		errors.Is(err, upgrademanifest.ErrBadSHA256):
		return ExitBundle
	}
	return classify(err)
}

func classify(err error) int {
	switch {
	case errors.Is(err, upgrademanifest.ErrBadSignature),
		errors.Is(err, upgrademanifest.ErrUnknownKey),
		errors.Is(err, upgrademanifest.ErrKeyRevoked),
		errors.Is(err, upgrademanifest.ErrUnsigned),
		errors.Is(err, upgrademanifest.ErrMalformed),
		errors.Is(err, upgrademanifest.ErrChannel),
		errors.Is(err, upgrademanifest.ErrPlatform),
		errors.Is(err, upgrademanifest.ErrVersionRegression),
		errors.Is(err, upgrademanifest.ErrTooOldToUpgrade),
		// 本机状态问题重试也不会好：装坏的二进制要按部署包重装，不是再查一次清单。
		errors.Is(err, ErrComponentUnreadable),
		errors.Is(err, ErrUnversioned),
		errors.Is(err, ErrMixedVersions),
		errors.Is(err, ErrNoComponents),
		errors.Is(err, ErrCABundle):
		return ExitReject
	case errors.Is(err, ErrManifestUnreachable):
		// 网络抖动重试有意义 —— 必须与上面那一档分开，否则脚本会去查一个没坏的发布机。
		return ExitFailure
	}
	return ExitFailure
}

// newTLSClient 造一个只认指定信任锚的 https 客户端。
//
// RootCAs 一旦设定，Go 就**只**用这个池校验链（不再回落系统根）：这正是我们要的 ——
// 系统根能用等于"任何一个公网 CA 都能冒充更新机"。空 --ca 才走系统根（开发机上直连
// 公网 https 的情形）。
func newTLSClient(caPath string, timeout time.Duration) (*http.Client, error) {
	transport := http.DefaultTransport.(*http.Transport).Clone()
	if caPath == "" {
		return &http.Client{Timeout: timeout, Transport: transport}, nil
	}
	doc, err := os.ReadFile(caPath)
	if err != nil {
		return nil, fmt.Errorf("%w：读信任锚失败（--ca %s）：%v", ErrCABundle, caPath, err)
	}
	pool := x509.NewCertPool()
	if !pool.AppendCertsFromPEM(doc) {
		return nil, fmt.Errorf("%w：--ca %s 里没有可用的证书（PEM）", ErrCABundle, caPath)
	}
	transport.TLSClientConfig = &tls.Config{RootCAs: pool, MinVersion: tls.VersionTLS12}
	return &http.Client{Timeout: timeout, Transport: transport}, nil
}

func loadKeys(path, keyID string) (*pinmanifest.KeySet, error) {
	public, err := pinmanifest.LoadPublicKeyPEM(path)
	if err != nil {
		return nil, err
	}
	key, err := pinmanifest.NewKey(keyID, public)
	if err != nil {
		return nil, err
	}
	return pinmanifest.NewKeySet([]pinmanifest.Key{key}, nil)
}

func jsonPairs(values map[string]string) string {
	parts := make([]string, 0, len(values))
	for _, name := range sortedKeys(values) {
		parts = append(parts, fmt.Sprintf("%q:%q", name, values[name]))
	}
	return strings.Join(parts, ",")
}

func writeRejection(out io.Writer, err error, asJSON bool) {
	if asJSON {
		fmt.Fprintf(out, `{"error":%q}`+"\n", err.Error())
		return
	}
	fmt.Fprintf(out, "REFUSED: %v\n", err)
}
