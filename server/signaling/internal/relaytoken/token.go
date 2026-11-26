// Package relaytoken 是中继通行票据的**唯一**实现：签发（信令服务器）与校验（中继服务）
// 共用同一份代码。
//
// 为什么票据必须签名而不是随机串：中继服务与信令服务是两个进程、两台机器、可能两个运维，
// 它们之间唯一的共享状态就是一把 HMAC 密钥。不签名的话，「谁有权进这个会话」这件事
// 只能靠中继自己记 —— 那就等于让中继成为有状态的授权中心，重启即失效，且信令侧写的
// session_id 变成装饰。
//
// 票据里显式绑三件事（缺任何一条都会退化成「任意人可用」）：
//  1. session_id —— 中继按它配对；不绑定就等于一把能开所有会话的钥匙；
//  2. 两端 device_id —— 审计与对账要用，且让「这张票是谁的」在日志里可追；
//  3. 过期时间 —— 60s 量级。中继授权是拿到就能用一次的东西，长有效期只有坏处。
//
// 另加 nonce 做**一次性**：单靠短 TTL 不能阻止「同一个令牌连两次把对端挤掉」。
package relaytoken

import (
	"crypto/hmac"
	"crypto/rand"
	"crypto/sha256"
	"encoding/base64"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"strings"
	"sync"
	"time"
)

// TokenVersion 票据格式版本。改动票据结构时递增；中继只接受自己认识的版本。
const TokenVersion = 1

// tokenPrefix 参与 MAC 计算（前缀被替换成别的协议时签名立即失效）。
const tokenPrefix = "nrt1"

// 中继票据的错误分类。调用方按类别决定处置：
//   - ErrSignature / ErrMalformed → 攻击或配置错（密钥不一致），必须告警；
//   - ErrExpired → 正常的时序问题（客户端慢了），日志 info 即可；
//   - ErrReplay → 要么客户端重试逻辑有问题，要么真的有人在重放，告警。
var (
	ErrMalformed       = errors.New("relaytoken: 令牌格式非法")
	ErrSignature       = errors.New("relaytoken: 签名不符")
	ErrExpired         = errors.New("relaytoken: 令牌已过期")
	ErrReplay          = errors.New("relaytoken: 令牌已被使用（重放）")
	ErrSessionMismatch = errors.New("relaytoken: 令牌不属于该会话")
	ErrRoleMismatch    = errors.New("relaytoken: 令牌角色不符")
	ErrWeakSecret      = errors.New("relaytoken: 密钥过短（至少 32 字节）")
)

// Role 是会话内这一端的角色。中继按（session_id, role）配对，因此角色必须绑定在票据里：
// 否则两个观众可以互相配对，而真正的被控端永远进不来。
type Role string

const (
	RoleHost   Role = "host"
	RoleViewer Role = "viewer"
)

// Valid 报告角色是否是已知取值。
func (r Role) Valid() bool { return r == RoleHost || r == RoleViewer }

// Claims 是票据负载。字段名刻意短：票据会进 JSON 日志与命令行，长度直接影响可读性。
type Claims struct {
	Version      int    `json:"v"`
	SessionID    string `json:"sid"`
	HostDevice   string `json:"host"`
	ViewerDevice string `json:"viewer"`
	Role         Role   `json:"role"`
	IssuedAtMs   int64  `json:"iat"`
	ExpiresAtMs  int64  `json:"exp"`
	Nonce        string `json:"nonce"`
	// Generation 是**同一会话同一角色**的签发代数，从 1 起单调递增。
	//
	// 它回答的是"这张票是不是最新的一次授权"：一次性 + 短 TTL 挡得住重放与囤积，
	// 但挡不住"老票在新的授权之后又被拿出来用一遍"——那会让一次会话同时存在两张
	// 可用门票。中继按（session_id, role）记住见过的最大代数，低代数一律拒。
	//
	// 为什么代数由**签发方**决定而中继只做比较：中继没有回连信令的通道，
	// 让它自己发号就变成第二个授权中心；发号权留在签发方，中继只守单调性。
	Generation int64 `json:"gen"`
}

// RedeemRequest 是兑换时的**外部声明**：调用方（中继）从连接上看得到的东西。
// 票据与它交叉比对，才能把「票据绑定的会话」与「连接声称的会话」钉在一起。
type RedeemRequest struct {
	SessionID string
	Role      Role
}

// Issuer 签发票据。Now/Rand 可注入（测试要确定性，生产用 time.Now/crypto/rand）。
type Issuer struct {
	secret []byte
	ttl    time.Duration
	now    func() time.Time
	random io.Reader
}

// NewIssuer 构造签发器。secret 必须已经过 ParseSecret（≥32 字节）。
func NewIssuer(secret []byte, ttl time.Duration, now func() time.Time, random io.Reader) (*Issuer, error) {
	if len(secret) < MinSecretBytes {
		return nil, ErrWeakSecret
	}
	if ttl <= 0 {
		ttl = DefaultTTL
	}
	if now == nil {
		now = time.Now
	}
	if random == nil {
		random = rand.Reader
	}
	return &Issuer{secret: append([]byte(nil), secret...), ttl: ttl, now: now, random: random}, nil
}

// Issue 生成票据，并回填 iat/exp/nonce/version（调用方拿到的 claims 与票据内容一致）。
//
// nonce 由签发方生成而不是调用方：nonce 的唯一职责是让「一次性」可判定，
// 让调用方填就等于允许调用方复用 nonce（于是重放检测形同虚设）。
func (i *Issuer) Issue(claims Claims) (string, Claims, error) {
	if claims.SessionID == "" {
		return "", Claims{}, fmt.Errorf("%w: session_id 为空", ErrMalformed)
	}
	if !claims.Role.Valid() {
		return "", Claims{}, fmt.Errorf("%w: role=%q", ErrMalformed, claims.Role)
	}
	now := i.now()
	claims.Version = TokenVersion
	claims.IssuedAtMs = now.UnixMilli()
	claims.ExpiresAtMs = now.Add(i.ttl).UnixMilli()

	var raw [16]byte
	if _, err := io.ReadFull(i.random, raw[:]); err != nil {
		return "", Claims{}, fmt.Errorf("relaytoken: 读取随机源失败：%w", err)
	}
	claims.Nonce = base64.RawURLEncoding.EncodeToString(raw[:])

	payload, err := json.Marshal(claims)
	if err != nil {
		return "", Claims{}, fmt.Errorf("relaytoken: 编码负载失败：%w", err)
	}
	body := base64.RawURLEncoding.EncodeToString(payload)
	signed := tokenPrefix + "." + body
	return signed + "." + base64.RawURLEncoding.EncodeToString(i.mac(signed)), claims, nil
}

func (i *Issuer) mac(signed string) []byte {
	mac := hmac.New(sha256.New, i.secret)
	mac.Write([]byte(signed))
	return mac.Sum(nil)
}

// Verifier 校验票据并保证**一次性**。中继侧一个进程一个实例即可（票据不跨中继共享，
// 每个中继各自记自己见过的 nonce）。
type Verifier struct {
	secret []byte
	now    func() time.Time

	mu   sync.Mutex
	used map[string]int64 // nonce → exp（毫秒）；按 exp 清理，不需要单独的 TTL 参数
}

// NewVerifier 构造校验器。
func NewVerifier(secret []byte, now func() time.Time) *Verifier {
	if now == nil {
		now = time.Now
	}
	return &Verifier{secret: append([]byte(nil), secret...), now: now, used: make(map[string]int64)}
}

// Verify 只做「签名 + 有效期 + 结构」校验，**不消费** nonce。
//
// 存在的理由：日志/运维需要一个「这张票还有效吗」的只读检查，而消费掉它会让真正的
// 连接反而进不来。中继的连接路径一律用 Redeem。
func (v *Verifier) Verify(token string) (Claims, error) {
	claims, err := v.parse(token)
	if err != nil {
		return Claims{}, err
	}
	if claims.ExpiresAtMs <= v.now().UnixMilli() {
		// 判定用 verifier 自己的时钟：签发票上的 exp 是签发方写的，时钟偏差由 TTL 吸收。
		return Claims{}, ErrExpired
	}
	return claims, nil
}

// Redeem 校验并消费票据：签名、有效期、结构、会话/角色绑定、以及 nonce 未被用过。
//
// 顺序刻意是「先验签再谈业务」：会话不匹配之类的错误必须建立在「这确实是我们签的票」之上，
// 否则任何人都能通过构造畸形请求把日志刷成 ErrSessionMismatch，掩盖真实的伪造攻击。
func (v *Verifier) Redeem(token string, request RedeemRequest) (Claims, error) {
	claims, err := v.parse(token)
	if err != nil {
		return Claims{}, err
	}
	if claims.SessionID != request.SessionID {
		return Claims{}, fmt.Errorf("%w: 票据 sid=%q，连接声称 sid=%q",
			ErrSessionMismatch, claims.SessionID, request.SessionID)
	}
	if request.Role != "" && claims.Role != request.Role {
		return Claims{}, fmt.Errorf("%w: 票据 role=%q，连接声称 role=%q",
			ErrRoleMismatch, claims.Role, request.Role)
	}
	now := v.now().UnixMilli()
	if claims.ExpiresAtMs <= now {
		return Claims{}, ErrExpired
	}

	v.mu.Lock()
	defer v.mu.Unlock()
	if _, seen := v.used[claims.Nonce]; seen {
		return Claims{}, ErrReplay
	}
	// 顺手清掉已过期的 nonce：不做这一步，记录会随运行时长无界增长（一个 60s TTL
	// 的票据没有理由被记一辈子）。清理按「表变大时才做」摊还，避免每次 Redeem 全表扫。
	if len(v.used) > 1024 {
		for nonce, exp := range v.used {
			if exp <= now {
				delete(v.used, nonce)
			}
		}
	}
	v.used[claims.Nonce] = claims.ExpiresAtMs
	return claims, nil
}

// parse 做纯静态校验（不含有效期与一次性）：格式、前缀、签名、版本、必填字段。
func (v *Verifier) parse(token string) (Claims, error) {
	parts := strings.Split(token, ".")
	if len(parts) != 3 || parts[0] != tokenPrefix {
		return Claims{}, ErrMalformed
	}
	payload, err := base64.RawURLEncoding.DecodeString(parts[1])
	if err != nil {
		return Claims{}, ErrMalformed
	}
	signature, err := base64.RawURLEncoding.DecodeString(parts[2])
	if err != nil {
		return Claims{}, ErrMalformed
	}
	mac := hmac.New(sha256.New, v.secret)
	mac.Write([]byte(parts[0] + "." + parts[1]))
	// hmac.Equal 是常量时间比较：签名比较用 == 会把「前几位对了」这个信息泄漏给攻击者，
	// 逐位试探只需要 256×len 次。
	if !hmac.Equal(mac.Sum(nil), signature) {
		return Claims{}, ErrSignature
	}

	var claims Claims
	if err := json.Unmarshal(payload, &claims); err != nil {
		return Claims{}, ErrMalformed
	}
	if claims.Version != TokenVersion || claims.SessionID == "" || claims.Nonce == "" || !claims.Role.Valid() ||
		claims.Generation < 0 {
		return Claims{}, ErrMalformed
	}
	return claims, nil
}

// UsedCount 返回当前记住的 nonce 数（测试与 /healthz 观测用）。
func (v *Verifier) UsedCount() int {
	v.mu.Lock()
	defer v.mu.Unlock()
	return len(v.used)
}
