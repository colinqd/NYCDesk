# reports — 阶段门禁与指标报告

每份报告必须**如实记录实际执行的命令、退出码与关键数字**，禁止写「预计通过」「应该没问题」。

| 报告 | 生成方式 | 内容 |
|---|---|---|
| `stage-a-gates.md` | 人工整理 + 粘贴真实输出 | A1–A5 四道门禁结果表、5 个违规夹具的命中日志、生成物 sha256、`go vet`/`g++` 语法检查输出、自验退出码 |
| `stage-a-metrics.md` | **已归档**：`python tools/ci/metrics.py --report reports/stage-a-metrics.md` | Stage A 指标快照（复用率 100% 是平台层 LOC=0 的退化值，仅作历史对照） |
| `stage-b-native.md` | 人工整理 + 粘贴真实输出 | B1–B4：`cmake`/`ctest` 输出、86 个用例、WERROR 0 告警证据、平台 API 隔离 grep |
| `stage-b-signaling.md` | 人工整理 + 粘贴真实输出 | B5–B6：`go test -race -cover`（81.0/90.4/83.2%）、交叉编译 ELF 头、smoke 日志、SIGTERM 平台差异 |
| `stage-b-metrics.md` | **由 `python tools/ci/metrics.py` 生成**（幂等、无时间戳） | 复用率（`n/a`：平台层为空）、重复率 1.88%、各目录 LOC、降重记录 |
| `evidence/` | 命令原始输出（`tee` 落盘） | `stage-b-native-build.log`、`stage-b-signaling.log`、`stage-b-smoke.log`、`stage-b-loc.log` |
| `stage-c-BLOCKED.md` | Stage C | 必须写明「未执行硬件验证」 |

约定：

- 报告里的数字必须可由仓库内命令复现；不可复现的（硬件、肉眼观感）单独标注 `BLOCKED` 与解锁条件。
- `stage-b-metrics.md` 由脚本覆盖写入（`rules.toml [metrics].report_path`），手工改动会在下次 `runall.py` 被覆盖；
  `stage-a-metrics.md` 已改为归档快照，需要重出时显式带 `--report`。
