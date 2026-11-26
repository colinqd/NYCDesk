package main

import (
	"flag"
	"fmt"
	"os"
	"time"

	"nycdesk/signaling/internal/endpointconfig"
	"nycdesk/signaling/internal/manifesttrust"
	"nycdesk/signaling/internal/pinmanifest"
)

// manifestFlags manifest 信任相关的命令行开关。
type manifestFlags struct {
	manifestPath string
	storePath    string
	// 以下两个只在 `-tags dev` 构建里会被赋值（见 devflags_dev.go）。
	devTrust  bool
	keysPath  string
	requested bool
}

// registerManifestFlags 注册生产构建下存在的开关。
func registerManifestFlags(set *flag.FlagSet, flags *manifestFlags) {
	set.StringVar(&flags.manifestPath, "manifest", "",
		"签名 manifest 路径（给了之后 host/port/pins 全部来自它；省略=没下发）")
	set.StringVar(&flags.storePath, "manifest-store", "",
		"上次已验证副本路径（省略=与 manifest 同目录的 endpoint.last-good.json）")
	registerDevManifestFlags(set, flags)
}

// trustModeRequested 开发构建下 `--dev-trust` 单独也能开启信任取值（没有 manifest 时用它）。
func (f *manifestFlags) trustModeRequested() bool { return f.devTrust }

// resolve 取一份可信的端点配置。ok=false 表示这次没走 manifest 信任（保持旧行为）。
func (f *manifestFlags) resolve(now time.Time) (endpointconfig.Endpoint, bool, error) {
	if !f.requested {
		return endpointconfig.Endpoint{}, false, nil
	}
	keys, err := manifestKeys(f.keysPath)
	if err != nil {
		return endpointconfig.Endpoint{}, false, err
	}
	storePath := f.storePath
	if storePath == "" {
		storePath = manifesttrust.LastGoodPath(f.manifestPath)
	}
	result, err := manifesttrust.Resolve(now, manifesttrust.Options{
		ManifestPath: f.manifestPath,
		StorePath:    storePath,
		Keys:         keys,
		DevTrust:     f.devTrust,
		DevDocument:  devTrustDocument(),
	})
	if err != nil {
		return endpointconfig.Endpoint{}, false, err
	}
	// 日志只报 key_id / 来源 / 条数：pin 值本身不上日志（与既有口径一致）。
	// 这三样是「客户端到底信了谁」的唯一线索，缺一项都要靠读源码回答。
	fmt.Fprintf(os.Stderr, "manifest: key_id=%s pin_source=%s 版本=%d pin数=%d 会话pin数=%d\n",
		orDash(result.KeyID), result.Source, result.Config.Version,
		len(result.Config.Endpoints[0].Pins), len(result.Config.Endpoints[0].SessionPins))
	if result.DevTrust() {
		fmt.Fprintln(os.Stderr, "!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!")
		fmt.Fprintln(os.Stderr, "!! devtrust=on：正在使用未签名的开发信任值（仅限本地开发/联调）")
		fmt.Fprintln(os.Stderr, "!! 这次连接的 pin 不是来自任何签名 manifest，任何人都能冒充服务端")
		fmt.Fprintln(os.Stderr, "!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!")
	}
	if result.Rejected != nil {
		fmt.Fprintf(os.Stderr, "manifest: 候选被拒后回退（%s）：%v\n", result.Source, result.Rejected)
	}
	return result.Config.Endpoints[0], true, nil
}

func orDash(value string) string {
	if value == "" {
		return "-"
	}
	return value
}

// manifestKeys 内置公钥表；开发构建下可整体替换成文件里的那一张。
//
// 为什么是"替换"而不是"叠加"：叠加会让"这把 key 从哪来"在日志里说不清，
// 而信任锚的来源恰恰是最需要一句话讲明白的东西。内置表非空时拒绝替换，
// 也就是"随版本发布的公钥表不允许被本地文件改写"。
func manifestKeys(extraPath string) (*pinmanifest.KeySet, error) {
	keys, err := manifesttrust.BuiltinKeys()
	if err != nil {
		return nil, fmt.Errorf("内置 manifest 公钥表损坏：%w", err)
	}
	if extraPath == "" {
		return keys, nil
	}
	if keys.Len() > 0 {
		return nil, fmt.Errorf("本构建已有 %d 把内置验签公钥，拒绝用 %s 替换（生产构建不接受本地信任锚）",
			keys.Len(), extraPath)
	}
	extra, err := manifesttrust.LoadKeyFile(extraPath)
	if err != nil {
		return nil, err
	}
	fmt.Fprintf(os.Stderr, "manifest: 验签公钥来自 %s（仅联调用，不得用于生产）\n", extraPath)
	return extra, nil
}
