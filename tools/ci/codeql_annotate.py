#!/usr/bin/env python3
"""把 CodeQL 的 SARIF 变成 check-run 注解与 job summary（COL-270）。

**为什么需要这一层**：Code scanning 的告警列表要 `security-events: read`，本项目实际可用的凭据只有
Actions: Read + Checks: Read；job 日志要 admin。**但 check-run 注解在公共仓库匿名可读** ——
与 `ci_step.py --annotate` 是同一条思路：发现的原因必须能被没有权限的人看见，
否则「首跑告警分类」这件事只有拿到新权限的人才能做，而没人会一直有那个权限。
（2026-12-12 实测：`code-scanning/alerts`、`code-scanning/analyses`、artifact 下载对现有凭据全部 401。）

**它不是门禁**：永远 exit 0，告警不改 CI 结论（CodeQL 不进合并判据，COL-270）。

输出分四类，顺序即是读法：
  ① `扫描面`：分析到的文件数 / 告警数 / 规则数 —— 用来区分「0 告警」与「0 代码被扫」。
     后者是本仓最怕的假绿。
  ② `规则分布`：每条规则的条数与分诊档位，一眼看出是「某条查询满地漂」还是「几处真问题」。
     档位只是分诊提示（高 = security-severity ≥ 7.0，或规则标 error），**不是判定**：
     真漏洞 / 误报 / 历史存量的判定要人看代码，样本见 docs/ci.md §11.4。
  ③ `抓取诊断`：抓取阶段有 error/warning 时说明数据库可能不完整，此时「0 告警」不作数。
  ④ 明细：`file:line` 注解；全量进 job summary（注解有 10 条/step 的上限）。

两个实测形态（都在这份脚本里被照顾到，别再各踩一遍）：
  * `analyze` 的 `output:` 落地的是**目录**（`results-go.sarif/` 里面才是真 SARIF），按文件读会
    `[Errno 21] Is a directory` —— 这里两种形态都接受。
  * 本仓的 SARIF 把规则放在 `tool.extensions[].rules`（按查询包分组），`tool.driver.rules` 是空的；
    只读 driver 会丢掉全部 severity 元数据。分诊因此三级回退：
    `security-severity` → `problem.severity` → 结果自带的 `level`。

用法：
    python tools/ci/codeql_annotate.py results-go.sarif
    python tools/ci/codeql_annotate.py results-*.sarif
    python tools/ci/codeql_annotate.py --selftest
"""

from __future__ import annotations

import json
import os
import sys
import tempfile
from collections import Counter
from pathlib import Path

LF = chr(10)
CR = chr(13)

# GitHub 每个 step 的注解上限是 10 条，留足余量给扫描面/规则分布/抓取诊断三类。
MAX_DETAIL = 6
# SARIF security-severity 的分档：>=7 按「高」走，>=4 按「中」，其余按「低」。
HIGH_SEVERITY = 7.0
MID_SEVERITY = 4.0
# 只有 >=9 的明细才发 `::error`；7~9 发 warning。理由：本仓首跑 7 条告警全是误报，
# 若按「高」就发 error，PR 上会挂一片红注解 —— 那会训练人「注解都是假的」，比没有注解更糟。
# 这条 workflow 反正不进合并判据，红注解只用来把人拉到真漏洞那一两条上。
CRITICAL_SEVERITY = 9.0


def _configure_utf8() -> None:
    """Windows 控制台默认 GBK：不钉住就会把中文注解打成乱码（CI 里无影响，本机复现时才需要）。"""
    for stream in (sys.stdout, sys.stderr):
        reconfigure = getattr(stream, "reconfigure", None)
        if reconfigure is not None:
            reconfigure(encoding="utf-8", errors="replace")


def _escape_data(text: str) -> str:
    """注解正文的转义：% 与换行会把工作流命令解析搞坏。"""
    return text.replace("%", "%25").replace(CR, "%0D").replace(LF, "%0A")


def _escape_prop(text: str) -> str:
    """注解属性的转义：逗号与冒号是 `key=value,key=value` 的分隔符。"""
    return _escape_data(text).replace(":", "%3A").replace(",", "%2C")


def _rule_severity(rule: dict | None, result_level: str = "") -> tuple[float, str]:
    """返回 (security-severity, 档位)。

    三级回退，顺序不能反：规则的 `security-severity` → 规则的 `problem.severity`
    → **结果自带的 `level`**。最后一级不是装饰：2026-12-12 实测本仓的 CodeQL SARIF 里
    `tool.driver.rules` 是空的，severity 只在 extensions 或 results 里 —— 少一级就会把每一条都
    分进「低」，注解整齐地骗人（`go/zipslip` 也会显示成低）。
    """
    props = (rule or {}).get("properties") or {}
    try:
        score = float(props.get("security-severity") or 0.0)
    except (TypeError, ValueError):
        score = 0.0
    if score >= HIGH_SEVERITY:
        return score, "高"
    if score >= MID_SEVERITY:
        return score, "中"
    if score:
        return score, "低"
    problem = str(props.get("problem.severity") or "").lower()
    level = (result_level or "").lower()
    if problem == "error" or level == "error":
        return 0.0, "高"
    if problem == "warning" or level == "warning":
        return 0.0, "中"
    return 0.0, "低"


def _sarif_paths(args: list[str]) -> list[Path]:
    """把参数展开成真正的 SARIF 文件列表：analyze 产出的可能是目录。"""
    paths: list[Path] = []
    for arg in args:
        candidate = Path(arg)
        if candidate.is_dir():
            paths.extend(sorted(candidate.rglob("*.sarif")))
        else:
            paths.append(candidate)
    return paths


def _load(path: Path) -> dict:
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except FileNotFoundError:
        return {"__missing__": path.name}
    except (OSError, json.JSONDecodeError) as exc:
        return {"__broken__": f"{path.name}: {exc}"}


def _first_location(results: list[dict], rule_id: str) -> tuple[str, int]:
    for res in results:
        if res.get("ruleId") != rule_id:
            continue
        phys = ((res.get("locations") or [{}])[0]).get("physicalLocation", {})
        uri = (phys.get("artifactLocation") or {}).get("uri", "")
        return uri, int(phys.get("region", {}).get("startLine") or 0)
    return "", 0


def render(args: list[str]) -> tuple[list[str], list[str]]:
    """返回 (workflow 命令行, job summary 行)。纯函数，--selftest 直接断言它。"""
    lines: list[str] = []
    summary: list[str] = []
    paths = _sarif_paths(args)
    if not paths:
        return ["::notice title=CodeQL::没有找到任何 *.sarif（analyze 没产出结果或被提前掐断）"], []
    for path in paths:
        doc = _load(path)
        if "__missing__" in doc:
            lines.append(f"::notice title=CodeQL {_escape_prop(doc['__missing__'])}::没有 SARIF（analyze 没产出结果）")
            continue
        if "__broken__" in doc:
            lines.append(f"::warning title=CodeQL::SARIF 读不了：{_escape_data(doc['__broken__'])}")
            continue
        for run in doc.get("runs", []):
            tool = run.get("tool", {})
            driver = tool.get("driver", {})
            # 规则可能在 driver 里，也可能按查询包分组在 extensions 里 —— 两处都要收。
            rules = {rule.get("id", ""): rule for rule in driver.get("rules", [])}
            for extension in tool.get("extensions", []):
                for rule in extension.get("rules", []):
                    rules.setdefault(rule.get("id", ""), rule)
            results = run.get("results", [])
            counts = Counter(res.get("ruleId", "?") for res in results)
            levels = {res.get("ruleId", "?"): res.get("level", "") for res in reversed(results)}
            files = len(run.get("artifacts", []))
            buckets = Counter(_rule_severity(rules.get(rid), levels.get(rid, ""))[1] for rid in counts)
            # ① 扫描面：0 告警必须能和「0 代码被扫」区分开，否则就是一句不可核的绿。
            lines.append(
                f"::notice title=CodeQL 扫描面（{_escape_prop(driver.get('name') or 'CodeQL')}）::"
                f"分析了 {files} 个文件，{len(results)} 条告警，命中 {len(counts)} 条规则"
            )
            # ② 规则分布 + 分诊档位。
            if counts:
                table = ", ".join(
                    f"{rid}({_rule_severity(rules.get(rid), levels.get(rid, ''))[1]})={n}"
                    for rid, n in counts.most_common()
                )
                lines.append(
                    f"::notice title=CodeQL 规则分布（{_escape_prop(path.stem)}）::"
                    f"{_escape_data(table)}；分诊 高={buckets.get('高', 0)} 中={buckets.get('中', 0)} "
                    f"低={buckets.get('低', 0)}（档位不是判定，真漏洞/误报见 docs/ci.md 的告警分类表）"
                )
            # ③ 抓取诊断：数据库可能不完整时，「0 告警」不能当结论。
            notes = [
                (note.get("message") or {}).get("text", "") or "(无正文)"
                for invocation in run.get("invocations", [])
                for note in invocation.get("toolExecutionNotifications", [])
                if note.get("level") in ("error", "warning")
            ]
            if notes:
                lines.append(
                    f"::warning title=CodeQL 抓取诊断 {len(notes)} 条::"
                    f"数据库可能不完整，此轮「0 告警」不作数。示例：{_escape_data(' | '.join(notes[:2]))}"
                )
            # ④ 明细 + summary。
            summary.append(f"### `{path.name}` — {files} 文件 / {len(results)} 告警")
            if counts:
                summary += ["", "| 规则 | 条数 | 分诊 | 首处 |", "|---|---|---|---|"]
                for rid, n in counts.most_common():
                    uri, line = _first_location(results, rid)
                    bucket = _rule_severity(rules.get(rid), levels.get(rid, ""))[1]
                    summary.append(f"| `{rid}` | {n} | {bucket} | `{uri}:{line}` |")
                summary.append("")
            for res in results[:MAX_DETAIL]:
                rid = res.get("ruleId", "?")
                score, bucket = _rule_severity(rules.get(rid), levels.get(rid, ""))
                # 缺 security-severity 时 score=0.0；若结果自带 level=error，不能因为 score 低就降成 warning。
                result_level = (res.get("level") or "").lower()
                is_error = score >= CRITICAL_SEVERITY or (score == 0.0 and result_level == "error")
                level = "error" if is_error else "warning"
                uri, line = _first_location([res], rid)
                message = (res.get("message") or {}).get("text", "")
                title = f"{rid} [{bucket}]" + (f" sev={score:g}" if score else "")
                lines.append(
                    f"::{level} file={_escape_prop(uri)},line={line},"
                    f"title={_escape_prop(title)}::{_escape_data(message)}"
                )
    return lines, summary


def main(argv: list[str]) -> int:
    _configure_utf8()
    if not argv:
        print(__doc__)
        return 0
    if argv[0] == "--selftest":
        return _selftest()
    lines, summary = render(argv)
    print(LF.join(lines))
    step_summary = os.environ.get("GITHUB_STEP_SUMMARY")
    if step_summary and summary:
        with Path(step_summary).open("a", encoding="utf-8") as handle:
            handle.write(LF.join(summary) + LF)
    return 0


def _selftest() -> int:
    """坏输入必须能变红：每条断言都对应一个会让它失败的输入。

    负对照跑过：把 `_rule_severity` 的 level 回退或 extensions 读取拆掉，对应断言立刻 FAIL。
    """
    cases: list[tuple[str, bool, str]] = []

    def check(name: str, ok: bool, detail: str) -> None:
        cases.append((name, ok, detail))

    def result(rule_id: str, level: str, uri: str, line: int, text: str) -> dict:
        return {
            "ruleId": rule_id,
            "level": level,
            "message": {"text": text},
            "locations": [{"physicalLocation": {"artifactLocation": {"uri": uri}, "region": {"startLine": line}}}],
        }

    def sarif(rules: list[dict], extensions: list[dict], results: list[dict], files: int) -> dict:
        return {
            "runs": [
                {
                    "tool": {"driver": {"name": "CodeQL", "rules": rules}, "extensions": extensions},
                    "artifacts": [{"location": {"uri": f"f{i}.cpp"}} for i in range(files)],
                    "results": results,
                    "invocations": [
                        {"toolExecutionNotifications": [
                            {"level": "error", "message": {"text": "Extraction failed with error package net"}},
                            {"level": "note", "message": {"text": "噪声，不该进注解"}},
                        ]}
                    ],
                }
            ]
        }

    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        extension_rules = [
            {"id": "cpp/command-line-injection", "properties": {"security-severity": "9.8"}},
            {"id": "go/allocation-size-overflow", "properties": {"security-severity": "5.0"}},
            {"id": "py/insecure-temporary-file", "properties": {"problem.severity": "warning"}},
        ]
        results = [
            result("cpp/command-line-injection", "error", "native/a.cpp", 7, "100%" + LF + "user data"),
            result("go/allocation-size-overflow", "warning", "b.go", 9, "可能溢出"),
            result("py/insecure-temporary-file", "warning", "t.py", 3, "临时文件"),
            result("cpp/no-metadata-error", "error", "c.cc", 5, "规则表里没有它，只有 level"),
        ]
        # 规则全在 extensions 里（本仓实测就是这个形态：driver.rules 为空）。
        (root / "one.sarif").write_text(
            json.dumps(sarif([], [{"name": "codeql/security-extended", "rules": extension_rules}], results, 2)),
            encoding="utf-8",
        )
        (root / "dir").mkdir()
        (root / "dir" / "two.sarif").write_text(json.dumps(sarif(extension_rules, [], results, 2)), encoding="utf-8")
        (root / "comma.sarif").write_text(
            json.dumps(sarif([], [], [result("cpp/comma", "error", "dir/a,b.cpp", 1, "x")], 1)),
            encoding="utf-8",
        )
        (root / "broken.sarif").write_text("{ not json", encoding="utf-8")
        (root / "empty.sarif").write_text(json.dumps(sarif([], [], [], 0)), encoding="utf-8")

        text = LF.join(render([str(root / "one.sarif")])[0])
        check("转义 %", "%25" in text, "百分号必须转义，否则工作流命令被截断")
        check("转义换行", "100%25%0Auser data" in text and ("100%" + LF + "user data") not in text,
              "多行正文必须压成一行，否则一条注解会被截成多条命令")
        check("档位 高", "[高] sev=9.8" in text, "9.8 必须落在高")
        check("critical 发 error", "::error file=native/a.cpp" in text, "9.8 的明细要发 error 才醒目")
        check("高危但非 critical 发 warning", "::warning file=b.go" in text, "5.0 的明细不该发 error")
        check("档位 中", "[中] sev=5" in text, "5.0 必须落在中")
        check("extensions 里的规则", "cpp/command-line-injection [高]" in text,
              "规则放在 tool.extensions 时也必须读得到（本仓 SARIF 就是这个形态）")
        check("档位 fallback", "py/insecure-temporary-file [中]" in text,
              "无 security-severity 时必须退到 problem.severity")
        check("level 回退 高", "cpp/no-metadata-error [高]" in text,
              "规则完全没有 metadata 时必须退到 result.level=error")
        check("无 severity 的 error 发 error", "::error file=c.cc" in text,
              "缺 security-severity 时 result.level=error 必须发 error，不能降成 warning")
        comma_text = LF.join(render([str(root / "comma.sarif")])[0])
        check("uri 属性转义", "file=dir/a%2Cb.cpp" in comma_text,
              "路径里的逗号必须转义，否则注解属性被截断")
        check("扫描面", "分析了 2 个文件，4 条告警" in text, "扫描面必须报文件数，否则 0 告警不可核")
        check("抓取诊断", "抓取诊断 1 条" in text, "error 级诊断必须报")
        check("note 不计", "噪声" not in text, "note 级诊断不应出现在注解里")
        dir_text = LF.join(render([str(root / "dir")])[0])
        check("目录形态", "分析了 2 个文件" in dir_text, "analyze 的 output 是目录，必须能展开")
        check("坏 SARIF 不崩", any("SARIF 读不了" in item for item in render([str(root / "broken.sarif")])[0]),
              "坏 JSON 只报警不抛")
        check("缺文件不崩", any("没有 SARIF" in item for item in render([str(root / "nope.sarif")])[0]),
              "缺文件只报 notice")
        empty_text = LF.join(render([str(root / "empty.sarif")])[0])
        check("0 告警与 0 扫描可区分", "分析了 0 个文件，0 条告警" in empty_text, "空库必须同时报出文件数为 0")
        summary_text = LF.join(render([str(root / "one.sarif")])[1])
        check("summary 有表", "| 规则 | 条数 | 分诊 | 首处 |" in summary_text, "无权限的人也要能看到全量表")

    failed = [name for name, ok, _detail in cases if not ok]
    for name, ok, detail in cases:
        print(f"SELFTEST {name} {'OK' if ok else 'FAIL'} ({detail})")
    print(f"SELFTEST {len(cases) - len(failed)}/{len(cases)} {'PASS' if not failed else 'FAIL'}")
    return 0 if not failed else 1


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
