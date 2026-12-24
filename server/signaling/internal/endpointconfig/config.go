// Package endpointconfig 解析「信令端点配置」（docs/endpoint-config.md）。
//
// 为什么单独成包：同一份 JSON 要被三端（Android / Flutter 桌面 / Go 工具链）逐字段一致地解析，
// 而 Go 侧唯一的消费者是 signtool 与运维脚本。把「格式 + 校验 + 三级来源优先级」放在一个
// 可单测的包，比塞在 cmd/signtool 里更可靠：cmd 壳按仓库纪律只做参数搬运。
//
// 本轮不验签：signing_key_id / signature 只解析、原样保留，任何判定都不看它们（W1.3 才启用）。
package endpointconfig

import (
	"encoding/json"
	"fmt"
	"net"
	"os"
	"strconv"
	"strings"
	"time"

	"nycdesk/signaling/internal/secure"
)

// Schema 本实现认识的配置 schema。不认识的版本一律拒绝（不做"尽力而为"的猜测）。
const Schema = 1

// MaxPins 一个端点的 pin 上限：沿用 secure.MaxPins，不另造数字。
const MaxPins = secure.MaxPins

// maxHostLen RFC 1123 全限定域名长度上限。
const maxHostLen = 253

// Endpoint 一个信令入口。host / port / pins 是**同一个整体**：换 host 必须同时换 pin，
// 否则握手必然 TLS_PIN_MISMATCH。
type Endpoint struct {
	Host string
	Port int
	// Pins 归一化后的小写 64 位 hex，已去重。用户层允许为空 = 继承配置层的 pins。
	Pins []string
	// SessionPins 会话通道（P2P 媒体/键鼠）对端证书的 SPKI pin，与 Pins 是两张不同的证书。
	//
	// Go 工具链不开会话通道，这里只做**解析与校验**，让同一份配置在三端得到同一组判定；
	// 消费方是桌面端与 Android（见 docs/endpoint-config.md §4.5）。两者互不回退：
	// SessionPins 为空就是"会话身份未配置"，绝不拿 Pins 顶替。
	SessionPins []string
}

// Addr 返回 host:port（IPv6 由 net.JoinHostPort 加方括号；本格式当前只接受 IPv4/主机名）。
func (e Endpoint) Addr() string {
	return net.JoinHostPort(e.Host, strconv.Itoa(e.Port))
}

// PinSet 把 pins 转成 secure.PinSet（空集合返回 secure.ErrNoPin：绝不能"没有 pin 就握手"）。
func (e Endpoint) PinSet() (secure.PinSet, error) {
	if len(e.Pins) == 0 {
		return secure.PinSet{}, fmt.Errorf("%w（endpoint %s:%d 没有配置 pins）", secure.ErrNoPin, e.Host, e.Port)
	}
	fingerprints := make([]secure.Fingerprint, 0, len(e.Pins))
	for _, raw := range e.Pins {
		fingerprint, err := secure.ParseFingerprint(raw)
		if err != nil {
			return secure.PinSet{}, err
		}
		fingerprints = append(fingerprints, fingerprint)
	}
	return secure.NewPinSet(fingerprints...)
}

// Config 一份完整的端点配置文档。
type Config struct {
	Schema    int
	Version   int64
	Endpoints []Endpoint
	// ValidFrom 零值表示不限起始时间。
	ValidFrom    time.Time
	ValidUntil   time.Time
	SigningKeyID *string
	Signature    *string
}

// rawDoc 只用于反序列化：指针字段让「缺字段」与「零值」可区分（port=0 与没给 port 不是一回事）。
type rawDoc struct {
	Schema       *int              `json:"schema"`
	Version      *int64            `json:"version"`
	Endpoints    []json.RawMessage `json:"endpoints"`
	ValidFrom    *string           `json:"valid_from"`
	ValidUntil   *string           `json:"valid_until"`
	SigningKeyID *string           `json:"signing_key_id"`
	Signature    *string           `json:"signature"`
}

type rawEndpoint struct {
	Host        *string  `json:"host"`
	Port        *int     `json:"port"`
	Pins        []string `json:"pins"`
	SessionPins []string `json:"session_pins"`
}

// Parse 解析并校验一份配置文档（不含时间窗口判定，窗口用 CheckWindow）。
func Parse(data []byte) (*Config, error) {
	return parse(data, true)
}

// parse 内部实现：requirePins 只给内置层放宽（见 BundledJSON 的注释）。
func parse(data []byte, requirePins bool) (*Config, error) {
	var raw rawDoc
	if err := json.Unmarshal(data, &raw); err != nil {
		return nil, fmt.Errorf("endpointconfig: JSON 解析失败：%w", err)
	}
	if raw.Schema == nil {
		return nil, fmt.Errorf("endpointconfig: 缺少 schema 字段")
	}
	if *raw.Schema != Schema {
		return nil, fmt.Errorf("endpointconfig: schema=%d 不受支持（只认 %d）", *raw.Schema, Schema)
	}
	if raw.Version == nil || *raw.Version < 1 {
		return nil, fmt.Errorf("endpointconfig: version 必填且必须 >= 1")
	}
	if len(raw.Endpoints) == 0 {
		return nil, fmt.Errorf("endpointconfig: 配置里没有任何端点")
	}
	if raw.ValidUntil == nil {
		return nil, fmt.Errorf("endpointconfig: valid_until 必填（缺省的配置永远不会被淘汰）")
	}
	validUntil, err := parseTime("valid_until", *raw.ValidUntil)
	if err != nil {
		return nil, err
	}
	cfg := &Config{
		Schema:       *raw.Schema,
		Version:      *raw.Version,
		ValidUntil:   validUntil,
		SigningKeyID: raw.SigningKeyID,
		Signature:    raw.Signature,
	}
	if raw.ValidFrom != nil {
		validFrom, fromErr := parseTime("valid_from", *raw.ValidFrom)
		if fromErr != nil {
			return nil, fromErr
		}
		cfg.ValidFrom = validFrom
	}
	for index, rawEntry := range raw.Endpoints {
		endpoint, endpointErr := parseEndpointObject(rawEntry, requirePins)
		if endpointErr != nil {
			return nil, fmt.Errorf("endpointconfig: endpoints[%d]：%w", index, endpointErr)
		}
		cfg.Endpoints = append(cfg.Endpoints, endpoint)
	}
	return cfg, nil
}

// ParseEndpointJSON 解析单个 endpoint 对象（用户层在磁盘上就是这个形态）。
// 用户层允许省略 pins（继承配置层），因此这里不要求 pins 非空。
func ParseEndpointJSON(data []byte) (Endpoint, error) {
	return parseEndpointObject(data, false)
}

func parseEndpointObject(data []byte, requirePins bool) (Endpoint, error) {
	var raw rawEndpoint
	if err := json.Unmarshal(data, &raw); err != nil {
		return Endpoint{}, fmt.Errorf("endpoint 对象解析失败：%w", err)
	}
	if raw.Host == nil {
		return Endpoint{}, fmt.Errorf("缺少 host 字段")
	}
	if raw.Port == nil {
		return Endpoint{}, fmt.Errorf("缺少 port 字段")
	}
	pins, err := normalisePins(raw.Pins, "pins")
	if err != nil {
		return Endpoint{}, err
	}
	if requirePins && len(pins) == 0 {
		return Endpoint{}, fmt.Errorf("endpoint 至少要有一条 pin（没有身份固定就不该连）")
	}
	sessionPins, err := normalisePins(raw.SessionPins, "session_pins")
	if err != nil {
		return Endpoint{}, err
	}
	return validateEndpoint(Endpoint{
		Host:        *raw.Host,
		Port:        *raw.Port,
		Pins:        pins,
		SessionPins: sessionPins,
	})
}

// validateEndpoint 校验 host/port，pins 允许为空（用户层 = 继承配置层）。
func validateEndpoint(endpoint Endpoint) (Endpoint, error) {
	if err := validateHost(endpoint.Host); err != nil {
		return Endpoint{}, err
	}
	if endpoint.Port < 1 || endpoint.Port > 65535 {
		return Endpoint{}, fmt.Errorf("endpoint 端口 %d 越界（必须 1..65535）", endpoint.Port)
	}
	if len(endpoint.Pins) > MaxPins {
		return Endpoint{}, fmt.Errorf("endpoint pin 最多 %d 条，实际 %d 条", MaxPins, len(endpoint.Pins))
	}
	if len(endpoint.SessionPins) > MaxPins {
		return Endpoint{}, fmt.Errorf("endpoint session_pin 最多 %d 条，实际 %d 条", MaxPins, len(endpoint.SessionPins))
	}
	return endpoint, nil
}

// normalisePins 校验每条 pin 并归一化成小写 hex，按原顺序去重。
//
// 为什么去重后再判上限：同一份身份写两遍不改变信任集，不该因此触发「4 条上限」。
func normalisePins(pins []string, field string) ([]string, error) {
	if len(pins) > MaxPins {
		// 先按原始条数粗判，避免「5 条里有 2 条重复」被当成 3 条放行（那会让 4 条上限形同虚设）。
		return nil, fmt.Errorf("endpoint %s 最多 %d 条，实际 %d 条", field, MaxPins, len(pins))
	}
	normalised := make([]string, 0, len(pins))
	seen := make(map[string]struct{}, len(pins))
	for index, raw := range pins {
		fingerprint, err := secure.ParseFingerprint(raw)
		if err != nil {
			return nil, fmt.Errorf("endpoint 第 %d 条 %s 非法：%w", index+1, field, err)
		}
		hex := secure.FingerprintHex(fingerprint)
		if _, dup := seen[hex]; dup {
			continue
		}
		seen[hex] = struct{}{}
		normalised = append(normalised, hex)
	}
	return normalised, nil
}

// validateHost 校验 host 字段：RFC 1123 主机名或 IPv4 字面量。
//
// 明确拒绝的写法都是真实事故来源：带 scheme、带端口、带路径的 host 能被塞进配置说明，
// 但 net.Dial 会失败，而运维看到的只是"连不上"。
func validateHost(host string) error {
	if host == "" {
		return fmt.Errorf("endpoint host 不能为空")
	}
	if len(host) > maxHostLen {
		return fmt.Errorf("endpoint host 过长（%d > %d）", len(host), maxHostLen)
	}
	if strings.ContainsAny(host, " \t\r\n") || strings.IndexFunc(host, func(r rune) bool { return r <= ' ' }) >= 0 {
		return fmt.Errorf("endpoint host 含空白字符：%q", host)
	}
	if strings.ContainsAny(host, ":/@?#%\\") {
		return fmt.Errorf("endpoint host 只能是主机名或 IPv4（不许带 scheme/端口/路径）：%q", host)
	}
	if ip := net.ParseIP(host); ip != nil {
		if ip.To4() == nil {
			return fmt.Errorf("endpoint host 暂不支持 IPv6 字面量（请用主机名）：%q", host)
		}
		return nil
	}
	labels := strings.Split(host, ".")
	allNumeric := true
	for _, label := range labels {
		if label == "" {
			return fmt.Errorf("endpoint host 有空标签：%q", host)
		}
		if len(label) > 63 {
			return fmt.Errorf("endpoint host 标签过长（%d > 63）：%q", len(label), host)
		}
		if label[0] == '-' || label[len(label)-1] == '-' {
			return fmt.Errorf("endpoint host 标签不能以 - 开头或结尾：%q", host)
		}
		for _, ch := range label {
			isDigit := ch >= '0' && ch <= '9'
			isAlpha := (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z')
			if !isDigit && !isAlpha && ch != '-' {
				return fmt.Errorf("endpoint host 含非法字符 %q：%q", ch, host)
			}
			if !isDigit {
				allNumeric = false
			}
		}
	}
	if allNumeric {
		// 全数字却不是合法 IPv4（例如 999.1.2.3）：这是笔误，不是主机名。
		return fmt.Errorf("endpoint host 形如 IP 但不是合法 IPv4：%q", host)
	}
	return nil
}

func parseTime(field, text string) (time.Time, error) {
	parsed, err := time.Parse(time.RFC3339, strings.TrimSpace(text))
	if err != nil {
		return time.Time{}, fmt.Errorf("endpointconfig: %s 不是 RFC3339 时间：%w", field, err)
	}
	return parsed.UTC(), nil
}

// CheckWindow 判定配置在 now 是否有效：未生效与已过期都拒绝。
func (c *Config) CheckWindow(now time.Time) error {
	if !c.ValidFrom.IsZero() && now.Before(c.ValidFrom) {
		return fmt.Errorf("endpointconfig: 配置尚未生效（valid_from=%s）", c.ValidFrom.Format(time.RFC3339))
	}
	if !now.Before(c.ValidUntil) {
		return fmt.Errorf("endpointconfig: 配置已过期（valid_until=%s），请更新 endpoint.json",
			c.ValidUntil.Format(time.RFC3339))
	}
	return nil
}

// BundledJSON 随包的内置默认端点。三端逐字段相同（docs/endpoint-config.md §4.4）。
//
// W1.5 起这一层**只有地址，没有身份**：pins/session_pins 只来自验签通过的 manifest
// （`internal/manifesttrust`，契约 `docs/pin-manifest.md` §10）。理由与 Android/Dart 两端相同：
// 把一个 pin 编译进工具链，意味着"换证书 = 重新发版"，而且它和运维下发的值谁生效只能靠人记。
const BundledJSON = `{"schema":1,"version":20261126,"endpoints":[{"host":"signal.aisvr.asia","port":3000,"pins":[]}],"valid_from":"2026-11-26T00:00:00Z","valid_until":"2027-02-26T00:00:00Z","signing_key_id":null,"signature":null}`

// Bundled 解析内置默认配置。
//
// 与 Parse 的唯一差别是 pins 可以不写：内置层只提供地址，身份由信任层给。
// 其余校验（schema、时间、host/port）一字不改——"内置的可以少校验一条"正是后面出事的地方。
func Bundled() (*Config, error) {
	cfg, err := parse([]byte(BundledJSON), false)
	if err != nil {
		return nil, fmt.Errorf("内置默认端点配置损坏：%w", err)
	}
	return cfg, nil
}

// LoadFile 读取并解析一个配置文件；文件不存在也是错误（调用方给了路径就是有意图）。
func LoadFile(path string) (*Config, error) {
	data, err := os.ReadFile(path)
	if err != nil {
		return nil, fmt.Errorf("读取端点配置 %s 失败：%w", path, err)
	}
	cfg, err := Parse(data)
	if err != nil {
		return nil, fmt.Errorf("端点配置 %s：%w", path, err)
	}
	return cfg, nil
}

// Source 端点取值的来源，用于 UI/日志展示「当前实际生效的是哪一级」。
type Source string

const (
	SourceBundled Source = "bundled"
	SourceFile    Source = "file"
	SourceUser    Source = "user"
	SourceCLI     Source = "cli"
)

// Options 解析输入：三层来源 + 命令行地址覆盖。
type Options struct {
	// User 用户界面显式填写（host/port 必填；pins 省略 = 继承）。nil 表示没填。
	User *Endpoint
	// FilePath 本地配置文件路径；空串表示该层不存在。
	FilePath string
	// CLIAddr 命令行显式地址（host:port），优先级最高，只覆盖地址不覆盖 pin。
	CLIAddr string
}

// Target 解析结果。
type Target struct {
	Endpoint Endpoint
	// Source 地址来自哪一层。
	Source Source
	// PinSource pins 来自哪一层（用户层省略 pins 时可能与 Source 不同）。
	PinSource Source
	// SessionPinSource session_pins 来自哪一层；两者互不回退，空会话身份不会被 pins 顶替。
	SessionPinSource Source
	Version          int64
}

// ResolveAt 按「内置默认 < 配置文件 < 用户填写 < 命令行地址」取值。
//
// 任何一层只要**存在**就必须合法：坏配置绝不静默回退到下一层——运维改了文件却连到旧服务器，
// 比直接报错难查得多。
func ResolveAt(now time.Time, opts Options) (Target, error) {
	base, err := resolveConfigLayer(now, opts.FilePath)
	if err != nil {
		return Target{}, err
	}
	if opts.User != nil {
		validated, validateErr := validateEndpoint(*opts.User)
		if validateErr != nil {
			return Target{}, fmt.Errorf("用户填写的端点非法：%w", validateErr)
		}
		target := Target{
			Endpoint:         validated,
			Source:           SourceUser,
			PinSource:        SourceUser,
			SessionPinSource: SourceUser,
			Version:          base.Version,
		}
		if len(validated.Pins) == 0 {
			// 用户层只覆盖地址：身份仍由运维下发的 pins 决定（见 docs/endpoint-config.md §4.2）。
			target.Endpoint.Pins = base.Endpoint.Pins
			target.PinSource = base.PinSource
		}
		if len(validated.SessionPins) == 0 {
			// 会话身份同理继承**同名字段**，绝不拿信令的 pins 顶替。
			target.Endpoint.SessionPins = base.Endpoint.SessionPins
			target.SessionPinSource = base.SessionPinSource
		}
		base = target
	}
	if opts.CLIAddr != "" {
		host, port, splitErr := splitHostPort(opts.CLIAddr)
		if splitErr != nil {
			return Target{}, splitErr
		}
		base.Endpoint.Host = host
		base.Endpoint.Port = port
		base.Source = SourceCLI
	}
	return base, nil
}

// resolveConfigLayer 取「配置文件层」，缺失时用内置默认。
func resolveConfigLayer(now time.Time, filePath string) (Target, error) {
	if filePath != "" {
		cfg, err := LoadFile(filePath)
		if err != nil {
			return Target{}, err
		}
		if err := cfg.CheckWindow(now); err != nil {
			return Target{}, fmt.Errorf("端点配置 %s：%w", filePath, err)
		}
		return Target{Endpoint: cfg.Endpoints[0], Source: SourceFile, PinSource: SourceFile,
			SessionPinSource: SourceFile, Version: cfg.Version}, nil
	}
	cfg, err := Bundled()
	if err != nil {
		return Target{}, err
	}
	if err := cfg.CheckWindow(now); err != nil {
		return Target{}, fmt.Errorf("内置默认端点配置不可用（没有下发 endpoint.json）：%w", err)
	}
	return Target{Endpoint: cfg.Endpoints[0], Source: SourceBundled, PinSource: SourceBundled,
		SessionPinSource: SourceBundled, Version: cfg.Version}, nil
}

// splitHostPort 解析 host:port（端口必须显式给，不给就报错而不是猜一个端口）。
func splitHostPort(addr string) (string, int, error) {
	host, portText, err := net.SplitHostPort(strings.TrimSpace(addr))
	if err != nil {
		return "", 0, fmt.Errorf("--addr=%q 必须是 host:port：%w", addr, err)
	}
	port, convErr := strconv.Atoi(portText)
	if convErr != nil || port < 1 || port > 65535 {
		return "", 0, fmt.Errorf("--addr=%q 的端口非法（必须 1..65535）", addr)
	}
	if err := validateHost(host); err != nil {
		return "", 0, fmt.Errorf("--addr=%q：%w", addr, err)
	}
	return host, port, nil
}
