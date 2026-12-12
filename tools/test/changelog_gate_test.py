#!/usr/bin/env python3
"""changelog 门禁的两条回归（COL-176 收尾时拉回的 tag 可达性缺陷）。

背景（2026-12-12 实测）：`v0.6.1` 的 tag 已推到 origin（指向整合线上的 `eb1d5d06`），
而 main 的 `CHANGELOG.md` 还没有 0.6.1 段。`tools/release/changelog.sh` 原来用
`git tag -l` 枚举**所有** tag，于是从 main 切出的任何 PR 都会生成一段本分支根本没有的
0.6.1 段，`checks` 跟着红——红的原因不是代码，而是「别人先打了 tag」。

判据：**只有 HEAD 可达的 tag 参与分段**（不可达的 tag 不属于这段历史）。

两条用例，都要真实执行：

  ① `non_ancestor_tag_ignored`：仓库里存在一个不是 HEAD 祖先的 tag，
     `CHANGELOG.md` 与可达历史一致 → 门禁必须 **PASS**（修复前这条是红的）；
  ② `hand_edited_history_still_red`：手改一段已打 tag 的历史段 → 门禁必须 **FAIL**
     （修复不许把 guard 削弱）。

不需要真 git-cliff：用确定性 shim 顶替（`--version` 照样打印 2.14.2，正文按 `git log`
生成），所以这条用例在任何机器上都能跑，不依赖网络与外部二进制。

用法：python tools/test/changelog_gate_test.py
"""

from __future__ import annotations

import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
GATE = ROOT / "tools" / "ci" / "changelog_gate.sh"
CONFIG = ROOT / "cliff.toml"
NO_GIT_BASH_REASON = (
    "找不到可用的 Git Bash（已拒绝 System32 里的 WSL 启动器：它会把 C: 路径当不存在）。"
)

# git-cliff 的确定性替身：版本行必须让门禁的 pin 校验通过，正文按传入的 `prev..end` 区间
# 从 git log 生成 —— 段头格式只要与自身一致，`--check` 的逐字节比对就有意义。
CLIFF_SHIM = """#!/usr/bin/env bash
set -euo pipefail
tag=""
range=""
while [ $# -gt 0 ]; do
  case "$1" in
    --version) echo "git-cliff 2.14.2"; exit 0 ;;
    --config|--strip) shift 2 ;;
    --tag) tag="$2"; shift 2 ;;
    *) range="$1"; shift ;;
  esac
done
printf '## [%s] - 1970-01-01\\n\\n' "$tag"
git log --format='- %s (%h)' "$range"
"""


def _bash() -> str:
    """Git Bash 的绝对路径。

    为什么不能直接写 `bash`：Windows 上 PATH 里的 bash.exe 首先是 System32 的 WSL 启动器，
    它会把 `C:/...` 当不存在，脚本 0 秒就死（tools/ci/verify.py 的同一条教训）。
    """
    if sys.platform != "win32":
        return shutil.which("bash") or "bash"
    candidate = Path(os.environ.get("ProgramFiles", r"C:\Program Files")) / "Git" / "bin" / "bash.exe"
    if candidate.is_file():
        return str(candidate)
    found = shutil.which("bash")
    if found and "System32" not in found:
        return found
    raise RuntimeError(NO_GIT_BASH_REASON)


def run(command: list[str], cwd: Path, env: dict[str, str]) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        command,
        cwd=cwd,
        env=env,
        capture_output=True,
        encoding="utf-8",
        errors="replace",
        check=False,
    )


def prepare(base: Path) -> tuple[Path, dict[str, str]]:
    """造一棵「两个 tag + 一段历史 + 一份正确的 CHANGELOG.md」的小仓库。"""
    repo = base / "repo"
    repo.mkdir()
    shutil.copy(CONFIG, repo / "cliff.toml")
    (repo / "VERSION").write_text("0.1.1\n", encoding="utf-8")
    (repo / "CHANGELOG.md").write_text("", encoding="utf-8")

    def git(*args: str) -> None:
        subprocess.run(["git", *args], cwd=repo, check=True, capture_output=True)

    git("init", "-q")
    git("config", "user.email", "gate@example.com")
    git("config", "user.name", "gate")
    (repo / "a.txt").write_text("a\n", encoding="utf-8")
    git("add", "a.txt", "VERSION", "CHANGELOG.md")
    git("commit", "-q", "-m", "feat: 第一个版本")
    git("tag", "-a", "v0.1.0", "-m", "v0.1.0")
    (repo / "b.txt").write_text("b\n", encoding="utf-8")
    git("add", "b.txt")
    git("commit", "-q", "-m", "fix: 第二个版本")
    git("tag", "-a", "v0.1.1", "-m", "v0.1.1")

    shim = base / "git-cliff-shim"
    shim.write_text(CLIFF_SHIM, encoding="utf-8")
    shim.chmod(0o755)
    env = os.environ.copy()
    env["GIT_CLIFF"] = str(shim).replace("\\", "/")
    env.pop("PYTHONIOENCODING", None)

    # 用生成器写出一份「与可达历史一致」的 CHANGELOG.md（这就是绿状态的基线）。
    made = run([_bash(), str(ROOT / "tools" / "release" / "changelog.sh")], cwd=repo, env=env)
    if made.returncode != 0:
        raise RuntimeError(f"生成基线 CHANGELOG 失败：{made.stdout}\n{made.stderr}")
    return repo, env


def gate(repo: Path, env: dict[str, str]) -> subprocess.CompletedProcess[str]:
    # --root 是测试专用入口：门禁切到给定仓库、且不再递归跑自测。
    return run([_bash(), str(GATE), "--root", str(repo).replace("\\", "/")], cwd=repo, env=env)


def case_non_ancestor_tag(repo: Path, env: dict[str, str]) -> tuple[bool, str]:
    """不是 HEAD 祖先的 tag 不许参与分段（修复前：门禁红）。"""
    detached = run(["git", "rev-parse", "HEAD"], cwd=repo, env=env).stdout.strip()
    subprocess.run(["git", "checkout", "-q", "--detach", detached], cwd=repo, check=True, capture_output=True)
    (repo / "side.txt").write_text("side\n", encoding="utf-8")
    subprocess.run(["git", "add", "side.txt"], cwd=repo, check=True, capture_output=True)
    subprocess.run(["git", "commit", "-q", "-m", "chore: 另一条线上的提交"], cwd=repo, check=True, capture_output=True)
    subprocess.run(["git", "tag", "-a", "v9.9.9", "-m", "v9.9.9"], cwd=repo, check=True, capture_output=True)
    subprocess.run(["git", "checkout", "-q", "-"], cwd=repo, check=True, capture_output=True)

    result = gate(repo, env)
    ok = result.returncode == 0
    detail = (result.stdout + result.stderr).strip().splitlines()
    return ok, (detail[-1] if detail else "(无输出)")


def case_hand_edited_history(repo: Path, env: dict[str, str]) -> tuple[bool, str]:
    """手改历史段必须仍然红（同一个仓库，改完不放回）。"""
    changelog = repo / "CHANGELOG.md"
    text = changelog.read_text(encoding="utf-8")
    if "fix: 第二个版本" not in text:
        raise RuntimeError("生成的 CHANGELOG 里找不到可改的历史行")
    changelog.write_text(text.replace("fix: 第二个版本", "fix: 被手改过的一行"), encoding="utf-8")

    result = gate(repo, env)
    ok = result.returncode != 0
    detail = (result.stdout + result.stderr).strip().splitlines()
    return ok, (detail[-1] if detail else "(无输出)")


def main() -> int:
    failures: list[str] = []
    with tempfile.TemporaryDirectory(prefix="nycdesk-changelog-") as tmp:
        base = Path(tmp)
        repo, env = prepare(base)
        ok, detail = case_non_ancestor_tag(repo, env)
        print(f"[{'PASS' if ok else 'FAIL'}] non_ancestor_tag_ignored {detail}")
        if not ok:
            failures.append("non_ancestor_tag_ignored")
        ok, detail = case_hand_edited_history(repo, env)
        print(f"[{'PASS' if ok else 'FAIL'}] hand_edited_history_still_red {detail}")
        if not ok:
            failures.append("hand_edited_history_still_red")

    print(f"changelog-gate 用例：{'全部通过' if not failures else '失败 ' + ', '.join(failures)}")
    return 0 if not failures else 1


if __name__ == "__main__":
    sys.exit(main())
