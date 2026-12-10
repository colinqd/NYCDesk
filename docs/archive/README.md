# 文档归档

这里放**已被取代但仍需留档**的文档。归档件不再维护，引用时必须标「历史」。
当前实现以 `native/`、`apps/`、`server/` 的代码与 `docs/README.md` 登记的真值为准。

## 归档件

| 文档 | 归档日期 | 为什么留档 |
|---|---|---|
| [service-ipc-preprint-v0.md](service-ipc-preprint-v0.md) | 2026-12-10 | 服务/凭据 IPC 的 v0 预研稿；E9 评审材料与历史报告仍引用其威胁模型 T-1…T-9。阶段 1 已由 `native/unlock_service` 实现，文中“服务不代为注入”等结论与今天相反 |

旧路径 `docs/service-ipc-preprint.md` 保留为重定向页，避免历史报告里的链接断掉。

## 删除清单（2026-12-10，COL-235）

删前用 `git grep -n -F <文件名>` 确认全仓库零引用（排除文件自身）。三个文件都满足：

| 删除的文件 | 行数 | 零引用证据 | 为什么可以删 |
|---|---:|---|---|
| DOC/NYCDesk-下一步工作建议与计划-2026-11-26.md（已删除） | 228 | `git grep -n -F 'NYCDesk-下一步工作建议与计划-2026-11-26.md'` → 无输出 | 2026-11-26 的一次性计划，已被 `DOC/STATUS.md`、后续 `DOC/plan/` 与 `reports/` 取代；无任何文档/代码引用 |
| DOC/.build_nycdesk/outline.md（已删除） | 46 | `git grep -n -F 'outline.md'` → 无输出 | docx 生成过程的草稿纲目；`DOC/.build_nycdesk/build_doc.py` 不读它 |
| DOC/.build_store/outline.md（已删除） | 63 | 同上 | 同上（商店上架清单的草稿纲目） |

保留未删的两个零引用文件及理由：

- `DOC/plan/optimization-plan-2026-12-03.md`：虽然当前没有文件反向引用它，但它是三份只读审查
  （`review-*.md`）的汇总计划，部分批次仍未完成；删掉会丢待办上下文。**留档待办，不冒充当前状态**。
- 根目录 `dup_runall_now.out`、`go_test_*.log`：`reports/NYCD-184.md` 直接引用为证据，按
  「不删被断言引用的证据」保留。

不得删除 `reports/` 里被报告引用的证据文件；清理前先 `git grep` 该文件名。
