package upgradecmd

import (
	"fmt"
	"strings"

	"nycdesk/signaling/internal/upgradeapply"
)

// applyPreview 是 `--apply --dry-run` 唯一的产物。
//
// 它只由 Options 的**静态字段**算出（Files 与它们的 Unit），绝不调用 Download / Runner /
// Health —— 这就是"预演零副作用"这条承诺的实现方式：那三类调用在 Apply 里分别负责下载、
// 原子替换/重启与健康检查，预演里一个都不许碰。测试用带计数器的替身断言它们零次。
type applyPreview struct {
	Files []upgradeapply.File
	Units []string
}

// previewApply 把 apply 的那一份配置翻成"将要发生什么"，不动磁盘、不碰网络。
func previewApply(options upgradeapply.Options) applyPreview {
	preview := applyPreview{Files: options.Files}
	seen := make(map[string]bool, len(options.Files))
	for _, file := range options.Files {
		if file.Unit == "" || seen[file.Unit] {
			continue
		}
		seen[file.Unit] = true
		preview.Units = append(preview.Units, file.Unit)
	}
	return preview
}

func report(result Result, asJSON bool, preview *applyPreview) {
	if asJSON {
		suffix := ""
		if preview != nil {
			suffix = fmt.Sprintf(`"dry_run":true,"would_replace":[%s],"would_restart":[%s]`,
				jsonFiles(preview.Files), jsonStrings(preview.Units))
		}
		fields := fmt.Sprintf(`{"current":%q,"components":{%s},"upgrade_available":%t,"version":%q,"platform":%q,"sha256":%q,"size":%d`,
			result.Current.String(), jsonPairs(result.Components), result.Plan.Upgrade,
			result.Plan.Manifest.Version.String(), result.Plan.Artifact.Platform,
			result.Plan.Artifact.SHA256, result.Plan.Artifact.Size)
		if suffix != "" {
			fields += "," + suffix
		}
		fmt.Println(fields + "}")
		return
	}
	// 运维在服务器上核对时只看这三行：本机是什么、清单是什么、要不要升。
	fmt.Printf("current_version=%s    # 本机组件版本（signaling/muxd/relay，必须一致）\n", result.Current)
	fmt.Printf("manifest_version=%s   # 清单版本 channel=%s platform=%s\n",
		result.Plan.Manifest.Version, result.Plan.Manifest.Channel, result.Plan.Artifact.Platform)
	available := "no"
	if result.Plan.Upgrade {
		available = "yes"
	}
	fmt.Printf("upgrade_available=%s\n", available)
	fmt.Printf("components=%s\n", jsonPairs(result.Components))
	if result.Plan.Upgrade {
		fmt.Printf("artifact=%s\nsha256=%s\nsize=%d\n",
			result.Plan.Artifact.URL, result.Plan.Artifact.SHA256, result.Plan.Artifact.Size)
	}
	if preview != nil {
		// 预演要能当报告读：谁换成谁、哪些单元会被重启，一眼看全。
		fmt.Printf("dry_run=yes                  # 未下载产物、未建临时目录、未写 journal、未重启任何单元\n")
		for _, file := range preview.Files {
			fmt.Printf("would_replace=%s -> %s（单元 %s）\n", file.Name, file.Target, file.Unit)
		}
		fmt.Printf("would_restart=%s\n", strings.Join(preview.Units, ","))
		fmt.Printf("dry_run_note=内容与线上相同的文件在真跑时会被跳过（要下载后才判断），所以上面是候选替换\n")
	}
}

// jsonFiles 把替换计划写成 JSON 数组；与 `--json` 的其它字段同一行输出，脚本可直接取。
func jsonFiles(files []upgradeapply.File) string {
	parts := make([]string, 0, len(files))
	for _, file := range files {
		parts = append(parts, fmt.Sprintf(`{"name":%q,"target":%q,"unit":%q}`, file.Name, file.Target, file.Unit))
	}
	return strings.Join(parts, ",")
}

func jsonStrings(values []string) string {
	parts := make([]string, 0, len(values))
	for _, value := range values {
		parts = append(parts, fmt.Sprintf("%q", value))
	}
	return strings.Join(parts, ",")
}
