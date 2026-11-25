# NYCDesk W5 矩阵验收 —— 实施规格（Spec）

- 状态：执行中（用户已批准「建 spec + tasks 后直接开工」）
- 制定日期：2026-11-25
- 依据：`DOC/plan/agent-task-cards.md` 波次 3（W5.1 / W5.2 / W5.3）
- 基线：`HEAD=b04c36f`，工作区干净（仅 `.workbuddy/memory/` 未跟踪）

---

## 1. 目标

把「三平台互控」从「各平台零件可用」推进到「矩阵可验收」：

1. **W5.1**：交付方向驱动的矩阵 e2e 脚本，跑通本机可执行的 `W↔W` 方向（连接 → 画面 → 输入 → 断线重连 → 正常结束，退出码 0），其余方向按环境如实 `DEFERRED` + 解锁条件。
2. **W5.2**：交付 `tools/test/longrun_matrix.ps1`，按任务卡固定阈值（1800s、≥32400 帧、末 5 段 fps ≥18、RSS 漂移 <5%、无未释放按键、无重连暴增）跑 `W↔W` 长稳；其余对 `DEFERRED`。
3. **W5.3**：交付 `packaging/**` 打包脚本与 `docs/release.md`、`.github/workflows/release.yml`；本机可验证的产物（Windows portable zip + CycloneDX SBOM）实跑留证，缺工具链/设备的产物如实标注。

## 2. 硬约束

1. 不执行任何 git 写操作（提交/推送需用户单独批准）。
2. 不改 `protocol/**`、不改生成物、不改 `tools/ci/rules.toml` 阈值。
3. 不把 `BLOCKED`/`DEFERRED`/`SKIP` 写成通过；证据 README 五段式。
4. 只写任务卡允许的路径：W5.1 → `tools/test/matrix/**` + `reports/g4-*.md`；W5.2 → `tools/test/longrun_matrix.ps1` + `reports/g4-longrun-*.md`；W5.3 → `packaging/**`（新建）、`.github/workflows/release.yml`、`docs/release.md`。证据目录沿用仓库惯例 `reports/evidence/w5-*/20261125/`（W5.3 证据放 `packaging/evidence/20261125/`）。
5. 端口隔离：矩阵脚本默认 `3210`（落到其他 agent 的 3200–3299 段，避开 workbuddy/trae 段）。

## 3. 环境事实（不重复探测）

| 项 | 值 |
|---|---|
| 可用平台 | 仅 Windows 本机（MSVC + Git Bash） |
| 其他平台 | 无 X server、无 adb 设备、无 Android 真机 |
| 已构建产物 | `build/win_media/{nycdesk_host,nycdesk_client,nycdesk_peer,mf_encode_probe,...}.exe` |
| 长稳基线 | `tools/test/longrun-video.ps1`（30 分钟门历史 PASS，阈值 frames≥90%、fps_p05≥20） |
| 打包工具 | Windows SDK 的 `makeappx` 视安装情况；WSL `Ubuntu-22.04` 可用 |

## 4. 方向矩阵与判定

| 方向 | 本机可执行性 | 处理 |
|---|---|---|
| W↔W | 可执行 | 实跑五段（连接/画面/输入/断线重连/正常结束），产 `g4-w-w.md` |
| W→L / L→W | 无 Linux 端二进制（W3 仅基础层） | `DEFERRED`，解锁条件：W3.2–W3.5 落地 + Linux 图形会话 |
| W→A / A→W | 无 adb 设备、无 Android 被控端（W4.3 阻塞 D-052） | `DEFERRED`，解锁条件：W4.2/W4.3 落地 + 真机 |
| L↔A | 两端口均缺 | `DEFERRED`，同上级联条件 |

`DEFERRED` 方向仍产出报告文件，内含「已具备的零件 + 缺什么 + 解锁后怎么跑」，不计 PASS。

## 5. 交付物

- `DOC/spec/w5-acceptance/spec.md`、`tasks.md`（本文件与任务清单）
- `tools/test/matrix/run_matrix.ps1`（方向驱动，五段串行，退出码 0/1/3）
- `tools/test/longrun_matrix.ps1`（W↔W 30 分钟，按 W5.2 阈值判定）
- `reports/g4-w-w.md`、`reports/g4-w-l.md`、`reports/g4-l-w.md`、`reports/g4-w-a.md`、`reports/g4-a-w.md`、`reports/g4-l-a.md`
- `reports/g4-longrun-w-w.md`（其余长稳报告按 DEFERRED 合并）
- `packaging/**`：Windows portable zip 脚本、MSIX 清单/构建脚本、Linux AppImage/tar 脚本、Android 签名 APK 脚本、CycloneDX SBOM 生成器
- `docs/release.md`、`.github/workflows/release.yml`
- 证据：`reports/evidence/w5-1/20261125/`、`reports/evidence/w5-2/20261125/`、`packaging/evidence/20261125/`

## 6. 验收命令

```powershell
# W5.1（本机 W↔W）
powershell -NoProfile -ExecutionPolicy Bypass -File tools/test/matrix/run_matrix.ps1 -Direction w-w

# W5.2（30 分钟长稳，固定阈值）
powershell -NoProfile -ExecutionPolicy Bypass -File tools/test/longrun_matrix.ps1 -Direction w-w -Minutes 30

# W5.3（可本机验证的部分）
powershell -NoProfile -ExecutionPolicy Bypass -File packaging/windows/build-portable.ps1
python packaging/sbom/gen_cyclonedx.py --out packaging/dist/sbom/nycdesk.cdx.json

# 门禁
python tools/ci/runall.py
```

## 7. 退出码约定

- `0` = PASS；`1` = FAIL；`2` = 环境/前置失败；`3` = `DEFERRED`（!= PASS，脚本与报告必须同时写明原因）。
