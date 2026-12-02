# W5 任务清单（可勾选）

## W5.1 方向矩阵 e2e

- [x] 新建 `tools/test/matrix/run_matrix.ps1`（方向驱动 + 五段串行）
- [x] 实跑 `W↔W`：连接（peer --both）→ 画面（smoke-video-e2e）→ 输入（smoke-input-e2e，**该脚本已于 2026-12-01 删除**；当时的退出码证据仍留在 `reports/evidence/w5-1/20261125/`）→ 断线重连（host 杀进程重启 + client 自动重连）→ 正常结束（各段 exit 0）
- 输入通道**现在的**判据（矩阵不再声明覆盖输入）：native 假后端单测 `tests/native/input_pipeline_test.cpp`，以及 `--input-script` + `host --echo-input --echo-only` 的手动回放；规则见 `docs/test-injection-gate.md`
- [x] 证据落 `reports/evidence/w5-1/20261125/`（matrix.json + 原始输出）
- [x] `reports/g4-w-w.md`（五段式）
- [x] `reports/g4-w-l.md` / `g4-l-w.md` / `g4-w-a.md` / `g4-a-w.md` / `g4-l-a.md`（DEFERRED + 解锁条件）

## W5.2 长稳

- [x] 新建 `tools/test/longrun_matrix.ps1`（固定阈值：1800s / ≥32400 帧 / 末 5 段 fps ≥18 / RSS <5% / 无未释放按键 / 无重连暴增）
- [x] 实跑 `W↔W` 30 分钟并留证（判 FAIL：host RSS 漂移 5.64% > 5%，其余 8 项 PASS）
- [x] `reports/g4-longrun-w-w.md`；其余方向 DEFERRED 合并说明（`reports/g4-longrun-deferred.md`）

## W5.3 打包与发布

- [x] `packaging/windows/build-portable.ps1`（portable zip + SHA256）并实跑
- [x] `packaging/windows/msix/*`（AppxManifest + 构建脚本；无 makeappx 时 DEFERRED）
- [x] `packaging/linux/*`（AppImage/tar 脚本；无 Linux 产物时 DEFERRED）
- [x] `packaging/android/*`（签名 APK 脚本；无 keystore/设备时 BLOCKED-EXTERNAL）—— debug 已实跑，release 签名 DEFERRED
- [x] `packaging/sbom/gen_cyclonedx.py` → CycloneDX JSON 并实跑
- [x] `docs/release.md` + `.github/workflows/release.yml`
- [x] 安装/卸载/升级/回滚四项证据（portable 全 PASS；MSIX 安装证据 DEFERRED）

## 收尾

- [x] `python tools/ci/runall.py` 5/5 PASS（2026-11-25 13:26 复跑）
- [x] 更新 `DOC/STATUS.md`、`coord/status.md`（见 `coord/status.md` §51）
- [x] 汇总并询问用户是否提交推送（本轮已汇总；提交/推送待用户批准，未执行 git 写操作）
