//go:build dev

// 开发构建（`go build -tags dev`）专属：`--dev-trust` 与 `--manifest-keys` 只在这里存在。
//
// 文件本身被 build tag 排除在生产构建之外，所以**开发 pin 常量不会进生产二进制**。
// 这与三端其它两处的做法一致（Android 用 BuildConfig.DEBUG、桌面用 kReleaseMode），
// 都是"生产里不存在"而不是"生产里运行期关掉"。
package main

import "flag"

// devEndpointDocument 开发信任值：现役 devcert 签出的开发身份。
//
// 未签名——它的用法就是 devtrust=on 时**替代**签名 manifest，等价于旧版本里
// 内嵌在源码里的那两个常量。区别在于它现在只在一个显式开关背后、只在开发构建里、
// 且启动会打出四行醒目告警。
//
// pins = devcert 中间 CA（自签根）的 SPKI；session_pins = devcert 叶子的 SPKI。
const devEndpointDocument = `{"schema":1,"version":20261126,"endpoints":[{"host":"signal.aisvr.asia",` +
	`"port":3000,"pins":["c4086715c4d1ebb1570bc104892f94b8ba0fddd517b9b2655186a94ab303b559"],` +
	`"session_pins":["7a6707d8933ea52dd50cdce1429746d8fa1b354332caf4012341e2224faddc80"]}],` +
	`"valid_from":"2026-11-26T00:00:00Z","valid_until":"2099-12-31T00:00:00Z",` +
	`"signing_key_id":null,"signature":null}`

func registerDevManifestFlags(set *flag.FlagSet, flags *manifestFlags) {
	set.BoolVar(&flags.devTrust, "dev-trust", false,
		"开发模式：没有任何 manifest 时使用内置开发信任值（仅 -tags dev 构建；会打印醒目告警）")
	set.StringVar(&flags.keysPath, "manifest-keys", "",
		"额外的 manifest 验签公钥文件（仅 -tags dev 构建；联调用）")
}

func devTrustDocument() []byte {
	return []byte(devEndpointDocument)
}
