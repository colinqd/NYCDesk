package pinmanifest

import (
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/x509"
	"encoding/pem"
	"fmt"
	"os"
)

// ReadPEMBlock 读文件的第一块 PEM。
//
// 私钥与公钥的读取都走它：这个骨架里最容易漏的是"文件不存在"与"不是 PEM"两种失败
// 必须给出不同的原因 —— 前者是配置/部署问题，后者是拿错了文件。
func ReadPEMBlock(path string) (*pem.Block, error) {
	data, err := os.ReadFile(path)
	if err != nil {
		return nil, fmt.Errorf("读 %s 失败：%w", path, err)
	}
	block, _ := pem.Decode(data)
	if block == nil {
		return nil, fmt.Errorf("%s 不是 PEM", path)
	}
	return block, nil
}

// LoadPublicKeyPEM 读一个 PKIX（"PUBLIC KEY"）PEM 公钥，只接受 P-256。
//
// 放在这里而不是各命令自己读一遍：pin manifest 与升级 manifest 用同一个格式、
// 同一条曲线约束。两处各写一份的直接后果是只有一处会记得拒绝 P-384。
func LoadPublicKeyPEM(path string) (*ecdsa.PublicKey, error) {
	block, err := ReadPEMBlock(path)
	if err != nil {
		return nil, err
	}
	parsed, err := x509.ParsePKIXPublicKey(block.Bytes)
	if err != nil {
		return nil, fmt.Errorf("%s 不是 PKIX 公钥：%w", path, err)
	}
	key, ok := parsed.(*ecdsa.PublicKey)
	if !ok || key.Curve != elliptic.P256() {
		return nil, fmt.Errorf("%s 不是 P-256 公钥（契约只认 P-256）", path)
	}
	return key, nil
}
