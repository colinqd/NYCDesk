package upgradeapply

// SHA256SUMS 的解析（生产者是打包脚本里的 `sha256sum`，消费者是 unpackVerified）。
//
// 2026-12-07 生产上第一次真 `--apply` 就失败在这里：
//
//	APPLY-FAILED: upgradeapply: 解包失败: SHA256SUMS 提到 *bin/muxd-linux-amd64，但包里没有它
//
// 包内清单是 `cd stage && sha256sum bin/* > SHA256SUMS` 生成的，而 sha256sum 输出有三种
// 会被误当成文件名一部分的东西：
//
//  1. 二进制模式的前缀 `*`（`<hex> *bin/x`；GNU coreutils 在 MSYS/Windows 上默认就是它）；
//  2. coreutils 的整行转义标记：文件名里出现反斜杠/换行时，**整行**前面加一个 `\`，
//     文件名里的 `\` 再转义成 `\\`、换行写成 `\n`；
//  3. MSYS 把路径回显成 `bin\muxd-linux-amd64`（tar 成员名永远是 `bin/muxd-linux-amd64`）。
//
// 第一版按 strings.Fields 取第二段，于是 `*bin/...` 被当成字面文件名，查不到就报"包里没有它"。
// 当时用例里的 SHA256SUMS 是**手写**的（`<hex>  ./bin/x`，文本模式、带 `./`），
// 所以生产者和消费者各自都绿，接缝没人测 —— 见 script_bundle_test.go。

import (
	"path"
	"strings"
)

// sumsEntry 解析 `sha256sum` 的一行；不认识的行（空行、注释、摘要格式不对）返回 ok=false。
func sumsEntry(line string) (digest, name string, ok bool) {
	line = strings.TrimRight(line, "\r")
	trimmed := strings.TrimSpace(line)
	if trimmed == "" || strings.HasPrefix(trimmed, "#") {
		return "", "", false
	}
	escaped := false
	if strings.HasPrefix(trimmed, `\`) {
		trimmed = trimmed[1:]
		escaped = true
	}
	// 摘要与文件名之间是**空白串**（空格或 tab，长度不固定），文件名自身不含前导空白。
	cut := strings.IndexAny(trimmed, " \t")
	if cut <= 0 {
		return "", "", false
	}
	digest = trimmed[:cut]
	if len(digest) != 64 || !isHexLower(digest) {
		return "", "", false
	}
	name = strings.TrimSpace(trimmed[cut+1:])
	// 二进制模式在文件名前加 `*`。
	name = strings.TrimPrefix(name, "*")
	if escaped {
		name = unescapeSumsName(name)
	}
	// tar 成员名永远用 `/`：MSYS 回显的 `bin\muxd-linux-amd64` 指的是同一个成员。
	name = strings.ReplaceAll(name, `\`, "/")
	name = path.Clean(strings.TrimPrefix(name, "./"))
	if name == "" || name == "." {
		return "", "", false
	}
	return digest, name, true
}

// unescapeSumsName 还原 coreutils 对文件名的转义（只处理它实际会产出的三种）。
func unescapeSumsName(name string) string {
	var out strings.Builder
	for i := 0; i < len(name); i++ {
		if name[i] == '\\' && i+1 < len(name) {
			switch name[i+1] {
			case '\\':
				out.WriteByte('\\')
				i++
				continue
			case 'n':
				out.WriteByte('\n')
				i++
				continue
			case 'r':
				out.WriteByte('\r')
				i++
				continue
			}
		}
		out.WriteByte(name[i])
	}
	return out.String()
}

func isHexLower(text string) bool {
	for _, char := range text {
		if !(char >= '0' && char <= '9' || char >= 'a' && char <= 'f') {
			return false
		}
	}
	return true
}
