// 命令 devcert：生成**开发/测试专用**的自签证书链与服务端 SPKI pin。
//
// 只用于本机联调、冒烟脚本与自动化测试；生产证书由运维 PKI 签发。
// 私钥写到 `build/`（已 gitignore）或显式 `-out` 目录，**不要提交进仓库**。
//
// 用法：
//
//	go run ./cmd/devcert -out ../../build/dev-tls -hosts 127.0.0.1,localhost
//
// 输出（stdout，供脚本 grep）：
//
//	ca=<path>
//	cert=<path>
//	key=<path>
//	pin=<64 位小写 hex>
//
// 该 pin 就是客户端 `--tls-pin` 要填的值（与 internal/secure 的算法一致：
// 对**叶子证书**的 SubjectPublicKeyInfo 做 SHA-256，而不是对整张证书）。
package main

import (
	"flag"
	"fmt"
	"os"
	"strings"

	"nycdesk/signaling/internal/secure/devcert"
)

func main() {
	out := flag.String("out", "", "输出目录（必填；建议 build/dev-tls 或 reports/evidence/dev-tls）")
	hosts := flag.String("hosts", "127.0.0.1,localhost", "证书 SAN 列表（逗号分隔，IP 与 DNS 可混排）")
	flag.Parse()

	if strings.TrimSpace(*out) == "" {
		fmt.Fprintln(os.Stderr, "devcert: 必须指定 -out 目录（避免把私钥写到当前目录被误提交）")
		os.Exit(2)
	}

	bundle, err := devcert.Generate(splitHosts(*hosts))
	if err != nil {
		fmt.Fprintf(os.Stderr, "devcert: 生成证书失败：%v\n", err)
		os.Exit(1)
	}
	caPath, certPath, keyPath, err := devcert.Write(*out, bundle)
	if err != nil {
		fmt.Fprintf(os.Stderr, "devcert: 写文件失败：%v\n", err)
		os.Exit(1)
	}

	// 一行一个 key=value：脚本用 `sed -n 's/^pin=//p'` 取，人不需要会读 PEM。
	fmt.Printf("ca=%s\n", caPath)
	fmt.Printf("cert=%s\n", certPath)
	fmt.Printf("key=%s\n", keyPath)
	fmt.Printf("pin=%s\n", bundle.PinHex)
	fmt.Printf("hosts=%s\n", strings.Join(bundle.Hosts, ","))
}

// splitHosts 切分并去空白（脚本里 `-hosts "a, b"` 很常见）。
func splitHosts(csv string) []string {
	parts := strings.Split(csv, ",")
	out := make([]string, 0, len(parts))
	for _, part := range parts {
		if trimmed := strings.TrimSpace(part); trimmed != "" {
			out = append(out, trimmed)
		}
	}
	return out
}
