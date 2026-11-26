package relaytoken

import (
	"encoding/base64"
	"encoding/hex"
	"fmt"
	"os"
	"strings"
	"time"
)

const (
	// MinSecretBytes HMAC-SHA256 的密钥下限 = 摘要长度。短于此的密钥把 256 位安全性
	// 降到密钥本身的熵，而票据有效期只有 60s —— 没有理由在这里省。
	MinSecretBytes = 32

	// DefaultTTL 中继授权的默认有效期。定成 60s 是「够慢客户端重试一次、不够被
	// 长期囤积」的折中：票据一旦签发就只等一次连接，60s 之后它自己失效。
	DefaultTTL = 60 * time.Second
)

// ParseSecret 把配置里的密钥文本解析成原始字节。
//
// 三种形态，按顺序判定（顺序固定才能让运维的可复现性成立）：
//  1. 64 个 hex 字符 → 32 字节（推荐：无歧义、可肉眼比对前 8 位）；
//  2. base64（标准或 URL 字母表，带不带 padding 都行）→ 解码结果 ≥32 字节；
//  3. 原始字节 ≥32 字节（环境变量里直接塞 32 个随机字符）。
//
// 为什么允许三种而不是只认一种：密钥是运维在部署现场生成的，加密钥格式的失败
// 只会变成"服务起不来然后有人手工把密钥转一遍"，反而更容易被塞进脚本明文。
func ParseSecret(raw []byte) ([]byte, error) {
	text := strings.TrimSpace(string(raw))
	if text == "" {
		return nil, ErrWeakSecret
	}
	if len(text) == 64 {
		if decoded, err := hex.DecodeString(text); err == nil {
			return decoded, nil
		}
	}
	for _, encoding := range []*base64.Encoding{
		base64.StdEncoding, base64.RawStdEncoding, base64.URLEncoding, base64.RawURLEncoding,
	} {
		if decoded, err := encoding.DecodeString(text); err == nil && len(decoded) >= MinSecretBytes {
			return decoded, nil
		}
	}
	if len(text) < MinSecretBytes {
		return nil, fmt.Errorf("%w: 实际 %d 字节", ErrWeakSecret, len(text))
	}
	return []byte(text), nil
}

// LoadSecretFromEnv 读环境变量并解析。
//
// 为什么密钥只走环境变量/文件、不走命令行 flag：flag 会出现在进程列表（`ps`/任务管理器）
// 与 shell 历史里，而中继票据密钥能伪造任意会话的入场票。
func LoadSecretFromEnv(name string) ([]byte, error) {
	value, ok := os.LookupEnv(name)
	if !ok || strings.TrimSpace(value) == "" {
		return nil, fmt.Errorf("relaytoken: 环境变量 %s 未设置", name)
	}
	secret, err := ParseSecret([]byte(value))
	if err != nil {
		return nil, fmt.Errorf("relaytoken: %s 非法：%w", name, err)
	}
	return secret, nil
}

// LoadSecretFromFile 读密钥文件（权限交给部署侧：systemd 的 LoadCredential 或 0600）。
// 文件里允许尾随换行（openssl rand -hex 32 > secret 的天然产物）。
func LoadSecretFromFile(path string) ([]byte, error) {
	raw, err := os.ReadFile(path)
	if err != nil {
		return nil, fmt.Errorf("relaytoken: 读取密钥文件 %s 失败：%w", path, err)
	}
	secret, err := ParseSecret(raw)
	if err != nil {
		return nil, fmt.Errorf("relaytoken: 密钥文件 %s 非法：%w", path, err)
	}
	return secret, nil
}
