#!/usr/bin/env python3
"""`tools/ci/verify.py` 的回归断言（PR review 2026-12-11 抓到的 5 条）。

为什么要有它：`verify.py` 的判据是「哪些车道要跑、能不能复用」，它错了的后果不是报错，
而是**安静地多跑**或**安静地少跑**（后者更糟：一条通过的缓存可以从一棵坏树上写出来）。
这类错用眼睛看不出来，只能用「注入一个必须变红的输入」钉住，所以每条修复都留一条断言。

用法：python tools/test/verify_test.py   （全绿 exit 0；任一失败打印 FAIL 并 exit 1）
"""

from __future__ import annotations

import importlib.util
import json
import sys
import tempfile
import threading
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
VERIFY = REPO_ROOT / "tools" / "ci" / "verify.py"


def _load() -> object:
    spec = importlib.util.spec_from_file_location("verify_under_test", VERIFY)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"无法加载 {VERIFY}")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


V = _load()
STEPS = V.load_steps(REPO_ROOT)
JOBS = V.load_jobs(REPO_ROOT)
PLAN = V.load_plan(REPO_ROOT)

_FAILURES: list[str] = []


def check(name: str, condition: bool, detail: str) -> None:
    print(f"[{'PASS' if condition else 'FAIL'}] {name} {detail}")
    if not condition:
        _FAILURES.append(f"{name}: {detail}")


def test_only_runs_every_step() -> None:
    """`--only gates` + 无改动：必须给出 gates 的**全部**步骤，而不是「0 车道成功退出」。"""
    selected, _reasons, step_plan = V.select(PLAN, STEPS, JOBS, [], ["gates"], False)
    planned = step_plan.get("gates") or []
    # 条数取自 steps.json 的声明，不写死：写死的数字会随加步骤变成假红（CREW 2026-12-02 的教训）。
    expected = JOBS["gates"]
    check(
        "only-gates-keeps-all-steps",
        selected == ["gates"] and planned == expected,
        f"lanes={selected} steps={len(planned)}/{len(expected)}",
    )


def test_digest_ignores_other_lane_inputs() -> None:
    """改 Android 不许让 Go 的摘要变：摘要只算车道自己声明的输入。"""
    spec = PLAN["lanes"]["go"]
    commands = V._lane_commands("go", spec, STEPS, JOBS)
    base = {"server/signaling/go.mod": "a" * 64, "protocol/schema/protocol.toml": "b" * 64}
    with_android = dict(base)
    with_android["apps/android/app/src/main/java/X.kt"] = "c" * 64
    with_dart = dict(base)
    with_dart["apps/desktop_ui/lib/main.dart"] = "d" * 64
    d0 = V.lane_digest(REPO_ROOT, "go", spec, commands, base)
    d1 = V.lane_digest(REPO_ROOT, "go", spec, commands, with_android)
    d2 = V.lane_digest(REPO_ROOT, "go", spec, commands, with_dart)
    d3 = V.lane_digest(REPO_ROOT, "go", spec, commands, {**base, "server/signaling/go.mod": "e" * 64})
    check("digest-ignores-android", d0 == d1, f"go={d0[:8]} +android={d1[:8]}")
    check("digest-ignores-dart", d0 == d2, f"go={d0[:8]} +dart={d2[:8]}")
    check("digest-tracks-own-input", d0 != d3, f"go={d0[:8]} changed-go={d3[:8]}")


def test_save_entry_is_concurrency_safe() -> None:
    """同一车道同时完成的两个进程都在写缓存：不许 FileNotFoundError，也不许把别人的写覆盖掉。"""
    with tempfile.TemporaryDirectory() as tmp:
        cache = Path(tmp)
        errors: list[str] = []

        def writer(index: int) -> None:
            try:
                V.save_entry(cache, "go", {"lane": "go", "status": "pass", "digest": f"{index:064d}", "at": "x"})
            except OSError as exc:  # pragma: no cover - 修复前这里会是 FileNotFoundError
                errors.append(f"{type(exc).__name__}: {exc}")

        threads = [threading.Thread(target=writer, args=(index,)) for index in range(8)]
        for thread in threads:
            thread.start()
        for thread in threads:
            thread.join()
        entry = V.load_entry(cache, "go")
        check("save-entry-concurrent", not errors and entry is not None, f"errors={errors[:1]} entry={bool(entry)}")


def test_dependencies_are_materialized() -> None:
    """flutter-build 被选中而 native-msvc 产物不在时，必须把 native-msvc 补进来（否则宿主 exe 缺失是假红）。"""
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        selected, _reasons, step_plan = V.select(PLAN, STEPS, JOBS, ["apps/desktop_ui/lib/a.dart"], [], False)
        check("select-flutter-build", "flutter-build" in selected, f"selected={selected}")
        if "flutter-build" not in selected:
            return
        resolved, resolved_plan = V.with_dependencies(root, PLAN, STEPS, JOBS, selected, step_plan)
        # 平台无关：Linux 上 native-msvc 的步骤是 windows-only，_lane_commands 会返回空表；
        # 「补进来了」看 lanes，「步骤对」看该平台上真正可跑的步骤，两件事分开断言。
        expected_steps = [
            name for name, _argv in V._lane_commands("native-msvc", PLAN["lanes"]["native-msvc"], STEPS, JOBS)
        ]
        check(
            "needs-materialized-when-artifact-missing",
            "native-msvc" in resolved and resolved_plan.get("native-msvc", None) == expected_steps,
            f"resolved={resolved} steps={resolved_plan.get('native-msvc')} expected={expected_steps}",
        )
        host = root / "build/win_media/nycdesk_host.exe"
        host.parent.mkdir(parents=True, exist_ok=True)
        host.write_text("stub", encoding="utf-8")
        (root / "build/win_media/nycdesk_ffi.dll").write_text("stub", encoding="utf-8")
        again, _plan2 = V.with_dependencies(root, PLAN, STEPS, JOBS, selected, step_plan)
        check("needs-skipped-when-artifact-present", "native-msvc" not in again, f"resolved={again}")


def test_executor_comes_from_requested_root() -> None:
    """执行器必须是 `--root` 那棵树里的 `ci_step.py`：否则会拿原 checkout 的结果给别的树发 PASS。"""
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        (root / "tools/ci").mkdir(parents=True)
        # 这个 stub 只存在于 root：执行器若仍是「原 checkout 的 ci_step.py」，拿到的是真实门禁结果（PASS）。
        (root / "tools/ci/ci_step.py").write_text(
            "import sys\nprint('STUB-EXECUTED', sys.argv[-1])\nsys.exit(3)\n", encoding="utf-8"
        )
        code, detail, _elapsed = V._run_step(root, "gates.gen")
        # exit=3 只可能来自 root 里的 stub；若执行器是原 checkout 的 ci_step.py，这里会是 0（真实门禁）。
        check("executor-from-root", code == 3 and "no-gate-line" in detail, f"exit={code} detail={detail[:60]}")
        del detail


def _probe_lanes() -> dict[str, dict]:
    return {lane: spec for lane, spec in PLAN["lanes"].items() if (spec.get("local_skip") or {}).get("probe")}


def test_missing_git_bash_skips_with_its_own_reason() -> None:
    """没有 Git Bash 时不许退回裸 `bash`：理由必须点名 Git Bash，且不许冒充「缺 jar」。

    review 2026-12-11（PR #5 low）：`try/except SystemExit: pass` 把 `_bash_path()` 拒绝 System32
    WSL 启动器的报错吞了，于是退回裸 `bash` —— 要么落到 WSL（0 秒就死），要么以「本机没有
    detekt/ktlint jar」为由被跳过。两种都把「缺 Git Bash」这个真原因藏起来。
    """
    probes = _probe_lanes()
    original = V.ci_step._bash_path
    try:
        def _refuse() -> str:
            raise SystemExit("找不到 Git Bash：Windows 上执行 .sh 需要它")

        V.ci_step._bash_path = _refuse
        reasons = {lane: V._local_skip(spec) for lane, spec in probes.items()}
        argv_code, argv_detail, _elapsed = V._run_argv(REPO_ROOT, ["bash", "-c", "exit 0"])
    finally:
        V.ci_step._bash_path = original

    blamed_git_bash = all("Git Bash" in reason for reason in reasons.values())
    no_lane_blames_jars = not any(
        marker in reason for reason in reasons.values() for marker in ("jar", "detekt", "ktlint")
    )
    check(
        "missing-git-bash-reason",
        bool(reasons) and blamed_git_bash and no_lane_blames_jars,
        f"probe_lanes={sorted(reasons)} reasons={[r[:60] for r in reasons.values()]}",
    )
    check(
        "missing-git-bash-no-bare-bash-exec",
        argv_code != 0 and argv_detail.startswith("SKIP ") and "Git Bash" in argv_detail,
        f"exit={argv_code} detail={argv_detail[:90]}",
    )


def test_present_git_bash_executes_and_is_not_blamed() -> None:
    """有 Git Bash 时必须真的执行，且跳过理由不许再拿 Git Bash 说事（有工具就不该被当成缺工具）。"""
    probes = _probe_lanes()
    reasons = {lane: V._local_skip(spec) for lane, spec in probes.items()}
    code, detail, _elapsed = V._run_argv(REPO_ROOT, ["bash", "-c", "printf 956f8c"])
    check(
        "present-git-bash-executes",
        code == 0 and "956f8c" in detail,
        f"exit={code} detail={detail[:90]}",
    )
    # 与常量**逐字**比：用 `"Git Bash" in reason` 这类子串判断会被无关文案误伤
    # （CI 的 checks job 没有 jar，跳过理由是另一句；2026-12-11 review 就在这里红过）。
    check(
        "present-git-bash-not-blamed",
        all(reason != V.NO_GIT_BASH_REASON for reason in reasons.values()),
        f"reasons={[r[:60] for r in reasons.values()]}",
    )
    check(
        "no-git-bash-reason-is-printable",
        chr(8) not in V.NO_GIT_BASH_REASON and "/bin" in V.NO_GIT_BASH_REASON,
        f"reason={V.NO_GIT_BASH_REASON[:60]!r}",
    )


def test_relative_script_keeps_its_path() -> None:
    """`./x.sh` 必须带着脚本路径交给 bash：丢了就变成「什么都没跑却 exit 0」（review 2026-12-11）。"""
    with tempfile.TemporaryDirectory() as tmp:
        script = Path(tmp) / "echo_marker.sh"
        script.write_text("#!/usr/bin/env bash\nprintf 3a1b9c\n", encoding="utf-8")
        code, detail, _elapsed = V._run_argv(Path(tmp), ["./" + script.name])
    check("relative-script-runs", code == 0 and "3a1b9c" in detail, f"exit={code} detail={detail[:90]}")


def test_plan_matches_declared_lanes() -> None:
    """affected.json 里每条车道都要能在 steps.json 找到 job，或自带 argv（lint-*）。"""
    steps_json = json.loads((REPO_ROOT / "tools/ci/steps.json").read_text(encoding="utf-8"))
    job_ids = {job["id"] for job in steps_json["jobs"]}
    dangling = [
        lane
        for lane, spec in PLAN["lanes"].items()
        if lane not in job_ids and not spec.get("argv") and not spec.get("local_skip")
    ]
    check("lanes-are-resolvable", not dangling, f"dangling={dangling}")




def test_fixture_change_invalidates_lane() -> None:
    """夹具是三端共用向量：改了 `tests/fixtures/**`，读过它的车道必须换摘要（否则缓存替坏人背书）。"""
    fixture = "tests/fixtures/paircode_vectors.json"
    before = {"server/signaling/go.mod": "a" * 64, fixture: "1" * 64}
    after = {"server/signaling/go.mod": "a" * 64, fixture: "2" * 64}
    for lane in ("go", "flutter", "android", "native-mingw"):
        spec = PLAN["lanes"][lane]
        commands = V._lane_commands(lane, spec, STEPS, JOBS)
        d0 = V.lane_digest(REPO_ROOT, lane, spec, commands, before)
        d1 = V.lane_digest(REPO_ROOT, lane, spec, commands, after)
        check(f"fixture-invalidates-{lane}", d0 != d1, f"{d0[:8]} -> {d1[:8]}")
    # 反过来：只改 Go 源码，flutter 车道必须仍然 REUSED（否则去重白做）。
    spec = PLAN["lanes"]["flutter"]
    commands = V._lane_commands("flutter", spec, STEPS, JOBS)
    base = {"apps/desktop_ui/lib/main.dart": "c" * 64}
    go_changed = dict(base)
    go_changed["server/signaling/main.go"] = "d" * 64
    d0 = V.lane_digest(REPO_ROOT, "flutter", spec, commands, base)
    d1 = V.lane_digest(REPO_ROOT, "flutter", spec, commands, go_changed)
    check("unaffected-lane-still-reusable", d0 == d1, f"flutter {d0[:8]} == {d1[:8]}")


def test_uncacheable_lanes_are_declared() -> None:
    """输入声明不全的车道必须显式 uncacheable，并且 `--status` 能把它列出来。"""
    msvc = PLAN["lanes"]["native-msvc"]
    check("msvc-not-cached", not V.cache_allowed(msvc), f"reason={V._uncacheable_reason(msvc)[:40]}")
    check("go-cached", V.cache_allowed(PLAN["lanes"]["go"]), "go cache=on")
    undeclared = [
        lane
        for lane, spec in PLAN["lanes"].items()
        if V.cache_allowed(spec) and not spec.get("inputs")
    ]
    check("cacheable-lanes-declare-inputs", not undeclared, f"undeclared={undeclared}")




def test_consumed_artifact_change_invalidates_lane() -> None:
    """`flutter-build` 消费 native-msvc 产出的**每一个**二进制：任一变了、源码没变，都必须失效。"""
    import re

    spec = PLAN["lanes"]["flutter-build"]
    commands = V._lane_commands("flutter-build", spec, STEPS, JOBS)
    hashes = {"apps/desktop_ui/lib/main.dart": "c" * 64}
    entries = V._consumed_entries(spec)
    check("consumes-declared", len(entries) >= 3, f"consumes={[rel for rel, _ in entries]}")

    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp).resolve()
        check("consumes-missing-not-cached", not V.cache_allowed(spec, root), "必需产物不在 -> cache=off")
        for rel, _required in entries:
            path = root / rel
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b"A")
        check("consumes-present-cached", V.cache_allowed(spec, root), "必需产物在 -> cache=on")
        baseline = V.lane_digest(root, "flutter-build", spec, commands, hashes)
        # 逐个元素改字节：只查 consumes[0] 会让「列表漏项」永远通过。
        for index, (rel, _required) in enumerate(entries):
            path = root / rel
            original = path.read_bytes()
            path.write_bytes(original + b"-changed")
            changed = V.lane_digest(root, "flutter-build", spec, commands, hashes)
            check(
                f"consumes[{index}]-change-invalidates",
                changed != baseline,
                f"{rel} {baseline[:8]} -> {changed[:8]}",
            )
            path.write_bytes(original)
        # 可选产物缺失：仍然可缓存（absent 已进摘要），但摘要与「全在」不同。
        optional = [rel for rel, required in entries if not required]
        if optional:
            (root / optional[0]).unlink()
            check("optional-absent-still-cacheable", V.cache_allowed(spec, root), f"{optional[0]} absent")
            check(
                "optional-absent-changes-digest",
                V.lane_digest(root, "flutter-build", spec, commands, hashes) != baseline,
                f"{optional[0]} absent -> digest differs",
            )

    # 对照 cmake：consumes 与 copy_runtime_deps.cmake 的拷贝清单必须互相对得上（漏一个就红）。
    raw = (REPO_ROOT / "apps/desktop_ui/windows/copy_runtime_deps.cmake").read_text(encoding="utf-8")
    # 只看真正的拷贝语句与候选列表：注释里提到的 exe（被测应用自己的 nycdesk_desktop_ui.exe）不是拷贝对象。
    cmake = " ".join(line for line in raw.splitlines() if not line.lstrip().startswith("#"))
    referenced = set(re.findall(r"(nycdesk_[a-z_]+\.(?:exe|dll))", cmake))
    declared = {Path(rel).name for rel, _required in entries}
    check(
        "consumes-covers-cmake-copies",
        referenced <= declared,
        f"cmake={sorted(referenced)} declared={sorted(declared)}",
    )
    check("consumes-has-no-phantom", declared <= referenced, f"phantom={sorted(declared - referenced)}")


def main() -> int:
    for test in (
        test_only_runs_every_step,
        test_digest_ignores_other_lane_inputs,
        test_save_entry_is_concurrency_safe,
        test_dependencies_are_materialized,
        test_executor_comes_from_requested_root,
        test_missing_git_bash_skips_with_its_own_reason,
        test_present_git_bash_executes_and_is_not_blamed,
        test_relative_script_keeps_its_path,
        test_plan_matches_declared_lanes,
        test_fixture_change_invalidates_lane,
        test_uncacheable_lanes_are_declared,
        test_consumed_artifact_change_invalidates_lane,
    ):
        test()
    # 汇总块放在最后：CI 的 annotation 只贴日志尾部 15 行，失败行必须落在这里，
    # 否则看注释只知道「红了」，不知道红在哪一条（2026-12-11 为此重推过一次 CI）。
    print(f"SUMMARY failures={len(_FAILURES)} platform={sys.platform}")
    for failure in _FAILURES:
        print(f"SUMMARY-FAIL {failure[:300]}")
    print(f"verify-selftest: {len(_FAILURES)} failure(s)")
    return 1 if _FAILURES else 0


if __name__ == "__main__":
    sys.exit(main())
