# 模板 · Stage C1 / G-CAD-0 可见性验证报告

> **使用方式**：复制为 `reports/stage-c-gcad0-<机器名>-<日期>.md` 后**逐格填写**。
> 任何一格没有真实证据就写 `BLOCKED` + 原因，**不允许**写「预计可见」「应该没问题」。
> 本模板自身不含任何实测数据（当前状态：C1 未执行，见 `reports/stage-c-BLOCKED.md`）。

## 0. 一页结论

| 项 | 内容 |
|---|---|
| 机器 / 日期 / 执行人 | `<hostname>` / `<YYYY-MM-DD>` / `<name>` |
| OS build / 会话 | `<26200.xxxx>` / `Console, SessionId=<1>` |
| GPU / 驱动 | `<型号>` / `<驱动版本 日期>` |
| 显示器 / 缩放 | `<4K @150% 单屏>` 或 `<1080p + 4K 混合>` |
| **G0 结论** | ☐ 通过（≥2 条路径可用） ☐ 不通过 ☐ 数据不足 |
| 三条路径可用性 | WGC 显示器 ☐可用 ☐不可用 / DXGI ☐ / WGC 窗口 ☐ |
| 致命问题（若有） | `<一句话>` |

## 1. 环境（把 `collect_env.ps1` 的 JSON 关键字段填进来）

```powershell
powershell -ExecutionPolicy Bypass -File tools/hil/collect_env.ps1 -OutFile env-<host>.json
```

| 字段 | 值 | 来源 JSON 路径 |
|---|---|---|
| `os.build` / `display_version` | | `os.build` |
| `gpu[].name` / `driver_version` | | `gpu` |
| `monitors[].model` / `year` | | `monitors` |
| `session.sessionname` / `process_session_id` | | `session` |
| `display_scale.per_monitor[].scale_percent` | | `display_scale` |
| `hdr.enable_hdr_for_playback` | | `hdr` |
| `solidworks_main[].version` | | `solidworks_main` |
| `verdict.ready_for_gcad0` | | `verdict` |

## 2. 会话检查（Session 0 / RDP 排除，**必填**）

| 检查 | 命令 | 输出 | 通过？ |
|---|---|---|---|
| 会话名 | `echo $env:SESSIONNAME` | `<Console>` | ☐ |
| 会话表 | `query user` | `<dhl console 1 运行中>` | ☐ |
| 进程会话 ID | `Get-Process -Id <pid> \| Select SessionId` | `<1>` | ☐ |
| 是否服务启动 | 任务管理器「会话 ID」列 | `<1>` | ☐ |

> 四条任一不通过：本轮数据作废。

## 3. 探针编译与三路径单次结果

```powershell
cl /std:c++17 /EHsc /O2 tests/hil/gcad0/probe_skeleton.cpp /link windowsapp.lib d3d11.lib dxgi.lib
probe.exe out\
```

| 路径 | ok | 尺寸 | stride | 非黑像素比 | detail（含 HRESULT） |
|---|---|---|---|---|---|
| `wgc_display` | ☐ | | | | |
| `dxgi_duplication` | ☐ | | | | |
| `wgc_window` | ☐ | | | | |

## 4. 应用矩阵结论（明细表在 `tests/hil/gcad0/capture_matrix.md`）

| 路径 | 可见 /12 | SW 核心场景全可见 | 回退生效 | 结论 |
|---|---|---|---|---|
| WGC 显示器 | | ☐ | ☐ | |
| DXGI | | ☐ | ☐ | |
| WGC 窗口 | | ☐ | ☐ | |

**判定依据**：≥2 条路径「可用」（可见 ≥9/12 且 SW 核心场景全可见）。

## 5. SSIM / 非黑比（抽查 5 组，完整数据附 CSV）

```bash
python tests/hil/gcad0/ssim_compare.py --ref ref_A1.bmp --shot shot_A1.bmp
```

| 场景 | 路径 | 非黑比(本机/远程) | SSIM 均值 | SSIM 最小 | 判定 |
|---|---|---|---|---|---|
| SolidWorks 视口 | | / | | | |
| SolidWorks 工程图 | | / | | | |
| SolidWorks RealView | | / | | | |
| 微信图片 | | / | | | |
| 视频全屏 | | / | | | |

## 6. 回退阶梯验证（黑帧 → 换级 → 会话不断）

| 触发方式 | 触发的 level | 切换耗时 | 结果级 | 会话是否断 | 日志证据 |
|---|---|---|---|---|---|
| 遮挡/最小化 / 人为制造黑帧 | | | | | `ladder_switch` 行号或时间戳 |

## 7. 证据清单（链接/文件名）

- [ ] `env-<host>.json`
- [ ] `probe_*.bmp` 三张（+ 探针 stdout）
- [ ] `ref_*.bmp` / `shot_*.bmp` 成对文件（每场景 ≥3 组）
- [ ] `run<场景>.ndjson`（`ladder_level` / `ladder_switch`）
- [ ] 会话检查的截图/文本

## 8. 未通过项与根因

| 场景 | 现象 | 根因（驱动/全屏/DRM/交叉适配器…） | 下一步 |
|---|---|---|---|
| | | | |

## 9. 签收

| 角色 | 姓名 | 结论 | 日期 |
|---|---|---|---|
| 执行（工程师） | | | |
| 产品 PO | | G0 ☐放行 ☐不放行 | |
| 安全评审（如需） | | | |
