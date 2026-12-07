package upgradeapply

import (
	"context"
	"os/exec"
)

// execCommandReal 单独一层，是为了让 ExecRunner 的行为在单测里可替换；
// 生产路径只在这里碰 os/exec。
func execCommandReal(ctx context.Context, name string, args ...string) *exec.Cmd {
	return exec.CommandContext(ctx, name, args...)
}
