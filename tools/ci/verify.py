#!/usr/bin/env python3
"""按「受影响」或「全量」跑验证车道，并用内容摘要复用上次通过的结果。

为什么要有它：`ci_local.sh` 与远端 CI 是**全量**——它为「CI 红必须能在本机复现」而存，
不以「每次改动都跑一遍全部」为目的。一个典型小改动要跑 19 个步骤、本机实测约 16 分钟，
其中绝大部分与被改的那行代码无关：改一个 Dart 文件也会跑 Android 1406 例、MinGW 88 例、
msvc 33 例、Go race、还有 101 秒的门禁编码矩阵。

这里的判据不靠人记清单，而靠**内容**：

  * 车道（= steps.json 的 job）与步骤各声明自己的输入前缀（`affected.json`）；
  * 改动路径与输入前缀求交，得到受影响的步骤；一条车道一条步骤都没命中就不跑；
  * 每条车道算一个摘要：输入下**每个文件的 sha256** + 步骤命令 + 本工具与两份清单自身的 sha256
    + 工具链版本。摘要相同、上次是 PASS、产物还在 → `REUSED`，不重跑。

所以「同一件事被跑两遍」不可能靠记得住来避免：输入没变摘要就不变，输入变了摘要必然变。
摘要落在共享目录（默认 `D:/CapyData/cache/nycdesk-verify`），同一台机器上第二条线程只要
工作树内容一致就直接命中。

两档用法：
    python tools/ci/verify.py --affected <BASE_SHA>   # 迭代期：只跑受影响的车道/步骤，允许复用
    python tools/ci/verify.py --full                  # 收尾/合并前：全部车道全部步骤，不复用

`--full` 刻意不复用：收尾那一轮要的就是「这些命令现在真的跑过一遍」这个事实本身。
`--affected` 的绿**不构成全绿证据**（与 runall 的 `PARTIAL:` 同一约定，末行固定声明）。

用法：
    python tools/ci/verify.py --affected main
    python tools/ci/verify.py --affected HEAD~1 --explain   # 每条车道为何入选
    python tools/ci/verify.py --full --json
    python tools/ci/verify.py --only flutter                # 单条车道（定向红/绿）
    python tools/ci/verify.py --status                      # 缓存里有什么
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import subprocess
import sys
import time
from datetime import datetime, timezone
from pathlib import Path

_HERE = Path(__file__).resolve().parent
REPO_ROOT_DEFAULT = _HERE.parents[1]
# 清单与执行器一律从**被验证的那棵树**（--root）解析；`_HERE` 只用于定位本脚本默认的 root。

# 本工具与两份清单自己的内容进摘要：改了判据或改了命令，旧结果自动失效。
_SELF_FILES = ("tools/ci/verify.py", "tools/ci/affected.json", "tools/ci/steps.json")


# 被别的脚本 import 时（tools/test/verify_test.py），CI 目录不在 sys.path 上。
if str(_HERE) not in sys.path:
    sys.path.insert(0, str(_HERE))
import ci_step  # noqa: E402  （workflow 解析只此一份实现）


def _configure_utf8_output() -> None:
    for stream in (sys.stdout, sys.stderr):
        reconfigure = getattr(stream, "reconfigure", None)
        if reconfigure is not None:
            reconfigure(encoding="utf-8", errors="replace")


def _sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for block in iter(lambda: handle.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def _git(root: Path, *args: str) -> str:
    result = subprocess.run(
        ["git", *args], cwd=root, capture_output=True, text=True, encoding="utf-8", errors="replace", check=False
    )
    if result.returncode != 0:
        raise SystemExit(f"git {' '.join(args)} 失败：{result.stderr.strip()}")
    return result.stdout


def tree_files(root: Path) -> list[str]:
    """参与验证的文件（已跟踪 + 未跟踪但未被忽略）。

    刻意不用目录遍历：遍历会把 `build/`、`.dart_tool/` 这些产物算进输入，
    于是改一行源码之后摘要也永远在变，复用等于没做。
    """
    tracked = _git(root, "ls-files", "-z").split("\0")
    untracked = _git(root, "ls-files", "-o", "--exclude-standard", "-z").split("\0")
    return sorted({item for item in tracked + untracked if item})


def changed_files(root: Path, base: str) -> list[str]:
    """相对 base 的改动：已提交的差异 + 索引/工作树差异 + 未跟踪文件。"""
    names: set[str] = set()
    for args in (
        ("diff", "--name-only", "--no-renames", base),
        ("diff", "--name-only", "--no-renames", "HEAD"),
        ("ls-files", "-o", "--exclude-standard"),
    ):
        names.update(line.strip() for line in _git(root, *args).splitlines() if line.strip())
    return sorted(names)


def _matches(path: str, prefixes: list[str]) -> bool:
    return any(prefix == "*" or path == prefix.rstrip("/") or path.startswith(prefix) for prefix in prefixes)


def _toolchain_marker(argv: list[str]) -> str:
    """工具链版本进摘要：换了大版本，旧结果不该被当成「现在也过」。"""
    if not argv:
        return ""
    try:
        result = subprocess.run(argv, capture_output=True, text=True, timeout=60, check=False)
    except (OSError, subprocess.TimeoutExpired) as exc:
        return f"missing:{exc.__class__.__name__}"
    lines = (result.stdout or result.stderr or "").strip().splitlines()
    return lines[0].strip() if lines else ""


def _host_platform() -> str:
    if sys.platform.startswith("linux"):
        return "linux"
    return "windows"


def load_steps(root: Path) -> dict[str, dict]:
    """读**被验证的那棵树**的 steps.json（不是本脚本所在树）。"""
    data = json.loads((Path(root) / "tools/ci/steps.json").read_text(encoding="utf-8"))
    return {step["id"]: step for step in data["steps"]}


def load_jobs(root: Path) -> dict[str, list[str]]:
    """job id → 步骤 id（steps.json 里声明的顺序）；不在这里筛平台。"""
    data = json.loads((Path(root) / "tools/ci/steps.json").read_text(encoding="utf-8"))
    return {job["id"]: list(job["steps"]) for job in data["jobs"]}


def load_plan(root: Path) -> dict:
    return json.loads((Path(root) / "tools/ci/affected.json").read_text(encoding="utf-8"))


def _lane_commands(
    lane: str, spec: dict, steps: dict[str, dict], jobs: dict[str, list[str]]
) -> list[tuple[str, list[str]]]:
    """车道 → 有序的 (标识, argv)。

    steps.json 的 job 车道按 job 顺序展开并剔掉平台不符的步骤；`lint-*` 这类不是 steps.json 的
    车道（它们在 `.github/workflows/lint.yml` 里）直接带 argv——CI 与本地必须是同一条命令，
    否则「本地绿、推上去 lint 红」对本地不可见。
    """
    if spec.get("argv"):
        return [(lane, [str(item) for item in spec["argv"]])]
    host = _host_platform()
    return [
        (step_id, steps[step_id]["argv"])
        for step_id in jobs.get(lane, [])
        if host in steps[step_id]["platforms"]
    ]


def cache_dir(plan: dict) -> Path:
    spec = plan["cache"]
    override = os.environ.get(spec["env"])
    return Path(override) if override else Path(spec["default"])


def _entry_path(cache: Path, lane: str) -> Path:
    return cache / "results" / f"{lane}.json"


def load_entry(cache: Path, lane: str) -> dict | None:
    path = _entry_path(cache, lane)
    if not path.is_file():
        return None
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except ValueError:
        return None


def save_entry(cache: Path, lane: str, entry: dict) -> None:
    path = _entry_path(cache, lane)
    path.parent.mkdir(parents=True, exist_ok=True)
    # 并发完成同一条车道的两个进程会同时写：临时名必须带 pid + 随机后缀，
    # 否则另一个进程的 tmp.replace() 会把文件名抢走（FileNotFoundError 或互相覆盖）。
    tmp = path.with_name(f"{path.name}.{os.getpid()}.{os.urandom(4).hex()}.tmp")
    tmp.write_text(json.dumps(entry, ensure_ascii=False, indent=1), encoding="utf-8")
    # Windows 上两个进程几乎同时 os.replace 到同一个目标会拿到 WinError 5（文件被占用一瞬），
    # 那是「谁先谁后」而不是「谁错了」：重试几次即可，不许把一次通过的检查变成异常退出。
    for attempt in range(20):
        try:
            os.replace(tmp, path)
            return
        except PermissionError:
            if attempt == 19:
                tmp.unlink(missing_ok=True)
                raise
            time.sleep(0.01 * (attempt + 1))


def _consumed_entries(spec: dict) -> list[tuple[str, bool]]:
    """`consumes` 的规范化形式：[(相对路径, 是否必需)]。字符串条目视为可选。"""
    entries: list[tuple[str, bool]] = []
    for item in spec.get("consumes") or []:
        if isinstance(item, str):
            entries.append((item, False))
        else:
            entries.append((str(item["path"]), bool(item.get("required"))))
    return entries


def _consumed_digest(root: Path, spec: dict) -> str:
    """车道消费的**产物**（别的车道产出的文件）的 sha256。

    为什么要有：`flutter-build` 把 `native-msvc` 产出的宿主 exe 拷进构建目录再打包。
    产物由 MSVC/Windows SDK 决定，源码没动时摘要不会变 —— 于是「换了一个编译器产出的 exe」
    会被旧 PASS 复用，等于用旧 exe 验新 shell。把产物内容算进摘要，只在产物真变时失效。
    产物缺失时记 `missing:`，与任何历史摘要都不相等（干净树首次跑之前不可能命中）。
    """
    parts: list[str] = []
    for rel, _required in _consumed_entries(spec):
        path = Path(root) / rel
        # absent 也进摘要：可选产物「后来才编出来」与「一直都在」不是同一份输入。
        parts.append(f"{rel}:{_sha256_file(path) if path.is_file() else 'absent'}")
    return "consumes[" + ",".join(parts) + "]"


def cache_allowed(spec: dict, root: Path | None = None) -> bool:
    """这条车道的结果能不能进复用缓存。

    唯一禁止的理由是「输入集合声明不全」：步骤跑起来还会读夹具、baseline、工具链版本，
    声明不出来的车道（例如 `native-msvc` 依赖的 MSVC/SDK 版本）宁可每轮重跑，
    也不许拿一份「输入其实变了但摘要没变」的旧 PASS 给现在背书。
    """
    if spec.get("uncacheable"):
        return False
    if root is not None and spec.get("consumes"):
        # 只有**必需**产物缺了才叫「无法复核」；可选产物（客户端 exe、FFI DLL）缺了 cmake 自己会跳过，
        # 它的 absent 已进摘要，所以缓存仍然成立 —— 否则干净树永远不可复用。
        return all((Path(root) / rel).is_file() for rel, required in _consumed_entries(spec) if required)
    return True


def _uncacheable_reason(spec: dict) -> str:
    return str(spec.get("uncacheable") or "").strip()


def _cache_off_reason(spec: dict, root: Path) -> str:
    """`cache=off` 的原因：声明不全，或它消费的产物这轮不在。"""
    reason = _uncacheable_reason(spec)
    if reason:
        return reason
    missing = [
        rel for rel, required in _consumed_entries(spec) if required and not (Path(root) / rel).is_file()
    ]
    return f"消费的产物不在：{', '.join(missing)}" if missing else ""


def lane_digest(
    root: Path, lane: str, spec: dict, commands: list[tuple[str, list[str]]], hashes: dict[str, str]
) -> str:
    digest = hashlib.sha256()
    digest.update(f"lane={lane}\n".encode())
    for step_id, argv in commands:
        digest.update(f"step={step_id} argv={' '.join(argv)}\n".encode())
    # 只算这条车道声明过的输入：把整仓 hash 都算进去会让「改一个 Android 文件」
    # 顺手把 Go / native 的缓存全部作废 —— 那正是这次要消掉的浪费。
    inputs = spec.get("inputs") or ["*"]
    for rel in sorted(rel for rel in hashes if _matches(rel, inputs)):
        digest.update(f"{rel}:{hashes[rel]}\n".encode())
    for self_file in _SELF_FILES:
        path = root / self_file
        if path.is_file():
            digest.update(f"{self_file}:{_sha256_file(path)}\n".encode())
    digest.update(f"toolchain={_toolchain_marker(spec.get('toolchain') or [])}\n".encode())
    digest.update(f"{_consumed_digest(root, spec)}\n".encode())
    return digest.hexdigest()


def _missing_artifacts(root: Path, spec: dict) -> list[str]:
    return [rel for rel in spec.get("artifacts") or [] if not (root / rel).exists()]


def _run_step(root: Path, step_id: str) -> tuple[int, str, float]:
    """经 ci_step.py 执行一个步骤——命令只写在 steps.json，这里不复制一份。"""
    started = time.time()
    result = subprocess.run(
        [sys.executable, str(Path(root) / "tools/ci/ci_step.py"), "--step", step_id],
        cwd=root,
        capture_output=True,
        text=False,
        check=False,
        env={**os.environ, "PYTHONIOENCODING": "utf-8"},
    )
    elapsed = time.time() - started
    text = (result.stdout or b"").decode("utf-8", errors="replace")
    detail = ""
    for line in reversed(text.splitlines()):
        if line.startswith("GATE "):
            detail = line[len("GATE ") :]
            break
    return result.returncode, detail or f"{step_id}=FAIL detail=no-gate-line", elapsed


# 缺 Git Bash 的文案必须是「照做就能好」的：这条 low（2026-12-11 review）抓住的是，
# 吞掉 `_bash_path()` 的 SystemExit 再退回裸 `bash` 之后，车道要么落到 System32 的 WSL 启动器
# （0 秒就死），要么被跳过时把理由写成「本机没有 detekt/ktlint jar」—— 而真正缺的是 Git Bash。
NO_GIT_BASH_REASON = (
    "找不到可用的 Git Bash（已拒绝 System32 里的 WSL 启动器：它会把 C: 路径当不存在）。"
    "装 Git for Windows，或把 <Git 安装目录>/bin 放进 PATH 后重试。"
    "这是本机工具缺失，不是仓库问题。"
)


def _require_bash() -> str | None:
    """拿 Git Bash 的绝对路径；拿不到返回 None。

    绝不在这里退回裸 `bash`：Windows 上 PATH 里的 `bash.exe` 首先是 System32 的 WSL 启动器，
    `ci_step._bash_path()` 明确拒绝它并 `raise SystemExit` —— 吞掉这个异常再退回裸 `bash`，
    等于把「拒绝 WSL」的努力原路撤销。
    """
    try:
        return ci_step._bash_path()
    except SystemExit:
        return None


def _resolve_argv(argv: list[str]) -> tuple[list[str], str]:
    """argv → 可直接执行的命令；返回 (command, reason)。reason 非空表示这条命令本机跑不了。"""
    command = list(argv)
    if command and command[0] in ("python", "python3"):
        command[0] = sys.executable
    if command and command[0] in ("bash", "sh"):
        bash = _require_bash()
        if bash is None:
            return [], NO_GIT_BASH_REASON
        return [bash, *command[1:]], ""
    if command and command[0].startswith("./"):
        # 相对脚本交给 bash 解释，但**脚本路径要留着**（只换解释器，不动 argv[0]）：
        # 丢成 `[bash, *尾参]` 的话脚本根本没跑，而无参 bash 会安静地 exit 0（review 2026-12-11）。
        bash = _require_bash()
        if bash is None:
            return [], NO_GIT_BASH_REASON
        return [bash, *command], ""
    try:
        return ci_step._host_argv(command), ""
    except SystemExit:
        # `_host_argv` 只在拿不到 Git Bash 时抛这个（flutter→cmd 不抛）。
        return [], NO_GIT_BASH_REASON


def _run_argv(root: Path, argv: list[str]) -> tuple[int, str, float]:
    """跑一条「CI workflow 里的命令」（lint 车道）：不经 steps.json，但同一份 argv。"""
    started = time.time()
    # 与探测用同一份 shell 解析：探测走 Git Bash 而执行走裸 `bash` 时，Windows 上执行会落到
    # System32 的 WSL 启动器 —— 探测说「能跑」、真正跑的时候 0 秒就死。
    command, reason = _resolve_argv(argv)
    if reason:
        # 以 `SKIP ` 开头：run() 据此把这条车道记成 SKIP（原因可见），而不是一次看不清来路的 FAIL。
        return 2, f"SKIP argv={' '.join(argv)} 未执行：{reason}", time.time() - started
    result = subprocess.run(
        command, cwd=root, capture_output=True, text=False, check=False, env={**os.environ, "PYTHONIOENCODING": "utf-8"}
    )
    elapsed = time.time() - started
    text = ((result.stdout or b"") + (result.stderr or b"")).decode("utf-8", errors="replace")
    tail = [line.strip() for line in text.strip().splitlines() if line.strip()]
    detail = f"argv={' '.join(argv)} exit={result.returncode}"
    if tail:
        detail += f" last={tail[-1][:160]}"
    return result.returncode, detail, elapsed


def _local_skip(spec: dict) -> str:
    """车道声明了 `local_skip.probe` 且探测失败时，返回跳过原因（否则空串）。

    这类车道（本机的 kotlin lint）不是「没实现」，而是「这台机器上跑不了」：显式 SKIP + 原因，
    不许静默缺席——静默缺席会让「本地全绿」多出一块看不见的区域。
    """
    probe = (spec.get("local_skip") or {}).get("probe")
    if not probe:
        return ""
    argv = list(probe)
    if argv[0] in ("bash", "sh"):
        # Windows 上 PATH 里的 bash.exe 首先是 System32 里的 WSL 入口：用它跑探测会拿到 WSL 的
        # 「没有已安装的分发」警告并 rc=1，于是**jar 明明在**也判成「本机缺工具」，lint-kotlin
        # 车道被静默跳过（2026-12-11 实测：探测 rc=1，而 $HOME/.cache/nycdesk-lint 两个 jar 都在）。
        # 拿不到 Git Bash 时**直接这么说**：不许用车道自己那句「缺 jar」冒充原因（review 2026-12-11）。
        bash = _require_bash()
        if bash is None:
            return NO_GIT_BASH_REASON
        argv = [bash, *argv[1:]]
    result = subprocess.run(argv, capture_output=True, check=False)
    if result.returncode == 0:
        return ""
    return (spec["local_skip"].get("reason") or "本机缺工具").strip()


def select(
    plan: dict,
    steps: dict[str, dict],
    jobs: dict[str, list[str]],
    changed: list[str],
    only: list[str],
    full: bool
) -> tuple[list[str], dict[str, str], dict[str, list[str]]]:
    """按内容选车道与步骤。

    车道级 inputs 决定「这条车道要不要跑」，步骤级 inputs（可选）决定「这条车道里哪些步骤要跑」：
    改一个 Dart 文件时 gates 车道只该跑 `runall`，不该连带跑 101 秒的 encoding 矩阵——
    后者测的是门禁脚本自身在三种代码页下的输出，它的输入是 `tools/ci/` 与 `tools/test/`。
    `inputs: []` 的步骤是「只有 --full 才跑」。
    """
    selected: list[str] = []
    reasons: dict[str, str] = {}
    step_plan: dict[str, list[str]] = {}
    for lane, spec in plan["lanes"].items():
        if only and lane not in only:
            continue
        hits = [path for path in changed if _matches(path, spec["inputs"])]
        if not (only or hits or full):
            continue
        skip = _local_skip(spec)
        if skip:
            reasons[lane] = skip
            step_plan[lane] = []
            selected.append(lane)
            continue
        available = [name for name, _argv in _lane_commands(lane, spec, steps, jobs)]
        if not available:
            reasons[lane] = f"本平台（{_host_platform()}）没有可跑的步骤"
            step_plan[lane] = []
            selected.append(lane)
            continue
        # 显式 --only 就是「我只想跑这条车道」：步骤级 inputs 不再参与筛选，
        # 否则 `--only gates`（main 上没有改动）会把每一步都丢掉，然后以「0 车道」假装成功。
        if only:
            reasons[lane] = "显式 --only"
            selected.append(lane)
            step_plan[lane] = list(available)
            continue
        overrides: dict[str, list[str]] = spec.get("steps") or {}
        runnable: list[str] = []
        for step_id in available:
            own = overrides.get(step_id)
            if own is not None:
                if full or (own and any(_matches(path, own) for path in changed)):
                    runnable.append(step_id)
                continue
            if full or only or hits:
                runnable.append(step_id)
        if not runnable:
            reasons[lane] = f"改动命中车道（{len(hits)} 个路径）但没命中任何步骤"
            continue
        reasons[lane] = (
            "显式 --only"
            if only and not hits
            else f"{len(hits)} 个改动路径命中" + (f"（例：{hits[0]}）" if hits else "")
        )
        selected.append(lane)
        step_plan[lane] = runnable
    return selected, reasons, step_plan


def with_dependencies(
    root: Path,
    plan: dict,
    steps: dict[str, dict],
    jobs: dict[str, list[str]],
    selected: list[str],
    step_plan: dict[str, list[str]]
) -> tuple[list[str], dict[str, list[str]]]:
    """执行前补齐 `needs`：依赖车道的产物不在，就得先把它跑出来。

    `needs` 原来只用来排序，于是干净树上「只改一个 Dart 文件」会选中 flutter-build 却跳过
    native-msvc，`copy_runtime_deps.cmake` 找不到 `nycdesk_host.exe` 直接 FATAL —— 那是假红。
    这里按产物判断：依赖的 artifacts 全在就跳过，否则把依赖车道（连同它自己的依赖）加进来。
    """
    selected = list(selected)
    step_plan = dict(step_plan)
    index = 0
    while index < len(selected):
        lane = selected[index]
        index += 1
        for dependency in plan["lanes"][lane].get("needs") or []:
            if dependency in selected:
                continue
            if not _missing_artifacts(root, plan["lanes"][dependency]):
                continue
            commands = _lane_commands(dependency, plan["lanes"][dependency], steps, jobs)
            selected.append(dependency)
            step_plan[dependency] = [name for name, _argv in commands]
    return selected, step_plan


def order_lanes(selected: list[str], plan: dict) -> list[str]:
    """按 needs 排序：flutter-build 要 native-msvc 先产出宿主 exe。

    `ci_local.sh` 按 steps.json 的 job 顺序跑，于是干净树里本地 `flutter.build` 必报
    「找不到 nycdesk_host.exe」——远端靠 `needs: native-msvc` + artifact 下载，本地没有这层。
    这里按 needs 拓扑排序：只改顺序，不改任何命令。
    """
    remaining = list(selected)
    ordered: list[str] = []
    while remaining:
        ready = [
            lane
            for lane in remaining
            if not [item for item in (plan["lanes"][lane].get("needs") or []) if item in remaining]
        ]
        if not ready:  # 有环：按原顺序收尾，不静默丢车道
            ordered.extend(remaining)
            break
        ordered.extend(ready)
        remaining = [lane for lane in remaining if lane not in ready]
    return ordered


def run(
    mode: str,
    root: Path,
    selected: list[str],
    reasons: dict[str, str],
    step_plan: dict[str, list[str]],
    as_json: bool,
    explain: bool,
    reuse: bool,
) -> int:
    plan = load_plan(root)
    steps = load_steps(root)
    jobs = load_jobs(root)
    cache = cache_dir(plan)
    files = tree_files(root)
    hashes = {rel: _sha256_file(root / rel) for rel in files if (root / rel).is_file()}

    rows: list[dict] = []
    for lane in order_lanes(selected, plan):
        spec = plan["lanes"][lane]
        step_ids = step_plan.get(lane) or []
        if not step_ids:
            rows.append({"lane": lane, "status": "SKIP", "detail": reasons.get(lane, ""), "sec": 0.0, "digest": ""})
            if not as_json:
                print(f"LANE {lane}=SKIP detail={reasons.get(lane, '')}")
            continue
        commands = [(name, argv) for name, argv in _lane_commands(lane, spec, steps, jobs) if name in step_ids]
        digest = lane_digest(root, lane, spec, commands, hashes)
        missing = _missing_artifacts(root, spec)
        entry = load_entry(cache, lane)
        reusable = (
            mode == "affected"
            and reuse
            and cache_allowed(spec, root)
            and entry is not None
            and entry.get("status") == "pass"
            and entry.get("digest") == digest
            and not missing
        )
        if reusable:
            rows.append(
                {"lane": lane, "status": "REUSED", "detail": entry.get("detail", ""), "sec": 0.0, "digest": digest}
            )
            if not as_json:
                detail = entry.get("detail", "")
                age = _age_text(entry.get("at", ""))
                print(f"LANE {lane}=REUSED detail={detail} digest={digest[:12]} age={age}")
            continue

        started = time.time()
        status = "PASS"
        details: list[str] = []
        for step_id, argv in commands:
            if spec.get("argv"):
                code, detail, _elapsed = _run_argv(root, argv)
            else:
                code, detail, _elapsed = _run_step(root, step_id)
            details.append(detail)
            if code != 0:
                # `SKIP ` 是 _run_argv 的「本机跑不了这条命令」（缺 Git Bash）：如实记成 SKIP，
                # 让它进 skipped 计数并带着原因出现，而不是混成一次 FAIL。
                status = "SKIP" if detail.startswith("SKIP ") else "FAIL"
                break
        seconds = time.time() - started
        if status == "PASS" and cache_allowed(spec, root):
            save_entry(
                cache,
                lane,
                {
                    "lane": lane,
                    "status": "pass",
                    "digest": digest,
                    "detail": " | ".join(details)[:400],
                    "at": datetime.now(timezone.utc).isoformat(timespec="seconds"),
                    "root": str(root),
                    "steps": step_ids,
                },
            )
        else:
            # 失败不进缓存：红的结论永远重跑，免得一次 flake 被当成「这台机器上就是红的」。
            _entry_path(cache, lane).unlink(missing_ok=True)
        rows.append(
            {
                "lane": lane,
                "status": status,
                "detail": details[-1] if details else "",
                "sec": round(seconds, 1),
                "digest": digest,
            }
        )
        if not as_json:
            cache_note = "" if cache_allowed(spec, root) else f" cache=off（{_cache_off_reason(spec, root)}）"
            print(
                f"LANE {lane}={status} {seconds:.1f}s steps={len(details)} "
                f"detail={details[-1] if details else ''}{cache_note}"
            )
            if explain:
                print(f"     why: {reasons.get(lane, '')} digest={digest[:12]} artifacts_missing={missing or '-'}")

    failed = [row for row in rows if row["status"] == "FAIL"]
    if as_json:
        print(
            json.dumps(
                {
                    "mode": mode,
                    "lanes": rows,
                    "ok": not failed,
                    "selected": selected,
                    "partial": mode == "affected",
                },
                ensure_ascii=False,
            )
        )
    else:
        ok_count = len([row for row in rows if row["status"] in ("PASS", "REUSED")])
        reused = len([row for row in rows if row["status"] == "REUSED"])
        print(
            f"VERIFY {ok_count}/{len(rows)} {'AFFECTED' if mode == 'affected' else 'FULL'} lanes "
            f"(ran={len(rows) - reused - len([r for r in rows if r['status'] == 'SKIP'])} "
            f"reused={reused} skipped={len([r for r in rows if r['status'] == 'SKIP'])} "
            f"total_sec={sum(row['sec'] for row in rows):.1f})"
        )
        if mode == "affected":
            print("VERIFY 注：affected 只跑受影响的车道，不构成全绿证据；收尾用 --full。")
    return 0 if not failed else 1


def _age_text(stamp: str) -> str:
    try:
        then = datetime.fromisoformat(stamp)
    except ValueError:
        return "?"
    delta = (datetime.now(timezone.utc) - then).total_seconds()
    return f"{int(delta)}s" if delta < 3600 else f"{delta / 3600:.1f}h"


def _ci_jobs() -> dict[str, str]:
    """CI 侧的全部 job → 来源 workflow 文件。

    `ci.yml`（8 个 required check）与 `lint.yml`（ruff / detekt+ktlint）都是放行依据，
    但本地车道集里可能只镜像了其中一部分。**没有本地车道的 CI job = 本地看不见的红**，
    2026-12-10 的 PR #1 就是靠这条观念才被翻出来的（ruff 红了，本地全绿）。
    """
    jobs: dict[str, str] = {}
    for workflow in (".github/workflows/ci.yml", ".github/workflows/lint.yml"):
        path = REPO_ROOT_DEFAULT / workflow
        if not path.is_file():
            continue
        for job_id in ci_step._walk_jobs(path):
            jobs[job_id] = workflow
    return jobs


def _lane_for_job(job_id: str, plan: dict) -> str | None:
    for lane, spec in plan["lanes"].items():
        if spec.get("ci_job") == job_id or lane == job_id:
            return lane
    return None


def cmd_status() -> int:
    plan = load_plan(REPO_ROOT_DEFAULT)
    cache = cache_dir(plan)
    print(f"CACHE {cache}")
    for lane, spec in plan["lanes"].items():
        entry = load_entry(cache, lane)
        if not cache_allowed(spec, REPO_ROOT_DEFAULT):
            print(f"  {lane:<16} 不进缓存（{_cache_off_reason(spec, REPO_ROOT_DEFAULT)}）")
        elif entry is None:
            print(f"  {lane:<16} (无记录)")
        else:
            print(
                f"  {lane:<16} {entry.get('status')} digest={str(entry.get('digest'))[:12]} "
                f"age={_age_text(entry.get('at', ''))} root={entry.get('root')}"
            )
    # CI job ↔ 本地车道的一致表：缺哪一条，本地就看不见那一类红。
    uncacheable = [lane for lane, spec in plan["lanes"].items() if not cache_allowed(spec, REPO_ROOT_DEFAULT)]
    print(
        "CACHE 可复用车道 "
        f"{len(plan['lanes']) - len(uncacheable)}/{len(plan['lanes'])}"
        + (f"；不进缓存：{', '.join(uncacheable)}" if uncacheable else "")
    )
    print("CI-JOB 覆盖（本地车道 = 远端 job 的命令）")
    missing = 0
    for job_id, workflow in sorted(_ci_jobs().items()):
        lane = _lane_for_job(job_id, plan)
        if lane:
            print(f"  {job_id:<24} lane={lane:<16} ({workflow})")
        else:
            missing += 1
            print(f"  {job_id:<24} 无本地车道 —— 这类红本地看不见（{workflow}）")
    print(f"CI-JOB 覆盖 {len(_ci_jobs()) - missing}/{len(_ci_jobs())}（缺 {missing}）")
    return 0


def main(argv: list[str]) -> int:
    _configure_utf8_output()
    parser = argparse.ArgumentParser(prog="verify.py", description="按受影响/全量跑验证车道，内容摘要命中即复用")
    parser.add_argument("--root", default=str(REPO_ROOT_DEFAULT))
    mode = parser.add_mutually_exclusive_group(required=False)
    mode.add_argument("--affected", metavar="BASE_SHA", help="只跑被 BASE_SHA 以来改动涉及的车道/步骤（允许复用）")
    mode.add_argument("--full", action="store_true", help="全部车道全部步骤全跑，不复用（收尾/合并前用）")
    parser.add_argument("--only", default="", help="逗号分隔的车道 id（定向红/绿；同样是局部结果）")
    parser.add_argument("--explain", action="store_true", help="每条车道为何入选、摘要与缺失产物")
    parser.add_argument("--plan", action="store_true", help="只打印会跑哪些车道/步骤，不执行")
    parser.add_argument("--no-reuse", action="store_true", help="affected 模式下也不复用（诊断缓存用）")
    parser.add_argument("--json", action="store_true")
    parser.add_argument("--status", action="store_true", help="打印缓存里已有的记录")
    args = parser.parse_args(argv)

    root = Path(args.root).resolve()
    if args.status:
        return cmd_status()
    if not args.affected and not args.full and not args.only:
        parser.error("需要 --affected <BASE_SHA> 或 --full（或 --only 做定向）")

    plan = load_plan(root)
    steps = load_steps(root)
    jobs = load_jobs(root)
    only = [item.strip() for item in args.only.split(",") if item.strip()]
    unknown = [lane for lane in only if lane not in plan["lanes"]]
    if unknown:
        parser.error(f"未知车道 {unknown}（可选：{','.join(plan['lanes'])}）")

    full = bool(args.full)
    changed = [] if full else changed_files(root, args.affected) if args.affected else []
    selected, reasons, step_plan = select(plan, steps, jobs, changed, only, full)
    selected, step_plan = with_dependencies(root, plan, steps, jobs, selected, step_plan)
    if not selected:
        print(f"AFFECTED: 相对 {args.affected} 没有改动命中任何车道（改动 {len(changed)} 个路径）")
        print("VERIFY 0/0 AFFECTED lanes（没有车道受影响，这不是全绿证据）")
        return 0
    if args.plan:
        base = args.affected or "(full)"
        print(f"PLAN base={base} changed={len(changed)} lanes={len(selected)}/{len(plan['lanes'])}")
        for lane in selected:
            print(f"  {lane:<16} steps={','.join(step_plan.get(lane) or []) or '-'}  why={reasons.get(lane, '')}")
        for lane in plan["lanes"]:
            if lane not in selected:
                print(f"  {lane:<16} 不跑（输入未命中）")
        return 0
    if not full and not args.json:
        print(f"AFFECTED: base={args.affected} changed={len(changed)} lanes={len(selected)}/{len(plan['lanes'])}")
        if args.explain:
            for lane in selected:
                print(f"     {lane}: {reasons.get(lane, '')} steps={','.join(step_plan.get(lane) or []) or '-'}")
    return run(
        "full" if full else "affected",
        root,
        selected,
        reasons,
        step_plan,
        args.json,
        args.explain,
        not args.no_reuse,
    )


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
