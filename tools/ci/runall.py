#!/usr/bin/env python3
"""CI 门禁编排：一条命令按固定顺序跑完全部门禁。

本文件是**本地镜像**（local mirror of ci steps），不是放行依据：
远端 CI（`.github/workflows/ci.yml`，步骤清单 `tools/ci/steps.json`）才是唯一门禁执行者；
本地入口 `bash tools/ci/ci_local.sh` 跑的是与远端逐字相同的命令。
这里保留一条命令是为了让「CI 红」能在本机用同一条命令复现，而不是靠人记步骤。

门禁清单与顺序的唯一真源是本文件的 `GATES`：当前有几道、都是哪些，跑 `--help` 看，
不在这里抄数字（抄一份就漂一份）。

正常模式：每道门禁一行 PASS，任一 FAIL -> exit 1。
`--gate-lines`：每道门禁打一行 `GATE <名字>=PASS|FAIL detail=…`，末尾一行 `GATES <通过>/<总数>`，
供 CI 日志与 `tools/ci/ci_step.py` 一眼定位（默认输出格式不变，兼容既有脚本）。
自测模式（--selftest）：对 EXPECTED_FIXTURES 里的每个违规夹具/场景反向断言，每个必须打印 DETECTED，全中才 exit 0。

用法：
    python tools/ci/runall.py                     # 全部门禁（人读，每道一行 PASS/FAIL）
    python tools/ci/runall.py --gate-lines        # 同上，GATE 行（CI 用）
    python tools/ci/runall.py --json              # 机读结果（供上层流水线）
    python tools/ci/runall.py --only dup,boundary # 只跑指定门禁（可选清单见 --help）
    python tools/ci/runall.py --selftest          # 违规夹具反向断言（EXPECTED_FIXTURES 全中）
"""

from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys
from pathlib import Path


def _decode_output(value: bytes | str | None) -> str:
    """Decode child-process output independently of the Windows console code page."""
    if value is None:
        return ""
    if isinstance(value, bytes):
        return value.decode("utf-8", errors="replace")
    return value

_HERE = Path(__file__).resolve().parent
REPO_ROOT_DEFAULT = _HERE.parents[1]

# 门禁顺序固定：先卡「有没有抄」，再卡「放错层」，再卡「协议漂移」，再卡「三端表一致」/「日志泄漏」/
# 「生产源码里没有硬编码信任值」，最后出指标。
GATES: tuple[tuple[str, str], ...] = (
    ("dup", "dupcheck.py"),
    ("boundary", "boundary_check.py"),
    # 2026-11-29：两份手写的 common 源清单（native/common 与 native/win_media）必须对账。
    # 漏编的表现是 MSVC 全量构建里的 LNK2019，而 MinGW 那套根本不编译 win_media，
    # 所以「MinGW 绿 + 门禁绿」在当时不构成证据。
    ("common_sync", "common_source_sync.py"),
    ("contract", "contract_check.py"),
    # 2026-12-10（COL-236）：契约门禁只对**同一棵生成树**做字段比对；桌面 Dart 与 Android Kotlin
    # 之间手写的同语义镜像（配对码限制、连接状态词、能力表、内置端点、profile 缺省值……）
    # 它管不到。`dup` 只数 token，也管不到「两边值不一样」。这道门禁读显式配对表比对**值**。
    ("semantic", "semantic_sync.py"),
    ("scancode", "check_scancodes.py"),
    ("secret", "secret_leak_check.py"),
    ("trustpin", "trust_pin_check.py"),
    # 2026-12-02（NYCD-83）：空码不再等于"跳过认证"之后，「不认证」只剩显式那一条路。
    # 这条门禁守两件事：每处显式声明都有理由（N+1 命名空间），以及 auth mode 审计行还在。
    ("authgate", "auth_gate.py"),
    ("metrics", "metrics.py"),
    # 2026-12-03 第 10 道：阈值指纹守卫。它守的是上面九道的**输入**——
    # 实测把 [dup] abs_cap_ratio 从 0.015 改成 0.02（一个字符），原本没有任何东西拦得住，
    # 其余门禁照常 PASS。判据的信任根也要有东西看着。
    ("rules_guard", "rules_guard.py"),
    # 2026-12-24（NYCD-382）：第 12 道——文档漂移（路径/图片链接/schema_rev/版本/file:line/常量/冲突标记）。
    ("docs_drift", "docs_drift.py"),
)

# --selftest 必须命中的夹具/场景（按门禁分组的反向断言汇总；条数以本元组为准，不另抄数字）
# 前 5 个是 Stage A 的违规文件；中间 2 个来自 QA 复现（P2-② profile 派生值下沉、
# P2-③ 改名漂移）；后 3 个是 P1-11 新增（required 缺字段、v2 字段偷跑、日志泄漏）。
EXPECTED_FIXTURES: tuple[tuple[str, str], ...] = (
    ("dup", "dup_block_a.cpp"),
    ("dup", "dup_block_b.cpp"),
    # 2026-11-26 P0-9：65 份逐字节相同的文件（运行时临时生成，不入库）必须计入重复体积。
    # 旧实现把「出现 >64 次的窗口」整段跳过，于是**重复得越多越安全**。
    ("dup", "massive_copy_65x.cpp"),
    # 2026-11-26 口径修正：绝对上限随规模推导。两条场景（缩比后走同一条代码路径）+ 三个边界。
    # 少检一条就意味着「地板/比例/覆盖」有一环断了，所以逐条登记，不让总数自动缩水。
    ("dup", "dup_cap_proportional_high_volume_low_ratio"),
    ("dup", "dup_cap_proportional_over_ratio"),
    ("dup", "dup_cap_floor_applies"),
    ("dup", "dup_cap_ratio_applies"),
    ("dup", "dup_cap_explicit_override_wins"),
    ("boundary", "boundary_cross.cpp"),
    ("boundary", "boundary_logic.cpp"),
    ("boundary", "boundary_profile_derived.cpp"),
    # 2026-12-11（COL-255）：平台层 LOC 改成按目录预算表之后，查表这一步本身也要有反证 ——
    # 登记目录按登记值判、超登记值判红、未登记目录按默认值判红。删掉查表就少三条。
    ("boundary", "platform_budget_registered_under_limit"),
    ("boundary", "platform_budget_registered_over_limit"),
    ("boundary", "platform_budget_unregistered_uses_default"),
    # 去注释器认字符串（2026-12-13 B4）：字符串里的注释符不许吞掉后面的代码、真注释仍忽略、
    # raw 串与 ${...} 模板之后代码仍可见。少一条就说明「什么算注释」又退回旧实现。
    ("boundary", "boundary_strip_string_hides_nothing"),
    ("boundary", "boundary_strip_real_comments_ignored"),
    ("boundary", "boundary_strip_raw_and_template"),
    ("boundary", "boundary_strip_go_raw_string"),
    # 2026-12-24（NYCD-382）：common_sync 解析 add_library 时必须剥掉行尾注释，否则注释里提到的
    # 文件名会被当成必需源文件，报不存在的 missing 误伤门禁。
    ("common_sync", "common_sync_inline_comment"),
    ("contract", "contract_tampered.hpp"),
    ("contract", "contract_renamed_error"),
    ("contract", "required_missing.json"),
    ("contract", "v2_field_early.hpp"),
    ("contract", "grant_missing_revoked.hpp"),
    ("contract", "capability_prefix_missing.go"),
    ("contract", "media_header_offset_missing.hpp"),
    ("contract", "input_norm_doc_missing.toml"),
    ("contract", "deprecated_input_coordinates.json"),
    ("contract", "start_roles_wrong_type.toml"),
    ("contract", "lease_expired_id_swapped.hpp"),
    # 跨端同语义镜像（COL-236）：清绿、改一侧值必红并点名两侧 file:line、符号改名必缺失、改回必绿。
    ("semantic", "semantic_clean_pass"),
    ("semantic", "semantic_value_drift"),
    ("semantic", "semantic_symbol_renamed"),
    # 配对表的下限（2026-12-13 B4）：删掉一组必须红、新类别没登记下限必须红、
    # 整张 [floors] 被删也必须红。三条合起来才挡得住「44 组删到 8 组还全绿」。
    ("semantic", "semantic_pair_deleted"),
    ("semantic", "semantic_category_without_floor"),
    ("semantic", "semantic_floors_missing"),
    ("semantic", "semantic_restored_green"),
    # 扫描码表三端一致（P2-K5，独立门禁）：三个场景（NumLock 漂移 / Dart 丢 E0 位 / 手写扩展位常量）
    ("scancode", "scancode_numlock_plain"),
    ("scancode", "scancode_dart_ext_bit_dropped"),
    ("scancode", "scancode_handwritten_ext_bit"),
    ("secret", "secret_in_log.cpp"),
    # 2026-11-26 P0-9：secret 门禁的 8 种假阴性写法各留一份夹具（snake_case 之外的 7 种）。
    # 少任何一种就说明「词根边界 / 驼峰归一 / 插值 / 整对象转储 / .kt 后缀」有一环没修好。
    ("secret", "secret_paircode_go.go"),
    ("secret", "secret_pairingcode_go.go"),
    ("secret", "secret_alias_go.go"),
    ("secret", "secret_struct_dump_go.go"),
    ("secret", "secret_object_v_go.go"),
    ("secret", "secret_kotlin_log.kt"),
    ("secret", "secret_kotlin_println.kt"),
    # 2026-11-27 W1.5：信任值搬进签名 manifest 之后，「生产源码里没有 pin」没有东西在守。
    # 三种形态各留一份夹具（字面量 pin / 跨行拼接的内嵌 CA / PEM 整段粘贴），少一种就说明
    # 「字面量、DER、注释与开发专用文件的排除」有一环没修好。
    ("trustpin", "trustpin_hardcoded_pin.kt"),
    ("trustpin", "trustpin_embedded_ca.go"),
    # 2026-12-23（NYCD-356 F-05）：单行声明与同行拼接两种形态各留一份夹具，
    # 只覆盖跨行纯 base64 会让「带声明前缀的单行字面量」直接绕过第七道门禁。
    ("trustpin", "trustpin_embedded_ca_single_line.kt"),
    ("trustpin", "trustpin_embedded_ca_concat_same_line.go"),
    ("trustpin", "trustpin_embedded_pem.dart"),
    # 2026-12-02（NYCD-83）：认证模式门禁。两种形态各留一份夹具（代码里的配置项、脚本里的命令行旗标），
    # 少一种就说明「配置声明 / 命令行声明」有一环没扫到。
    ("authgate", "authgate_plain_host.cpp"),
    ("authgate", "authgate_flag_script.sh"),
    # 2026-12-03 第 10 道门禁的两条自检：改一个字符必须被抓到；删掉锁文件本身也必须红。
    ("rules_guard", "rules_guard_threshold_one_char"),
    ("rules_guard", "rules_guard_lock_deleted"),
    # 判据的输入不止 rules.toml（2026-12-13 B4）：配对表按组锁定、CLIFF_PIN 与 common_sync
    # 排除名单各一条文本型判据、余量黄线从 Python 搬进 [dup]。四条都必须能红。
    ("rules_guard", "rules_guard_semantic_pair_deleted"),
    ("rules_guard", "rules_guard_cliff_pin_changed"),
    ("rules_guard", "rules_guard_exclusion_list_changed"),
    ("rules_guard", "rules_guard_dup_yellow_changed"),
    # 2026-12-23（NYCD-356 F-04）：TLS 必需用例清单删一条也必须被锁文件抓到。
    ("rules_guard", "rules_guard_tls_case_deleted"),
    # 2026-12-24（NYCD-382）：第 12 道门禁 docs_drift 的必红输入（含图片链接）与两条反向检查。
    ("docs_drift", "docs_drift_path"),
    ("docs_drift", "docs_drift_image"),
    ("docs_drift", "docs_drift_schema"),
    ("docs_drift", "docs_drift_version"),
    ("docs_drift", "docs_drift_line"),
    ("docs_drift", "docs_drift_const"),
    ("docs_drift", "docs_drift_conflict"),
    ("docs_drift", "docs_drift_clean"),
    ("docs_drift", "docs_drift_archive"),
    # 2026-12-03：--only 的局部结果不许冒充全绿——首行必须 PARTIAL:（编排层自检）。
    ("runall", "partial_banner"),
    # 2026-12-23（NYCD-356 F-06）：子进程睡死且后代继承 stdout 时，超时必须真的生效。
    ("ci_step", "timeout_kills_process_tree"),
    # 2026-12-24（NYCD-376）：flutter test 在 GitHub Actions 上默认走 github reporter，
    # 日志里没有 "+N" 进度行；测试名里的 U+007F 含 "+007"，旧正则把 GATE 行写成 passed=007。
    ("ci_step", "flutter_test_detail_ignores_test_name"),
    # COL-261 的下载器（tools/ci/fetch_pinned.sh）不是门禁，但它守的是**所有下载**这条公共路径：
    # 2026-12-11 review 抓到的真 bug 是「传输中途断（rc!=0 但 http_code 已是 200）被当成 4xx 判死」，
    # 没有假 curl 只能靠读代码发现。五条各对应一个分支：重试后成功 / 一直断 / 404 不重试 /
    # 内容不对也要重试 / 命中缓存一次都不下载。
    ("fetchpin", "transient_reset_then_success"),
    ("fetchpin", "midtransfer_200_exits_3"),
    ("fetchpin", "http_404_no_retry"),
    ("fetchpin", "badsha_retries_then_exit3"),
    ("fetchpin", "cache_hit_skips_download"),
    # dup 棘轮三条：同 digest 凭空降值必红、代码真变了不报警、YELLOW 边界 199/200/-1。
    ("dup", "dup_ratchet_drop_over_20pct"),
    ("dup", "dup_ratchet_digest_changed_no_alarm"),
    ("dup", "dup_status_boundary_199_200_neg1"),
)

SELFTEST_GATES: tuple[str, ...] = (
    "dup",
    "boundary",
    "common_sync",
    "contract",
    "semantic",
    "scancode",
    "secret",
    "trustpin",
    "authgate",
    "rules_guard",
    "docs_drift",
)


def _run_gate(name: str, script: str, root: Path, extra: list[str]) -> tuple[int, dict | None, str, str]:
    """执行一个门禁脚本，返回 (exit_code, json_payload, stdout, stderr)。"""
    command = [sys.executable, str(_HERE / script), "--root", str(root), *extra]
    result = subprocess.run(command, capture_output=True, text=False, check=False)
    stdout = _decode_output(result.stdout)
    stderr = _decode_output(result.stderr)
    payload: dict | None = None
    if "--json" in extra:
        for line in reversed(stdout.strip().splitlines()):
            line = line.strip()
            if line.startswith("{") and line.endswith("}"):
                try:
                    payload = json.loads(line)
                except ValueError:
                    payload = None
                break
    return result.returncode, payload, stdout, stderr


def _run_fetchpin_selftest(root: Path) -> tuple[int, dict | None, str, str]:
    """跑 tools/ci/fetch_pinned.sh --selftest --json。

    bash 调不动时（没 bash 的平台）返回 payload=None —— 那时 EXPECTED_FIXTURES 里那五条会 MISS，
    selftest 如实变红，而不是假装通过。
    """
    # bash 路径借 ci_step._bash_path：Windows 上 PATH 里的 bash.exe 首先是 System32 的 WSL 入口，
    # 用它跑脚本会报「No such file or directory」，看起来像仓库缺文件（ci_step 里有实测记录）。
    try:
        from ci_step import _bash_path
        bash = _bash_path()
    except (ImportError, SystemExit) as exc:
        return 1, None, "", f"找不到可用的 Git Bash: {exc}"
    command = [bash, str(root / "tools" / "ci" / "fetch_pinned.sh"), "--selftest", "--json"]
    try:
        result = subprocess.run(command, capture_output=True, text=False, check=False, cwd=str(root))
    except OSError as exc:
        return 1, None, "", f"跑不动 bash: {exc}"
    stdout = _decode_output(result.stdout)
    payload: dict | None = None
    for line in reversed(stdout.strip().splitlines()):
        line = line.strip()
        if line.startswith("{") and line.endswith("}"):
            try:
                payload = json.loads(line)
            except ValueError:
                payload = None
            break
    return result.returncode, payload, stdout, _decode_output(result.stderr)


def _run_ci_step_selftest(root: Path) -> tuple[int, dict | None, str, str]:
    """跑 ci_step.py --selftest --json（超时杀进程树 + flutter_test 明细解析的负向自测）。"""
    command = [sys.executable, str(_HERE / "ci_step.py"), "--selftest", "--json"]
    try:
        result = subprocess.run(command, capture_output=True, text=False, check=False, cwd=str(root))
    except OSError as exc:
        return 1, None, "", f"跑不动 ci_step.py: {exc}"
    stdout = _decode_output(result.stdout)
    payload: dict | None = None
    for line in reversed(stdout.strip().splitlines()):
        line = line.strip()
        if line.startswith("{") and line.endswith("}"):
            try:
                payload = json.loads(line)
            except ValueError:
                payload = None
            break
    return result.returncode, payload, stdout, _decode_output(result.stderr)


def _collect_selftest(
    gate: str,
    code: int,
    payload: dict | None,
    stdout: str,
    stderr: str,
    detected: dict[tuple[str, str], str],
    failures: dict[str, str],
    ok_key: str = "all_detected",
) -> None:
    """把一次门禁自测并入汇总：退出码、all_detected、夹具清单一致性都要过。"""
    if payload is None:
        failures[gate] = f"exit={code} 无 JSON 载荷: {(stderr or stdout).strip()[-300:]}"
        return
    items = payload.get("detected", [])
    for item in items:
        detected[(gate, str(item.get("fixture", "")))] = str(item.get("detail", ""))
    reasons: list[str] = []
    if code != 0:
        reasons.append(f"exit={code}")
    if payload.get(ok_key) is not True:
        reasons.append(f"{ok_key}={payload.get(ok_key)}")
    expected_names = {fixture for name, fixture in EXPECTED_FIXTURES if name == gate}
    reported_names = {str(item.get("fixture", "")) for item in items}
    unlisted = sorted(reported_names - expected_names)
    if unlisted:
        reasons.append("未登记夹具: " + ", ".join(unlisted))
    expected_count = payload.get("expected")
    if isinstance(expected_count, int) and expected_count != len(expected_names):
        reasons.append(f"expected={expected_count} 与 EXPECTED_FIXTURES 的 {len(expected_names)} 条不一致")
    if reasons:
        failures[gate] = "; ".join(reasons)


def _short(item: dict) -> str:
    was, now = item.get("was"), item.get("now")
    return f"{_jwas(was)} -> {_jwas(now)}"


def _jwas(value) -> str:
    import json as _json

    text = _json.dumps(value, ensure_ascii=False, sort_keys=True)
    return text if len(text) <= 40 else text[:39] + "…"


def _summarise(name: str, payload: dict | None, stdout: str) -> str:
    """把门禁 JSON 压成一行摘要。"""
    if payload is None:
        return (stdout.strip().splitlines() or ["(无输出)"])[0][:200]
    if name == "dup":
        headroom = payload.get("abs_headroom")
        ratchet = payload.get("ratchet") or {}
        extra = ""
        if ratchet.get("status") not in (None, "ok"):
            extra = f" ratchet[{ratchet.get('status')}] {str(ratchet.get('detail', ''))[:150]}"
        return (
            f"[{payload.get('dup_status', '?')}] "
            f"ratio={payload.get('ratio')} threshold={payload.get('threshold')} "
            f"files={payload.get('files')} tokens={payload.get('dup_tokens')}/{payload.get('total_tokens')} "
            f"cap={payload.get('abs_cap')}({payload.get('abs_cap_mode')}) "
            f"headroom={headroom if headroom is not None else 'n/a'} "
            f"blocks={len(payload.get('matches', []))}"
            f"{extra}"
        )
    if name == "boundary":
        return (
            f"files={payload.get('files')} violations={len(payload.get('violations', []))} "
            f"platform_loc={payload.get('platform_loc')}"
        )
    if name == "common_sync":
        return (
            f"common={payload.get('common')} win={payload.get('win')} "
            f"excluded={payload.get('excluded')} missing={len(payload.get('missing', []))} "
            f"stale={len(payload.get('stale_exclusions', []))}"
        )
    if name == "contract":
        return (
            f"checks={len(payload.get('checks', []))} files={payload.get('files')} "
            f"schema_rev={payload.get('schema_rev')}"
        )
    if name == "semantic":
        drifts = payload.get("drifts") or []
        first = drifts[0] if drifts else None
        where = f" first={first['pair']}: {str(first.get('detail', ''))[:90]}" if first else ""
        return f"pairs={payload.get('pairs')} drifts={len(drifts)}{where}"
    if name == "scancode":
        check = (payload.get("checks") or [{}])[0]
        return check.get("detail", "(无明细)")
    if name == "secret":
        return f"files={payload.get('files')} leaks={payload.get('leaks', 0)}"
    if name == "trustpin":
        findings = payload.get("findings") or []
        first = findings[0] if findings else None
        where = f" first={first['path']}:{first['line']}" if first else ""
        return f"files={payload.get('files')} violations={payload.get('violations', 0)}{where}"
    if name == "authgate":
        return (
            f"files={payload.get('files')} declarations={payload.get('declarations')} "
            f"allowlisted={payload.get('allowlisted')} unlisted={len(payload.get('unlisted', []))} "
            f"stale={len(payload.get('stale', []))} "
            f"evidence={payload.get('evidence_ok')}/{payload.get('evidence_total')}"
        )
    if name == "metrics":
        reuse = payload.get("reuse_ratio")
        # 平台层 LOC = 0 时 metrics.py 回 null（不可度量）：这里如实显示 n/a，而不是 "None" 或 100%。
        reuse_text = "n/a(平台层 0 行,不可度量)" if reuse is None else reuse
        return (
            f"reuse={reuse_text} (min {payload.get('reuse_min')}) "
            f"dup={payload.get('dup_ratio')} platform_loc={payload.get('platform_loc')} "
            f"report={payload.get('report')}"
        )
    if name == "docs_drift":
        return (
            f"files={payload.get('files_checked')} drifts={payload.get('drift_count')} "
            f"files_with_drift={payload.get('files_with_drift')}"
        )
    if name == "rules_guard":
        changed = payload.get("changed") or []
        added = payload.get("added") or []
        removed = payload.get("removed") or []
        no_why = payload.get("no_why") or []
        first = None
        if changed:
            first = f"{changed[0]['file']} {changed[0]['key']} {_short(changed[0])}"
        elif added:
            first = f"{added[0]['file']} 新增 {added[0]['key']}"
        elif removed:
            first = f"{removed[0]['file']} 删除 {removed[0]['key']}"
        elif no_why:
            first = f"{no_why[0]['file']} {no_why[0]['key']} 无 why"
        where = f" first={first}" if first else ""
        missing = " 缺 rules.lock.json" if payload.get("missing_lock") else ""
        return (
            f"files={payload.get('files')} keys={payload.get('keys')} "
            f"changed={len(changed)} added={len(added)} removed={len(removed)}{missing}{where}"
        )
    return "(unknown gate)"


def run_all(root: Path, only: list[str] | None, as_json: bool, gate_lines: bool = False) -> int:
    """跑全部门禁，返回退出码。"""
    selected = [(name, script) for name, script in GATES if not only or name in only]
    if not selected:
        print(f"runall: --only 未匹配任何门禁（可选 {[name for name, _ in GATES]}）", file=sys.stderr)
        return 2

    # --only 跑出来的是**局部结果**，不许冒充全绿：首行必须打 PARTIAL:（文本模式）。
    # 显式把所有门禁都列进 --only 视同全量，不打。JSON 模式不能在流前面插文本（会砸掉解析器），
    # 改在载荷里带 partial 布尔与 selected 清单。
    partial = bool(only) and set(only) != {name for name, _ in GATES}
    if partial and not as_json:
        print(
            f"PARTIAL: 只跑了 {len(selected)}/{len(GATES)} 道门禁（--only {','.join(only)}）；"
            "这是局部结果，不构成全绿证据"
        )

    results: list[dict] = []
    payloads: dict[str, dict | None] = {}
    failed = False
    passed = 0
    for name, script in selected:
        code, payload, stdout, stderr = _run_gate(name, script, root, ["--json"])
        payloads[name] = payload
        ok = code == 0 and payload is not None and payload.get("status") == "pass"
        failed = failed or not ok
        passed += 1 if ok else 0
        results.append(
            {
                "gate": name,
                "ok": ok,
                "exit": code,
                "summary": _summarise(name, payload, stdout),
                "stderr": stderr.strip()[:400],
            }
        )
        if not as_json:
            if gate_lines:
                print(f"GATE {name}={'PASS' if ok else 'FAIL'} detail={_summarise(name, payload, stdout)}")
            else:
                print(f"{'PASS' if ok else 'FAIL'} {name} {_summarise(name, payload, stdout)}")
            if not ok:
                for line in stderr.strip().splitlines()[:6]:
                    print(f"     {line}")

    if gate_lines and not as_json:
        print(f"GATES {passed}/{len(selected)} {'PASS' if not failed else 'FAIL'}")

    if as_json:
        dup_payload = payloads.get("dup") or {}
        secret_payload = payloads.get("secret") or {}
        print(
            json.dumps(
                {
                    "gates": results,
                    "ok": not failed,
                    # 文本模式的首行 PARTIAL: 对应的机读形态：调用方一眼可判这是局部结果。
                    "partial": partial,
                    "selected": [name for name, _ in selected],
                    "total_gates": len(GATES),
                    # P1-11 汇总：绝对重复 token 与日志泄漏数（供流水线做趋势图/阈值看板）
                    "abs_dup_tokens": dup_payload.get("dup_tokens"),
                    "abs_dup_max_tokens": dup_payload.get("abs_max_tokens"),
                    "secret_leaks": secret_payload.get("leaks"),
                },
                ensure_ascii=False,
            )
        )
    return 0 if not failed else 1


def _configure_utf8_output() -> None:
    """让 runall 自己的中文输出在 GBK 控制台也能打全（门禁脚本由 gatelib 做同样的事）。"""
    for stream in (sys.stdout, sys.stderr):
        reconfigure = getattr(stream, "reconfigure", None)
        if reconfigure is not None:
            reconfigure(encoding="utf-8", errors="replace")


def run_selftest(root: Path, as_json: bool) -> int:
    """对违规夹具做反向断言，返回退出码。"""
    detected: dict[tuple[str, str], str] = {}
    gate_failures: dict[str, str] = {}

    # fetch_pinned.sh 是 bash 不是门禁模块（没有 PASS/FAIL 判据），_run_gate 的
    # `python <script>` 跑不动它，所以单独走一条：位置在这里而不是另起 runner。
    fetch_code, fetch_payload, fetch_out, fetch_err = _run_fetchpin_selftest(root)
    _collect_selftest("fetchpin", fetch_code, fetch_payload, fetch_out, fetch_err, detected, gate_failures, ok_key="ok")

    # ci_step.py 不是门禁（不在 GATES 里），但超时杀进程树是门禁执行器的信任根，同样反向自测。
    ci_code, ci_payload, ci_out, ci_err = _run_ci_step_selftest(root)
    _collect_selftest("ci_step", ci_code, ci_payload, ci_out, ci_err, detected, gate_failures)

    for name, script in GATES:
        if name not in SELFTEST_GATES:
            continue
        code, payload, stdout, stderr = _run_gate(name, script, root, ["--selftest", "--json"])
        _collect_selftest(name, code, payload, stdout, stderr, detected, gate_failures)

    rows: list[dict] = []
    for gate, fixture in EXPECTED_FIXTURES:
        detail = detected.get((gate, fixture), "")
        # runall 自身的编排自检不走门禁脚本：这里自己子进程跑一次 --only，验首行 PARTIAL。
        # 走子进程而不是直接调 run_all，是为了验「从命令行进来」的完整路径（含输出首行）。
        if gate == "runall":
            child_env = {**os.environ, "PYTHONIOENCODING": "utf-8"}
            proc = subprocess.run(
                [sys.executable, str(_HERE / "runall.py"), "--only", "dup"],
                capture_output=True, text=False, check=False, env=child_env,
            )
            first = _decode_output(proc.stdout).strip().splitlines() or [""]
            detail = first[0][:200]
            rows.append(
                {
                    "gate": gate,
                    "fixture": fixture,
                    "detected": first[0].startswith("PARTIAL:") and _decode_output(proc.stdout).count("PASS dup") == 1,
                    "detail": detail,
                }
            )
            continue
        rows.append({"gate": gate, "fixture": fixture, "detected": bool(detail), "detail": detail})

    all_detected = all(row["detected"] for row in rows) and not gate_failures
    if as_json:
        print(
            json.dumps(
                {
                    "gate": "selftest",
                    "rows": rows,
                    "detected": sum(1 for row in rows if row["detected"]),
                    "expected": len(EXPECTED_FIXTURES),
                    "gate_failures": gate_failures,
                    "ok": all_detected,
                },
                ensure_ascii=False,
            )
        )
    else:
        for row in rows:
            status = "DETECTED" if row["detected"] else "MISS"
            print(f"SELFTEST {row['fixture']} {status} ({row['gate']}) {row['detail']}")
        for name, reason in sorted(gate_failures.items()):
            print(f"SELFTEST gate {name} FAIL: {reason}")
        total = sum(1 for row in rows if row["detected"])
        print(f"SELFTEST {total}/{len(EXPECTED_FIXTURES)} DETECTED -> {'OK' if all_detected else 'FAIL'}")
    return 0 if all_detected else 1


def main(argv: list[str]) -> int:
    _configure_utf8_output()
    parser = argparse.ArgumentParser(
        prog="runall.py",
        # 道数从 GATES 现算：写死会在下次加门禁时变成假话（2026-12-02 这里还写着「七道」）。
        description=f"NYCDesk CI 门禁编排（按固定顺序跑全部门禁，当前 {len(GATES)} 道）",
    )
    parser.add_argument("--root", default=str(REPO_ROOT_DEFAULT), help="仓库根目录（默认自动定位）")
    parser.add_argument("--json", action="store_true", help="输出 JSON")
    parser.add_argument(
        "--only",
        default="",
        help=f"只跑逗号分隔的门禁（可选：{','.join(name for name, _ in GATES)}）",
    )
    parser.add_argument(
        "--selftest",
        action="store_true",
        help="违规夹具反向断言（数量见 EXPECTED_FIXTURES，全部命中才 OK）",
    )
    parser.add_argument(
        "--gate-lines",
        action="store_true",
        help="每道门禁打一行 GATE <名字>=PASS|FAIL detail=…（CI 日志用；默认输出格式不变）",
    )
    args = parser.parse_args(argv)

    root = Path(args.root).resolve()
    only = [item.strip() for item in args.only.split(",") if item.strip()]
    if args.selftest:
        return run_selftest(root, args.json)
    return run_all(root, only, args.json, args.gate_lines)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
