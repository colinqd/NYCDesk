#!/usr/bin/env python3
"""CI 步骤执行器：`tools/ci/steps.json` 的唯一执行入口。

远端 `.github/workflows/ci.yml` 的每个 job 只做三件事：装工具链、`--check-versions`、
逐条 `python tools/ci/ci_step.py --step <id>`；本地 `tools/ci/ci_local.sh` 调同一份清单。
命令只写在 steps.json 里，两端的差别只有「谁把工具链装好」（远端由 action 装，本地是开发机现成的）。
这样「CI 红」永远可以用本地同一条命令复现，不会变成第二套谜团。

输出契约（CI 日志与本地都靠它定位）：
    GATE <gate>=PASS|FAIL|SKIP detail=<一行摘要>
    LOG  build/ci/logs/<step-id>.log
失败时额外打印日志尾部；`--verify-workflow` 校验 yml 与清单没有漂移。

用法：
    python tools/ci/ci_step.py --list
    python tools/ci/ci_step.py --step gates.runall
    python tools/ci/ci_step.py --job native-msvc
    python tools/ci/ci_step.py --platform windows      # 本机平台的全部 job
    python tools/ci/ci_step.py --platform wsl          # 仅 Linux 专属步骤，经 WSL 执行
    python tools/ci/ci_step.py --verify-workflow .github/workflows/ci.yml
    python tools/ci/ci_step.py --check-versions python,cmake,ninja
"""

from __future__ import annotations

import argparse
import contextlib
import glob
import io
import json
import os
import queue
import re
import shlex
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time
import xml.etree.ElementTree as ET
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
REGISTRY_PATH = Path(__file__).resolve().parent / "steps.json"
LOG_DIR = ROOT / "build" / "ci" / "logs"

# 2 空格缩进的 job 级键里这些不是 job（job_re 会把 `  steps:` 也当成 job 名）。
_NOT_JOBS = {
    "name",
    "runs-on",
    "timeout-minutes",
    "strategy",
    "steps",
    "env",
    "permissions",
    "defaults",
    "concurrency",
    "needs",
    "if",
    "outputs",
    "uses",
    "with",
    "run",
    "shell",
    "working-directory",
    "continue-on-error",
}


def _configure_utf8_output() -> None:
    for stream in (sys.stdout, sys.stderr):
        reconfigure = getattr(stream, "reconfigure", None)
        if reconfigure is not None:
            reconfigure(encoding="utf-8", errors="replace")


def load_registry() -> dict:
    data = json.loads(REGISTRY_PATH.read_text(encoding="utf-8"))
    if data.get("schema") != 1:
        raise SystemExit(f"steps.json schema={data.get('schema')!r}，只认识 1")
    steps = {}
    for step in data["steps"]:
        step_id = step["id"]
        if step_id in steps:
            raise SystemExit(f"steps.json 里 id 重复：{step_id}")
        steps[step_id] = step
    job_ids = {job["id"] for job in data["jobs"]}
    for step in data["steps"]:
        if step.get("job") not in job_ids:
            raise SystemExit(f"step {step['id']} 的 job 字段 {step.get('job')!r} 不是已知 job")
    for job in data["jobs"]:
        for step_id in job["steps"]:
            if step_id not in steps:
                raise SystemExit(f"job {job['id']} 引用了不存在的 step：{step_id}")
    return data


def _steps_of_job(registry: dict, job_id: str) -> list[dict]:
    by_id = {step["id"]: step for step in registry["steps"]}
    job = next(j for j in registry["jobs"] if j["id"] == job_id)
    return [by_id[step_id] for step_id in job["steps"]]


def _detail(step: dict, text: str, code: int) -> str:
    spec = step.get("detail") or {"kind": "exit"}
    kind = spec.get("kind", "exit")
    if kind == "exit":
        return f"exit={code}"
    if kind == "junit":
        pattern = ROOT / spec["glob"]
        tests = failed = skipped = 0
        files = sorted(glob.glob(str(pattern)))
        for path in files:
            try:
                tree = ET.parse(path)
            except ET.ParseError:
                continue
            for suite in tree.getroot().iter("testsuite"):
                tests += int(suite.get("tests") or 0)
                failed += int(suite.get("failures") or 0) + int(suite.get("errors") or 0)
                skipped += int(suite.get("skipped") or 0)
        if not files:
            return f"junit_files=0 (glob {spec['glob']})"
        return spec["format"].format(tests=tests, failed=failed, skipped=skipped)
    if kind == "flutter_test":
        # 两种 reporter 的输出形态：
        #   * GitHub Actions 上 flutter test 默认走 github reporter：没有 "+N" 进度行，
        #     每用例一行（测试名里可能带 U+007F 这种 "+007"），末尾 summary 行
        #     "🎉 1164 tests passed, 4 skipped." / "::error::1160 tests passed, 4 failed, 2 skipped."；
        #   * 本地 compact/expanded reporter：进度行以 "MM:SS +N[ ~M][ -K]:" 开头。
        # 不能满日志找 "+数字"：测试名里的 U+007F 会被当成 passed=007（NYCD-376）。
        clean = re.sub(r"\x1b\[[0-9;]*[A-Za-z]", "", text)
        summary = None
        for match in re.finditer(
            r"(?:^|[\r\n])(?:🎉 |::error::)?(?P<passed>\d+) tests? passed"
            r"(?:, (?P<failed>\d+) failed)?(?:, (?P<skipped>\d+) skipped)?\.",
            clean,
        ):
            summary = match
        if summary is not None:
            groups = {key: (value or "0") for key, value in summary.groupdict().items()}
            return "passed={passed} skipped={skipped} failed={failed}".format(**groups)
        last = None
        for match in re.finditer(
            r"(?:^|[\r\n])\d{2}:\d{2} \+(?P<passed>\d+)(?: ~(?P<skipped>\d+))?(?: -(?P<failed>\d+))?:",
            clean,
        ):
            last = match
        if last is None:
            return f"exit={code}"
        groups = {key: (value or "0") for key, value in last.groupdict().items()}
        return "passed={passed} skipped={skipped} failed={failed}".format(**groups)
    if kind == "count":
        count = len(re.findall(spec["regex"], text, re.MULTILINE))
        return spec["format"].format(count=count)
    if kind == "regex":
        last = None
        for match in re.finditer(spec["regex"], text, re.MULTILINE):
            last = match
        if last is None:
            return f"exit={code}"
        groups = {key: (value if value is not None else "0") for key, value in last.groupdict().items()}
        if spec.get("skip_regex"):
            # ctest 把跳过单独打一段（"The following tests did not run:" 后跟 "(Skipped)"），
            # 不并进同一行的话，GATE 行会看不出「有几条没跑」。
            groups["skipped"] = str(len(re.findall(spec["skip_regex"], text, re.MULTILINE)))
        if spec.get("reason_regex"):
            # 跳过原因（用例自己打的 "SKIP reason=…"）也搬进 GATE 行：否则「跳过了」与
            # 「因为这台机器没有 X 而跳过」在 CI 页面上长得一样。
            found = re.search(spec["reason_regex"], text, re.MULTILINE)
            reason = found.group("reason").strip() if found else ""
            # 花括号会把 format 打穿，方括号替换掉；长度也要有限（GATE 行是一条日志）。
            groups["reason"] = f" reason={reason.replace('{', '(').replace('}', ')')[:100]}" if reason else ""
        return spec["format"].format(**groups)
    return f"exit={code}"


def _bash_path() -> str:
    """找到非 WSL 的 bash。

    Windows 的 PATH 里 `bash.exe` 首先是 System32 里的 WSL 入口（本机实测：它会打印
    localhost 转发警告，并把 C: 路径当成不存在），拿它跑步骤会得到「No such file or directory」
    这种看起来像仓库缺文件的失败。所以显式优先 Git Bash，并拒绝 system32 下的那个。
    """
    if os.name != "nt":
        return shutil.which("bash") or "/bin/bash"
    for candidate in (r"C:\Program Files\Git\bin\bash.exe", r"C:\Program Files\Git\usr\bin\bash.exe"):
        if Path(candidate).is_file():
            return candidate
    found = shutil.which("bash")
    if found and "system32" not in found.lower():
        return found
    raise SystemExit(
        "找不到 Git Bash：Windows 上执行 .sh / ./gradlew 需要它"
        "（PATH 里的 System32\\bash.exe 是 WSL，不可用）"
    )


def _host_argv(argv: list[str]) -> list[str]:
    """把 shell 脚本类命令交给 bash / cmd，其余按原样执行（不经 shell 转发）。"""
    head = argv[0]
    if head in ("bash", "sh"):
        return [_bash_path(), *argv[1:]]
    if head.startswith("./"):
        return [_bash_path(), *argv]
    if os.name == "nt" and head == "flutter":
        # flutter 在 Windows 上是 flutter.bat：CreateProcess 不认 .bat，交给 cmd。
        return ["cmd.exe", "/c", *argv]
    return argv


def _to_wsl_path(path: Path) -> str:
    text = str(path).replace("\\", "/")
    match = re.match(r"^([A-Za-z]):/(.*)$", text)
    if match:
        return f"/mnt/{match.group(1).lower()}/{match.group(2)}"
    return text


def _kill_process_tree(proc: subprocess.Popen) -> None:
    """超时后杀掉整棵进程树：只 kill 直接子进程会留下持有 stdout 写端的后代。"""
    if os.name == "nt":
        try:
            subprocess.run(
                ["taskkill", "/F", "/T", "/PID", str(proc.pid)],
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
                check=False,
                timeout=15,
            )
        except (OSError, subprocess.TimeoutExpired):
            pass
    else:
        try:
            os.killpg(proc.pid, signal.SIGKILL)
        except OSError:
            pass
    try:
        proc.kill()
    except OSError:
        pass


def _run_command(command: list[str], log_path: Path, timeout_s: int, cwd: Path, extra_env: dict | None) -> int:
    log_path.parent.mkdir(parents=True, exist_ok=True)
    env = os.environ.copy()
    env.setdefault("PYTHONUTF8", "1")
    env.setdefault("PYTHONIOENCODING", "utf-8")
    # 子进程的 stdout 是管道不是终端：不设这个，Python 子脚本会整段缓冲，CI 日志要到
    # 步骤结束才有内容（长步骤看起来像挂了）。
    env.setdefault("PYTHONUNBUFFERED", "1")
    env.update(extra_env or {})
    started = time.time()
    deadline = time.monotonic() + max(1, timeout_s)
    code = 124
    popen_kwargs: dict = {}
    if os.name != "nt":
        # 独立进程组：超时后 killpg 才能连后代一起收掉。
        popen_kwargs["start_new_session"] = True
    with log_path.open("w", encoding="utf-8", errors="replace") as log:
        proc = subprocess.Popen(
            command,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            stdin=subprocess.DEVNULL,
            text=True,
            encoding="utf-8",
            errors="replace",
            env=env,
            bufsize=1,
            cwd=str(cwd),
            **popen_kwargs,
        )
        assert proc.stdout is not None
        lines: queue.Queue[str | None] = queue.Queue()

        def _reader() -> None:
            try:
                for line in proc.stdout:
                    lines.put(line)
            except (OSError, ValueError):
                pass
            finally:
                lines.put(None)

        reader = threading.Thread(target=_reader, daemon=True)
        reader.start()
        timed_out = False
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                timed_out = True
                break
            try:
                line = lines.get(timeout=remaining)
            except queue.Empty:
                timed_out = True
                break
            if line is None:
                break
            log.write(line)
            log.flush()
            sys.stdout.write(line)
            sys.stdout.flush()
        if not timed_out:
            remaining = deadline - time.monotonic()
            try:
                code = proc.wait(timeout=max(0.0, remaining))
            except subprocess.TimeoutExpired:
                timed_out = True
        if timed_out:
            _kill_process_tree(proc)
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()
            while True:
                try:
                    line = lines.get_nowait()
                except queue.Empty:
                    break
                if line is None:
                    break
                log.write(line)
                log.flush()
                sys.stdout.write(line)
                sys.stdout.flush()
            timeout_line = f"\nTIMEOUT step exceeded {timeout_s}s\n"
            log.write(timeout_line)
            log.flush()
            sys.stdout.write(timeout_line)
            code = 124
        elapsed = time.time() - started
        log.write(f"\n# exit={code} elapsed={elapsed:.1f}s\n")
    return code


def _pid_alive(pid: int) -> bool:
    if os.name == "nt":
        result = subprocess.run(
            ["tasklist", "/FI", f"PID eq {pid}", "/NH"],
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            check=False,
        )
        return str(pid) in result.stdout
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    except PermissionError:
        return True
    return True


_CI_STEP_TIMEOUT_CHILD = (
    "import subprocess, sys, time\n"
    "grand = subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(8)'])\n"
    "print(f'grandchild={grand.pid}', flush=True)\n"
    "time.sleep(8)\n"
)


def _selftest() -> tuple[list[dict], bool]:
    """负向自测：超时杀进程树 + flutter_test 明细解析不被测试名里的 +NNN 带偏。"""
    detected: list[dict] = []
    timeout_ok = False
    with tempfile.TemporaryDirectory(prefix="nycdesk-ci-step-") as tmp:
        log_path = Path(tmp) / "timeout.log"
        started = time.monotonic()
        with contextlib.redirect_stdout(io.StringIO()):
            code = _run_command([sys.executable, "-c", _CI_STEP_TIMEOUT_CHILD], log_path, 2, Path(tmp), None)
        elapsed = time.monotonic() - started
        text = log_path.read_text(encoding="utf-8", errors="replace")
        match = re.search(r"grandchild=(\d+)", text)
        grandchild = int(match.group(1)) if match else 0
        dead = False
        if grandchild:
            for _ in range(20):
                if not _pid_alive(grandchild):
                    dead = True
                    break
                time.sleep(0.1)
        timeout_ok = code == 124 and "TIMEOUT" in text and elapsed < 7.0 and grandchild > 0 and dead
        if timeout_ok:
            detected.append(
                {
                    "fixture": "timeout_kills_process_tree",
                    "detail": f"子进程与继承 stdout 的后代在 {elapsed:.1f}s 被超时杀掉（exit=124）",
                }
            )
    # 反例：GitHub Actions 上 flutter test 默认走 github reporter，日志里没有 "+N" 进度行；
    # 测试名里的 U+007F 含 "+007"，旧正则把它当成 passed=007（CI GATE 行实测）。
    # 本地 compact reporter 的进度行也必须只认行首 "MM:SS +N"，不能被同一行的测试名带偏。
    step = next(item for item in load_registry()["steps"] if item["id"] == "flutter.test")
    cases = [
        (
            "github reporter（CI 实测形态）",
            "✅ test/connect_string_test.dart: 拒绝「...」—— 控制字符 U+007F（DEL）：必须拒\n"
            "✅ test/other_test.dart: 普通用例\n"
            "🎉 1164 tests passed, 4 skipped.\n",
            "passed=1164 skipped=4 failed=0",
        ),
        (
            "github reporter 失败形态",
            "❌ test/foo_test.dart: 坏用例\n"
            "::error::1160 tests passed, 4 failed, 2 skipped.\n",
            "passed=1160 skipped=2 failed=4",
        ),
        (
            "compact reporter（本地 -j 1）",
            "\r00:01 +123: test/connect_string_test.dart: 拒绝「...」—— 控制字符 U+007F（DEL）：必须拒"
            "\r00:02 +124: test/connect_string_test.dart: 拒绝「...」—— 控制字符 U+007F（DEL）：必须拒",
            "passed=124 skipped=0 failed=0",
        ),
    ]
    parsed = [(label, _detail(step, log, 0), want) for label, log, want in cases]
    parse_ok = all(got == want for _, got, want in parsed)
    if parse_ok:
        detected.append(
            {
                "fixture": "flutter_test_detail_ignores_test_name",
                "detail": "github/compact reporter 日志均解析为真实计数（U+007F 不再被当成 +007）",
            }
        )
    return detected, timeout_ok and parse_ok


def run_step(step: dict, platform: str, wsl: bool) -> dict:
    cwd = ROOT / step.get("cwd", ".")
    argv = list(step["argv"])
    step_env = {key: str(value) for key, value in (step.get("env") or {}).items()}
    if wsl:
        inner = [f"cd {shlex.quote(_to_wsl_path(cwd))}"]
        for key, value in step_env.items():
            inner.append(f"export {key}={shlex.quote(value)}")
        inner.append("exec " + " ".join(shlex.quote(arg) for arg in argv))
        command = ["wsl.exe", "--", "bash", "-lc", " && ".join(inner)]
        run_env = {"WSL_UTF8": "1"}
    else:
        command = _host_argv(argv)
        run_env = step_env
    timeout_s = int(step.get("timeout_min", 10) * 60)
    log_path = LOG_DIR / f"{step['id']}.log"
    print(f"\n=== STEP {step['id']} (gate={step['gate']}, platform={platform}) ===", flush=True)
    code = _run_command(command, log_path, timeout_s, cwd, run_env)
    text = log_path.read_text(encoding="utf-8", errors="replace")
    skip_regex = step.get("skip_regex")
    skip = None
    if skip_regex:
        match = re.search(skip_regex, text, re.MULTILINE)
        if match and code == 0:
            skip = match.groupdict().get("reason") or match.group(0)
    if skip is not None:
        status, detail = "SKIP", f"skip {skip}"
    elif code == 0:
        status, detail = "PASS", _detail(step, text, code)
    else:
        status, detail = "FAIL", _detail(step, text, code)
    # 重试的痕迹必须在 step 日志与 job 输出里都留下：PASS 也要打，否则「抖过」就没了。
    retried = _print_ctest_retries(text)
    if retried and status == "PASS":
        detail = f"{detail} retried={'|'.join(retried)}"
    _record_gate(log_path, step["gate"], status, detail)
    print(f"GATE {step['gate']}={status} detail={detail}", flush=True)
    print(f"LOG  {log_path.relative_to(ROOT).as_posix()}", flush=True)
    if status == "FAIL":
        # 同一条信息再打一份 workflow 命令：它会变成 GitHub 的 annotation，
        # 这样即使拿不到 job 日志，也能在 run 页面/API 上看到是哪一门、什么明细。
        print(f"::error::GATE {step['gate']}=FAIL detail={detail}", flush=True)
        tail = [line.rstrip() for line in text.strip().splitlines() if line.strip()][-15:]
        for line in tail:
            print(f"  | {line}", flush=True)
    return {"id": step["id"], "gate": step["gate"], "status": status, "detail": detail, "exit": code}


def _included(step: dict, platform: str) -> bool:
    """平台选择：wsl 只跑 Linux 专属步骤（两端命令相同的 gates/go/android 已在宿主机跑过）。"""
    if platform == "wsl":
        return "linux" in step["platforms"] and "windows" not in step["platforms"]
    return platform in step["platforms"]


def _record_gate(log_path: Path, gate: str, status: str, detail: str) -> None:
    """把 GATE 行也写进该 step 的日志：--annotate 只读日志，不依赖 stdout。"""
    log_path.parent.mkdir(parents=True, exist_ok=True)
    with log_path.open("a", encoding="utf-8") as handle:
        handle.write(f"GATE {gate}={status} detail={detail}\n")


def _skipped(step: dict, platform: str) -> dict:
    detail = f"platform={platform}"
    print(f"\n=== STEP {step['id']} (gate={step['gate']}, platform={platform}) ===")
    _record_gate(LOG_DIR / f"{step['id']}.log", step["gate"], "SKIP", detail)
    print(f"GATE {step['gate']}=SKIP detail={detail} not runnable on this host", flush=True)
    return {"id": step["id"], "gate": step["gate"], "status": "SKIP", "detail": detail, "exit": 0}


def cmd_run(registry: dict, platform: str, job_ids: list[str], keep_going: bool) -> int:
    if platform == "host":
        platform = "windows" if os.name == "nt" else "linux"
    results: list[dict] = []
    jobs = registry["jobs"] if not job_ids else [job for job in registry["jobs"] if job["id"] in job_ids]
    if job_ids and len(jobs) != len(job_ids):
        known = ", ".join(job["id"] for job in registry["jobs"])
        missing = [job_id for job_id in job_ids if job_id not in {job["id"] for job in jobs}]
        print(f"未知 job：{', '.join(missing)}（可选：{known}）", file=sys.stderr)
        return 2
    for job in jobs:
        print(f"\n##### JOB {job['id']} (runner={job['runner']}, timeout={job['timeout_min']}min) #####", flush=True)
        for step in _steps_of_job(registry, job["id"]):
            if not _included(step, platform):
                results.append(_skipped(step, platform))
                continue
            result = run_step(step, platform, wsl=(platform == "wsl"))
            results.append(result)
            if result["status"] == "FAIL" and not keep_going:
                break
    passed = sum(1 for item in results if item["status"] == "PASS")
    failed = sum(1 for item in results if item["status"] == "FAIL")
    skipped = sum(1 for item in results if item["status"] == "SKIP")
    print(
        f"\nSUMMARY platform={platform} pass={passed} fail={failed} skip={skipped} total={len(results)}",
        flush=True,
    )
    return 1 if failed else 0


def _walk_jobs(path: Path) -> dict[str, dict[str, list[str]]]:
    """按 job 收集 ci_step 的 `--step` 与 `--annotate` 引用（annotate 用来核对注解步骤没写错 job）。"""
    jobs: dict[str, dict[str, list[str]]] = {}
    current: str | None = None
    in_jobs = False
    step_re = re.compile(r"ci_step\.py --step ([A-Za-z0-9_.-]+)")
    annotate_re = re.compile(r"ci_step\.py --annotate ([A-Za-z0-9_.-]+)")
    job_re = re.compile(r"^  ([A-Za-z0-9_-]+):\s*$")
    timeout_re = re.compile(r"^    timeout-minutes:\s*(\d+)")
    for raw in path.read_text(encoding="utf-8").splitlines():
        if raw.startswith("jobs:"):
            in_jobs = True
            current = None
            continue
        if not in_jobs:
            continue
        # 只把顶格的 `key:`（如 `on:`）当成 jobs 段结束；run 块里的 heredoc 正文
        # （`import sys, zipfile` 这种）也是顶格，不能据此判定 jobs 结束。
        if raw and not raw.startswith(" ") and re.match(r"^[A-Za-z_][A-Za-z0-9_-]*:", raw):
            in_jobs = False
            current = None
            continue
        match = job_re.match(raw)
        if match and match.group(1) not in _NOT_JOBS:
            current = match.group(1)
            jobs[current] = {"steps": [], "annotations": [], "timeout": ""}
            continue
        if current:
            timeout_match = timeout_re.match(raw)
            if timeout_match:
                jobs[current]["timeout"] = timeout_match.group(1)
            jobs[current]["steps"].extend(step_re.findall(raw))
            jobs[current]["annotations"].extend(annotate_re.findall(raw))
    return jobs


def _parse_workflow(path: Path) -> dict[str, list[str]]:
    return {job_id: entry["steps"] for job_id, entry in _walk_jobs(path).items()}


def cmd_verify_workflow(registry: dict, path: Path) -> int:
    if not path.is_file():
        print(f"找不到 workflow：{path}", file=sys.stderr)
        return 2
    workflow = _parse_workflow(path)
    problems: list[str] = []
    registry_jobs = {job["id"]: job for job in registry["jobs"]}
    for job_id, job in registry_jobs.items():
        if job_id not in workflow:
            problems.append(f"ci.yml 缺少 job {job_id}")
            continue
        if workflow[job_id] != job["steps"]:
            problems.append(f"job {job_id} 的步骤与 steps.json 不一致：yml={workflow[job_id]} json={job['steps']}")
    for job_id in workflow:
        if job_id not in registry_jobs:
            problems.append(f"ci.yml 有 steps.json 里不存在的 job：{job_id}")
    # 超时是两处各写一份（yml 是 GitHub 真正执行的，steps.json 是清单）：不一致就等于没钉住。
    timeouts = {job_id: entry.get("timeout", "") for job_id, entry in _walk_jobs(path).items()}
    for job_id, job in registry_jobs.items():
        actual = timeouts.get(job_id, "")
        if actual and actual != str(job["timeout_min"]):
            problems.append(f"job {job_id} 的 timeout-minutes 两处不一致：yml={actual} json={job['timeout_min']}")
    all_ids = [step["id"] for step in registry["steps"]]
    referenced = [step_id for steps in workflow.values() for step_id in steps]
    for step_id in referenced:
        if step_id not in all_ids:
            problems.append(f"ci.yml 引用了不存在的 step：{step_id}")
    # 超时预算：job 的 timeout-minutes 必须容得下「它那些**有实测数据**的步骤上限之和 + 预留」。
    # 为什么按步骤上限而不是实测墙钟：上限才是某一步可能真的跑到的地方，跑到上限时 job 若先被 GitHub
    # 掐掉，GATE 行 / 重试 WARNING / SUMMARY 全都没写出来 —— 红的现场就没了。2026-12-11 就是这么踩到的：
    # msvc.build 12 + msvc.ctest 10 = 22，正好等于 native-msvc 的 22 分钟。
    # 只对有 `measured.wall_sec` 的步骤断言：没有实测的车道这里不做任何声称（宁可少断言，不拍脑袋）。
    reserve_min = 5
    steps_by_id = {step["id"]: step for step in registry["steps"]}
    for job in registry["jobs"]:
        measured_steps = [steps_by_id[step_id] for step_id in job["steps"] if steps_by_id[step_id].get("measured")]
        if len(measured_steps) != len(job["steps"]):
            continue
        budget = sum(int(step.get("timeout_min", 0)) for step in measured_steps)
        if job["timeout_min"] < budget + reserve_min:
            problems.append(
                f"job {job['id']} 的 timeout_min={job['timeout_min']} 不够：有实测的步骤上限合计 {budget} 分钟 "
                f"+ 预留 {reserve_min} 分钟（checkout/装工具链/上传）"
            )
    # ctest 步骤还额外要求容得下「最慢用例再跑一遍」：--repeat until-pass:N 下最坏是
    # 套件时长 + 最慢用例 ×(N-1)。measured 来自实测，写在 steps.json 里并注明出处。
    for step in registry["steps"]:
        measured = step.get("measured") or {}
        if "ctest" not in step["argv"] or "suite_sec" not in measured:
            continue
        repeats = 1
        if "--repeat" in step["argv"]:
            spec = step["argv"][step["argv"].index("--repeat") + 1]
            repeats = int(spec.split(":")[-1]) if ":" in spec else 2
        worst = float(measured["suite_sec"]) + float(measured["slowest_case_sec"]) * (repeats - 1)
        cap = int(step.get("timeout_min", 0)) * 60
        if cap < worst + 60:
            problems.append(
                f"step {step['id']} 的 timeout_min={step.get('timeout_min')} 容不下重试：实测套件 "
                f"{measured['suite_sec']}s + 最慢用例 {measured['slowest_case_sec']}s×(repeat-1) = {worst:.0f}s，"
                f"还要留 60s 给写 GATE/annotation"
            )
    # 同一个 step 可以在不同 job 里重复（如 flutter.pub），但同一个 job 里出现两次一定是复制粘贴的错误。
    for job_id, step_ids in workflow.items():
        duplicates = {step_id for step_id in step_ids if step_ids.count(step_id) > 1}
        for step_id in sorted(duplicates):
            problems.append(f"step {step_id} 在 job {job_id} 里被重复执行")
    # msvc.build 只能出现在 native-msvc：flutter-build 跑在 windows-2022（Flutter 需要 VS 17），
    # 而那个镜像的 Windows SDK 缺 WGC 的 wdf/winrt 头，编不了 win_media —— 产物靠 artifact 传过去。
    # 谁哪天把它加回 flutter-build，这里直接红。
    build_jobs = sorted(job_id for job_id, steps in workflow.items() if "msvc.build" in steps)
    if build_jobs != ["native-msvc"]:
        problems.append(f"msvc.build 只允许出现在 native-msvc（现在：{build_jobs or '无'}）")
    # 注解步骤自己也得有门禁：写错 job id 会让 `--annotate` 返回 2，
    # 而它带 `if: always()`，会把本来绿的 job 变成红的（比漏注解更糟）。
    annotations = {job_id: entry["annotations"] for job_id, entry in _walk_jobs(path).items()}
    for job_id in registry_jobs:
        found = annotations.get(job_id, [])
        if found != [job_id]:
            problems.append(f"job {job_id} 的 --annotate 步骤应为恰好一条 `--annotate {job_id}`，实际 {found}")
    for job_id, found in annotations.items():
        for target in found:
            if target not in registry_jobs:
                problems.append(f"job {job_id} 的 --annotate 指向不存在的 job：{target}")
    if problems:
        for problem in problems:
            print(f"WORKFLOW-MISMATCH {problem}", file=sys.stderr)
        return 1
    step_count = sum(len(steps) for steps in workflow.values())
    print(f"workflow OK: {len(workflow)} jobs, {step_count} steps, 与 steps.json 逐条一致")
    return 0


def cmd_check_versions(registry: dict, names: list[str]) -> int:
    toolchains = registry["toolchains"]
    failures = 0
    for name in names:
        spec = toolchains.get(name)
        if spec is None:
            print(f"未知工具：{name}（steps.json toolchains 里没有）", file=sys.stderr)
            failures += 1
            continue
        argv = _host_argv(list(spec["argv"]))
        try:
            proc = subprocess.run(argv, capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=120)
            output = (proc.stdout or "") + (proc.stderr or "")
        except (OSError, subprocess.TimeoutExpired) as exc:
            # ::error:: 让原因直接进 GitHub 的 annotation（没有 job 日志权限时也能看到）。
            print(f"::error::TOOL {name}=MISSING ({exc})")
            print(f"TOOL {name}=MISSING ({exc})", file=sys.stderr)
            failures += 1
            continue
        match = re.search(spec["regex"], output, re.MULTILINE)
        actual = match.group(1) if match else "(未解析)"
        expected = spec.get("expect")
        if expected is None:
            print(f"TOOL {name}={actual} (recorded, no assertion)")
            continue
        if _version_matches(actual, expected, spec.get("match", "exact")):
            print(f"TOOL {name}={actual} expected={expected} OK")
        else:
            print(f"::error::TOOL {name}={actual} expected={expected} MISMATCH")
            print(f"TOOL {name}={actual} expected={expected} MISMATCH", file=sys.stderr)
            failures += 1
    return 1 if failures else 0


def _version_matches(actual: str, expected: str, match: str) -> bool:
    """`match: prefix` 用于「上游自己给版本号加后缀」的工具。

    两种真实情况：runner 的 setup-python 在 Ubuntu 26.04 上没有 3.12.10（只有 3.12.x），
    而 PyPI 的 ninja 1.13.2 wheel 自报 `1.13.2.git.kitware.jobserver-pipe-1`。
    段号边界按 `.` 切，避免 `3.1` 前缀匹配上 `3.12`。
    """
    if match == "exact":
        return actual == expected
    if actual == expected:
        return True
    wanted = expected.count(".") + 1
    actual_parts = actual.split(".")
    if len(actual_parts) < wanted:
        return False
    return ".".join(actual_parts[:wanted]) == expected


def cmd_list(registry: dict) -> int:
    print(f"runners: ubuntu={registry['runners']['ubuntu']} windows={registry['runners']['windows']}")
    for job in registry["jobs"]:
        print(f"\njob {job['id']}  runner={job['runner']}  timeout={job['timeout_min']}min")
        for step in _steps_of_job(registry, job["id"]):
            print(f"  {step['id']:<24} gate={step['gate']:<24} platforms={','.join(step['platforms'])}")
    return 0


# 失败日志里最有信息量的几段：CMake 配置错误、Gradle 的 What went wrong、
# 编译器/链接器的 error、Python traceback 之外的 fatal error。
_ANNOTATE_KEYWORDS = (
    "CMake Error",
    "FAILURE:",
    "What went wrong",
    "fatal error",
    "error C",
    "error:",
)


def _annotation_section(text: str, limit: int = 15) -> list[str]:
    """从失败日志里取「关键字段落」：命中第一个关键字后连续 limit 行。

    命中优先按 _ANNOTATE_KEYWORDS 的顺序，所以 `FAILURE:`（Gradle）与
    `CMake Error` 都比零散的 `error:` 行更早被选中；都没命中时退回日志尾部。
    """
    lines = [line.rstrip() for line in text.splitlines() if line.strip() and not line.startswith("GATE ")]
    for keyword in _ANNOTATE_KEYWORDS:
        for index, line in enumerate(lines):
            if keyword in line:
                return lines[index : index + limit]
    return lines[-limit:]


# ctest 的失败现场不在「关键字」里：断言文本被夹在 `Start 87: <用例>` 与下一段之间，
# 日志尾部只剩 `0% tests passed, 1 tests failed out of 88`。曾经只看尾部，于是
# 2026-12-10 的 `unlock_service_json` 失败在 annotation 里只留下「Start 87」，
# 看不出是断言还是崩溃 —— 只能本地重跑 60 遍去猜，那是一次纯浪费的验证。
_CTEST_FAILED_HEADER = "The following tests FAILED:"
_CTEST_FAILED_LINE = re.compile(r"^\s*(?P<num>\d+)\s*-\s*(?P<name>\S+)\s*\((?P<verdict>[^)]*)\)\s*$")
_CTEST_VERDICT_LINE = re.compile(
    r"^\s*(?P<num>\d+)/(?P<total>\d+)\s+Test\s+#(?P<idx>\d+):\s+"
    r"(?P<name>\S+).*?(?P<verdict>Passed|Failed|\*\*\*.*)"
)
_CTEST_START = re.compile(r"^\s*(?:Start\s+(?P<num>\d+):|(?P<vnum>\d+):\s)")
# 失败现场里真正说明原因的形态（断言、异常、崩溃、超时）。命中就优先贴这些行。
_CTEST_REASON = re.compile(
    r"FAIL|assert|Assert|expect|Expect|Exception|SegFault|terminate|abort|Abort|signal|SIGSEGV|SIGABRT"
    r"|ERROR|Error|error:|timeout|Timeout|not found|missing"
)


def _ctest_failed_tests(text: str) -> list[dict]:
    """把 ctest 日志里失败用例的「名字 + 判词 + 该用例自己的输出」取出来。

    兼容两种调用：`--output-on-failure`（用例输出不带行号前缀）与 `-V`（每行以 `NN: ` 开头）。
    取不到就返回空表，调用方退回原来的尾部贴法。
    """
    lines = text.splitlines()
    header = None
    for index, line in enumerate(lines):
        if _CTEST_FAILED_HEADER in line:
            header = index
            break
    if header is None:
        return []
    failures: list[dict] = []
    for line in lines[header + 1 :]:
        match = _CTEST_FAILED_LINE.match(line)
        if not match:
            continue
        failures.append({"num": match.group("num"), "name": match.group("name"), "verdict": match.group("verdict")})
        if len(failures) >= 3:  # annotation 有配额：贴前三条就够定位，其余在 LOG 里
            break
    for failure in failures:
        num = failure["num"]
        # `--output-on-failure` 把用例输出紧贴在该用例判词行之后（`87/88 Test #87: name ***Failed 0.01 sec`），
        # `-V` 则夹在 `Start 87: Test command:` 与判词行之间、每行带 `NN: ` 前缀。两种都要认。
        block: list[str] = []
        collecting = False
        for line in lines:
            if re.match(rf"^\s*(?:Start\s+{num}:|{num}:)", line) and not collecting:
                collecting = True
                continue
            verdict_match = re.match(rf"^\s*\d+/\d+\s+Test\s+#{num}:", line)
            if verdict_match:
                # -V 口径：输出在判词行**之前**，此时 block 非空，判词行就是本用例的结尾。
                # --output-on-failure 口径：输出紧跟判词行**之后**，此时 block 还是空的，继续收。
                if collecting and block:
                    break
                collecting = True
                continue
            if collecting and (re.match(r"^\s*\d+/\d+\s+Test\s+#", line) or re.match(r"^\s*Start\s+\d+:", line)):
                break
            if collecting and line.strip():
                block.append(re.sub(rf"^{num}:\s?", "", line.rstrip()))
        reasons = [line for line in block if _CTEST_REASON.search(line)]
        failure["lines"] = (reasons or block)[-6:]
        failure["lines_total"] = len(block)
    return failures


# 首跑那行带 `N/M ` 前缀（`1/88 Test #88: … ***Failed`），重跑那行**没有**
# （实测：`    Test #88: …   Passed`）。所以前缀必须可选，否则重试永远数不到。
_CTEST_RESULT_LINE = re.compile(
    r"^\s*(?:\d+/\d+\s+)?Test\s+#(?P<idx>\d+):\s+(?P<name>\S+)\s+.*?(?P<verdict>Passed|Failed|\*\*\*.*)"
)


def _ctest_retries(text: str) -> list[str]:
    """返回「首跑没过、重跑才过」的用例名。

    `ctest --repeat until-pass:N` 会把同一个用例跑多遍，日志里就有多行结果；只看最后一行会把
    重试吞掉 —— 于是「这台机器上它抖了一下」被记成干净的绿。重试本身是止血手段（真实时间/节奏
    断言在忙机器上会抖），但**抖过这件事必须可见**，否则下一次它变成稳定红时没人知道它早就抖了。
    """
    seen: dict[str, dict] = {}
    for line in text.splitlines():
        match = _CTEST_RESULT_LINE.match(line)
        if not match:
            continue
        entry = seen.setdefault(match.group("idx"), {"name": match.group("name"), "count": 0, "last": ""})
        entry["count"] += 1
        entry["last"] = match.group("verdict").strip()
    return [entry["name"] for entry in seen.values() if entry["count"] > 1 and entry["last"].startswith("Passed")]


def _print_ctest_retries(text: str) -> list[str]:
    retries = _ctest_retries(text)
    for name in retries:
        print(f"WARNING ctest-retry {name}（首跑未通过，重跑通过；见 COL-257）", flush=True)
    return retries


def _step_exit_code(text: str) -> str:
    """`_run_command` 在日志末尾写的 `# exit=<code> elapsed=…`：进程退出码，崩溃时是最直接的证据。"""
    for line in reversed(text.splitlines()):
        match = re.match(r"^# exit=(-?\d+) elapsed=", line)
        if match:
            return match.group(1)
    return ""



def _lasttest_sections(names: list[str]) -> dict[str, list[str]]:
    """从 ctest 的 `Testing/Temporary/LastTest.log` 里取失败用例的段落。

    为什么还要这一份：step 日志只留下 `--output-on-failure` / `-V` 打出来的东西，被截断或
    被并发输出插花时就不完整；LastTest.log 是按用例分段落的原始记录，红在哪条、为什么，
    这里能读全。找不到这份文件不算失败（某些步骤不是 ctest），静默跳过。
    """
    candidates = list(ROOT.glob("build/**/Testing/Temporary/LastTest.log"))
    if not candidates:
        return {}
    newest = max(candidates, key=lambda path: path.stat().st_mtime)
    blocks: dict[str, list[str]] = {}
    current: str | None = None
    for line in newest.read_text(encoding="utf-8", errors="replace").splitlines():
        header = re.match(r"^\s*\d+/\d+ Testing: (.+)$", line)
        if header:
            current = header.group(1).strip()
            blocks.setdefault(current, [])
            continue
        if current and line.strip():
            blocks[current].append(line.rstrip())
    return {name: blocks.get(name, []) for name in names}


def _print_probe_warnings(job_id: str, limit: int) -> int:
    """把 build/ci/logs/probe.*.log（job 里 shell 探针的产物）的关键行打成 warning。

    探针不参与门禁判定，只回答「这台 runner 上到底有没有 X」；失败时它们比 step 日志更早
    给出结论（例如 setup-python 挂掉时，build/ci/logs 里一条 GATE 都不会有）。
    """
    printed = 0
    for path in sorted(LOG_DIR.glob("probe.*.log")):
        for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
            if printed >= limit:
                return printed
            if not line.strip():
                continue
            print(f"::warning title={job_id}::probe {path.stem}: {_escape_annotation(line.rstrip())}")
            printed += 1
    return printed


def _escape_annotation(text: str) -> str:
    return text.replace("%", "%25").replace("\r", "").replace("\n", " ")[:400]


def cmd_annotate(registry: dict, job_id: str, job_status: str = "") -> int:
    """把一个 job 的失败原因打成 GitHub annotation（不需要 job 日志权限）。

    只读 build/ci/logs/<step>.log 里最后一条 GATE 行与失败 step 的最后几行：
    annotation 有数量上限（每步 10 条），所以不整段转发日志。
    `job_status` 来自 `${{ job.status }}`：没有任何 GATE 记录时，是它告诉我们是「红了」还是「还没跑到」。
    """
    job = next((item for item in registry["jobs"] if item["id"] == job_id), None)
    if job is None:
        print(f"未知 job：{job_id}", file=sys.stderr)
        return 2
    records: list[tuple[dict, str, str]] = []
    for step in _steps_of_job(registry, job_id):
        log_path = LOG_DIR / f"{step['id']}.log"
        if not log_path.is_file():
            continue
        text = log_path.read_text(encoding="utf-8", errors="replace")
        gates = [line for line in text.splitlines() if line.startswith("GATE ")]
        if gates:
            records.append((step, gates[-1], text))
    retried: list[tuple[str, str]] = []
    for step, _gate, text in records:
        for name in _ctest_retries(text):
            retried.append((step["id"], name))
    for step_id, name in retried[:6]:
        print(f"::warning title={job_id}::ctest-retry {name} (step={step_id}) 首跑未通过，重跑通过")
    passed = sum(1 for _, gate, _ in records if "=PASS " in gate)
    failed = [item for item in records if "=FAIL " in item[1]]
    skipped = sum(1 for _, gate, _ in records if "=SKIP " in gate)
    logged = {step["id"] for step, _, _ in records}
    suffix = ""
    if failed:
        step, gate, text = failed[0]
        print(f"::error title={job_id}::{_escape_annotation(gate)}")
        # GitHub 每步只保留 10 条 error + 10 条 warning，超出静默丢弃。
        # 所以：error 给「GATE 行 + 关键字段落（最多 6 行）+ LOG」，
        # warning 给其余尾部行（最多 8 行）——这样最坏情况也不会把 LOG 行挤掉。
        # ctest 类步骤：先贴「哪一条用例、什么判词、它自己的输出」。退出码一起给，
        # 因为「断言失败」与「进程被信号打死」在 ctest 里长得几乎一样（都是 failed），
        # 但修法完全不同 —— 前者改代码，后者查共享状态/环境。
        ctest_failures = _ctest_failed_tests(text)
        exit_code = _step_exit_code(text)
        if ctest_failures:
            names = ", ".join(item["name"] for item in ctest_failures)
            print(
                f"::error title={job_id}::FAILED-TESTS {names} "
                f"(step exit={exit_code or '?'}, "
                + ", ".join(f"{item['name']}: {item['verdict']}" for item in ctest_failures)
                + ")"
            )
            # `all_suites` 是汇总入口，它的「输出」就是全部用例的日志（1822 行）；排到最后，
            # 否则最有信息量的那条用例会被它挤出 annotation 的配额。
            ordered = sorted(ctest_failures, key=lambda item: (item["name"] == "all_suites", not item["lines"]))
            for item in ordered[:2]:
                if not item["lines"]:
                    continue
                print(
                    f"::error title={job_id}::{item['name']} 输出（共 {item['lines_total']} 行，取末尾 "
                    f"{len(item['lines'])} 行）"
                )
                for line in item["lines"][:4]:
                    print(f"::error title={job_id}::{_escape_annotation('  ' + line)}")
            # LastTest.log：同一个用例的分段落，补上 step 日志里可能被截断的部分。
            lasttest = _lasttest_sections([item["name"] for item in ctest_failures])
            for item in ordered[:2]:
                block = lasttest.get(item["name"]) or []
                reason = [line for line in block if _CTEST_REASON.search(line)]
                for line in (reason or block)[-3:]:
                    print(f"::error title={job_id}::LastTest.log[{item['name']}] {_escape_annotation(line)}")
        section = _annotation_section(text) if not ctest_failures else []
        for line in section[:6]:
            print(f"::error title={job_id}::{_escape_annotation('  ' + line)}")
        print(f"::error title={job_id}::LOG build/ci/logs/{step['id']}.log")
        shown = {line.strip() for line in section}
        tail = [
            line.rstrip()
            for line in text.splitlines()
            if line.strip() and not line.startswith("GATE ") and line.strip() not in shown
        ][-8:]
        # warning 配额（每步 10 条）先给探针：工具链/环境类失败，step 日志往往是空的，
        # 而 job 里 shell 探针写下的 build/ci/logs/probe.*.log 才是唯一有信息量的东西。
        used = _print_probe_warnings(job_id, limit=6)
        for line in tail[: 8 - used]:
            print(f"::warning title={job_id}::{_escape_annotation('  ' + line)}")
    elif job_status and job_status != "success":
        # 一条 GATE 都没有还红：红在装工具链或第三方 action 上，我们的步骤根本没跑。
        # 这时打 0/0/0 的 SUMMARY 是误导，必须明说是哪一段没跑到。
        no_log = [step["id"] for step in _steps_of_job(registry, job_id) if step["id"] not in logged]
        print(
            f"::error title={job_id}::GATE ?=FAIL detail=job status={job_status}，"
            "没有任何 step 产生 GATE 记录（失败发生在装工具链/action 阶段）"
        )
        if no_log:
            print(f"::error title={job_id}::NO-LOG 未跑到的 step：{', '.join(no_log)}")
        suffix = " no-gate-records"
    suffix += f" retried={len(retried)}" if retried else ""
    print(f"::notice title={job_id}::SUMMARY job={job_id} pass={passed} fail={len(failed)} skip={skipped}{suffix}")
    return 0


def main(argv: list[str]) -> int:
    _configure_utf8_output()
    parser = argparse.ArgumentParser(
        prog="ci_step.py", description="按 steps.json 执行 CI 步骤（远端与本地同一份清单）"
    )
    parser.add_argument("--list", action="store_true", help="列出 job / step")
    parser.add_argument("--step", default="", help="只跑一个 step id")
    parser.add_argument("--job", action="append", default=[], help="只跑指定 job（可重复）")
    parser.add_argument("--platform", default="", choices=["host", "windows", "linux", "wsl"], help="按平台选择步骤")
    parser.add_argument(
        "--keep-going", action="store_true", help="step 失败后继续跑完（本地诊断；CI 由 workflow 逐步中断）"
    )
    parser.add_argument(
        "--verify-workflow", default="", metavar="PATH", help="校验 workflow 与 steps.json 是否逐条一致"
    )
    parser.add_argument("--check-versions", default="", metavar="A,B", help="断言工具版本等于 steps.json 的 pin")
    parser.add_argument(
        "--annotate", default="", metavar="JOB", help="把 job 的失败原因打成 ::error:: annotation（CI 用）"
    )
    parser.add_argument("--selftest", action="store_true", help="超时杀进程树与 flutter_test 明细解析的负向自测")
    parser.add_argument("--json", action="store_true", help="输出单行 JSON（selftest 用）")
    args = parser.parse_args(argv)
    if args.selftest:
        detected, ok = _selftest()
        payload = {
            "gate": "ci_step",
            "selftest": True,
            "detected": detected,
            "expected": 2,
            "all_detected": ok,
        }
        if args.json:
            print(json.dumps(payload, ensure_ascii=False))
        else:
            for item in detected:
                print(f"DETECTED {item['fixture']} ({item['detail']})")
            print(f"ci_step selftest: {len(detected)}/2 DETECTED -> {'OK' if ok else 'MISS'}")
        return 0 if ok else 1
    registry = load_registry()
    if args.list:
        return cmd_list(registry)
    if args.verify_workflow:
        return cmd_verify_workflow(registry, Path(args.verify_workflow))
    if args.check_versions:
        return cmd_check_versions(registry, [item.strip() for item in args.check_versions.split(",") if item.strip()])
    if args.annotate:
        return cmd_annotate(registry, args.annotate, os.environ.get("JOB_STATUS", ""))
    if args.step:
        by_id = {step["id"]: step for step in registry["steps"]}
        step = by_id.get(args.step)
        if step is None:
            print(f"未知 step：{args.step}", file=sys.stderr)
            return 2
        platform = args.platform or "host"
        if platform == "host":
            platform = "windows" if os.name == "nt" else "linux"
        if not _included(step, platform):
            print(f"step {step['id']} 不支持平台 {platform}（支持：{','.join(step['platforms'])}）", file=sys.stderr)
            return 2
        result = run_step(step, platform, wsl=(platform == "wsl"))
        return 0 if result["status"] in ("PASS", "SKIP") else 1
    if not args.platform:
        parser.error("需要 --platform（或 --step / --list / --verify-workflow / --check-versions）")
    return cmd_run(registry, args.platform, args.job, args.keep_going)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
