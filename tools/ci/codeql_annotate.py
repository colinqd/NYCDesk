#!/usr/bin/env python3
"""把 CodeQL 的 SARIF 变成 check-run 注解与 job summary（COL-270）。

**为什么需要这一层**：Code scanning 的告警列表要 `security-events: read`，本项目的凭据只有
Actions: Read + Checks: Read；job 日志要 admin。**但 check-run 注解在公共仓库匿名可读** ——
与 `ci_step.py --annotate` 是同一条思路：发现的原因必须能被没有权限的人看见，
否则「首跑告警分类」这件事只有拿到新权限的人才能做，而没人会一直有那个权限。

**它不是门禁**：永远 exit 0，告警不改 CI 结论（CodeQL 不进合并判据，COL-270）。

输出分四类，顺序即是读法：
  ① `SURFACE`：分析到的文件数 / 告警数 / 规则数 —— 用来区分「0 告警」与「0 代码被扫」。
     后者是本仓最怕的假绿（`runall` 的 dup 门禁也栽在同类陷阱上）。
  ② `RULES`：每条规则的告警条数，一眼看出是「某条查询满地漂」还是「几处真问题」。
  ③ `EXTRACT`：抓取阶段的诊断（Go 的 `package X; expected package Y` 这类），
     有它就说明数据库可能不完整，此时的「0 告警」不可信。
  ④ 明细：最多 9 条 `file:line` 注解（GitHub 每 step 有注解条数上限），全量进 job summary。

用法：python tools/ci/codeql_annotate.py results-go.sarif [results-*.sarif ...]
"""

from __future__ import annotations

import json
import os
import sys
from collections import Counter
from pathlib import Path

# GitHub 每个 step 的注解上限是 10 条，留一条给 SURFACE/RULES 之外的补充，明细只发 9 条。
MAX_DETAIL = 9
# 严重度 >= 7.0（SARIF security-severity 的常用分档）发 ::error，其余发 ::warning。
ERROR_SEVERITY = 7.0


def _configure_utf8() -> None:
    """Windows 控制台默认 GBK：不钉住就会把这里的中文注解打成乱码（CI 里无影响，本机复现时才需要）。"""
    for stream in (sys.stdout, sys.stderr):
        reconfigure = getattr(stream, "reconfigure", None)
        if reconfigure is not None:
            reconfigure(encoding="utf-8", errors="replace")


def _escape_data(text: str) -> str:
    """注解正文的转义：% 与换行会把工作流命令解析搞坏。"""
    return text.replace("%", "%25").replace("\r", "%0D").replace("\n", "%0A")


def _escape_prop(text: str) -> str:
    """注解属性的转义：逗号与冒号是 `key=value,key=value` 的分隔符。"""
    return _escape_data(text).replace(":", "%3A").replace(",", "%2C")


def _severity(rule: dict) -> float:
    props = rule.get("properties") or {}
    try:
        return float(props.get("security-severity") or 0.0)
    except (TypeError, ValueError):
        return 0.0


def load(sarif_path: Path) -> dict:
    try:
        return json.loads(sarif_path.read_text(encoding="utf-8"))
    except FileNotFoundError:
        print(f"::notice title=CodeQL {sarif_path.name}::没有 SARIF（analyze 没产出结果）")
        return {}
    except (OSError, json.JSONDecodeError) as exc:
        print(f"::warning title=CodeQL {sarif_path.name}::SARIF 读不了：{_escape_data(str(exc))}")
        return {}


def main(argv: list[str]) -> int:
    _configure_utf8()
    if not argv:
        print(__doc__)
        return 0
    summary_lines: list[str] = []
    # analyze 的 `output:` 落地的是**目录**（v4 实测：results-go.sarif/ 里面才是真 SARIF），
    # 直接把路径当文件读会 [Errno 21]，所以两种形态都接受。
    paths: list[Path] = []
    for arg in argv:
        candidate = Path(arg)
        if candidate.is_dir():
            paths.extend(sorted(candidate.rglob("*.sarif")))
        else:
            paths.append(candidate)
    if not paths:
        print("::notice title=CodeQL::没有找到任何 *.sarif（analyze 没产出结果或被提前掐断）")
    for path in paths:
        doc = load(path)
        for run in doc.get("runs", []):
            driver = run.get("tool", {}).get("driver", {})
            rules = {rule.get("id", ""): rule for rule in driver.get("rules", [])}
            artifacts = run.get("artifacts", [])
            results = run.get("results", [])
            counts = Counter(res.get("ruleId", "?") for res in results)
            files = len(artifacts)
            print(
                f"::notice title=CodeQL 扫描面（{driver.get('name', 'CodeQL')}）::"
                f"分析了 {files} 个文件，{len(results)} 条告警，命中 {len(counts)} 条规则，"
                f"{len(rules)} 条规则可查"
            )
            if counts:
                table = ", ".join(f"{rule}={n}" for rule, n in counts.most_common())
                print(f"::notice title=CodeQL 规则分布（{path.stem}）::{_escape_data(table)}")
            # 抓取诊断：数据库可能不完整时，「0 告警」不能当结论。
            notes = []
            for invocation in run.get("invocations", []):
                for note in invocation.get("toolExecutionNotifications", []):
                    level = note.get("level", "note")
                    if level in ("error", "warning"):
                        text = (note.get("message") or {}).get("text", "") or "(无正文)"
                        notes.append((text, level))
            if notes:
                sample = " | ".join(text for text, _level in notes[:3])
                print(
                    f"::warning title=CodeQL 抓取诊断 {len(notes)} 条::"
                    f"数据库可能不完整，此轮「0 告警」不作数。示例：{_escape_data(sample)}"
                )
            summary_lines.append(f"### `{path.name}` — {files} 文件 / {len(results)} 告警")
            if counts:
                summary_lines.append("")
                summary_lines.append("| 规则 | 条数 | security-severity | 首处 |")
                summary_lines.append("|---|---|---|---|")
                for rule_id, n in counts.most_common():
                    sev = _severity(rules.get(rule_id, {}))
                    first = ""
                    for res in results:
                        if res.get("ruleId") != rule_id:
                            continue
                        locs = res.get("locations") or [{}]
                        phys = locs[0].get("physicalLocation", {})
                        uri = (phys.get("artifactLocation") or {}).get("uri", "")
                        first = f"{uri}:{phys.get('region', {}).get('startLine', '')}"
                        break
                    summary_lines.append(f"| `{rule_id}` | {n} | {sev or '-'} | `{first}` |")
                summary_lines.append("")
            for res in results[:MAX_DETAIL]:
                rule_id = res.get("ruleId", "?")
                sev = _severity(rules.get(rule_id, {}))
                level = "error" if sev >= ERROR_SEVERITY else "warning"
                locs = res.get("locations") or [{}]
                phys = locs[0].get("physicalLocation", {})
                uri = (phys.get("artifactLocation") or {}).get("uri", "")
                line = phys.get("region", {}).get("startLine", 1)
                message = (res.get("message") or {}).get("text", "")
                title = f"{rule_id} (sev {sev:g})" if sev else rule_id
                print(
                    f"::{level} file={uri},line={line},"
                    f"title={_escape_prop(title)}::{_escape_data(message)}"
                )
    step_summary = os.environ.get("GITHUB_STEP_SUMMARY")
    if step_summary and summary_lines:
        with Path(step_summary).open("a", encoding="utf-8") as handle:
            handle.write("\n".join(summary_lines) + "\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
