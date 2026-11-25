# 桌面主控端输入闭环证据（G4A 补绿）

- 日期：2026-11-25
- 结论：桌面主控端从 Dart 层到被控端的输入链路真实打通；host 日志 `input_rx` 由 0 增长到 8 条。
- **如实声明：本轮输入触发方式是 Dart harness 直接调用 FFI `sendInput`，不是桌面 UI 的真实鼠标/键盘点击。**

## 触发方式（关键，避免误读）

证据中的输入由一段临时 Dart harness 产生，它加载发布版 `nycdesk_ffi.dll`（v1.3，abi=0x10003），
调用 `connect_persistent` 建立与真实 host 的常驻会话，然后连续调用 `NycdeskFfi.sendInput`：

```dart
final ffi = NycdeskFfi(DynamicLibrary.open(dllPath));
final inst = ffi.create();
ffi.connectPersistent(inst, host: '127.0.0.1', port: 47802,
                      code: '310002', timeoutMs: 15000);
// 6 × MouseMove：xNorm=1000..6000, yNorm=5000
// 2 × Key：scanCode=0x1E(A), down=true / false
ffi.sendInput(inst, kind: 0, xNorm: 1000, yNorm: 5000, /* ... */); // 每次均返回 0
```

harness 只调用与 UI 输入板**完全相同**的 `DesktopNative.sendInput` → FFI 入口；没有伪造 wire 消息、
没有直接写 socket、不是 CLI `--input-selftest` 回放。harness 源码是临时验证脚本（未纳入仓库），
关键调用如上，可在 `apps/desktop_ui` 下用 `dart --packages=.dart_tool/package_config.json run <harness>` 复现。

## 两段覆盖（合并证明闭环）

| 环节 | 覆盖方式 | 证据 |
|---|---|---|
| UI 手势（点击/拖动/按键/滚轮）→ `DesktopInputEvent` → `DesktopNative.sendInput` | 4 个 Flutter widget 测试 | `apps/desktop_ui/test/session_input_pad_test.dart`（Flutter 29/29 全绿的一部分） |
| `sendInput` → native 线程安全队列 → 会话线程泵出 → 裸 JSON `session.input` → host 接收/应用 | 真实进程 E2E | 本目录 `client-e2e.out`（客户端 stdout，8 次 sendInput 均 rc=0）+ `host2/3/4/5.log`（input_rx 8 条） |

两段使用同一 FFI 函数与同一 wire 格式，合并后可证明「用户在会话页输入板操作 → host `input_rx` 增长」
的闭环；**但没有任何一段单独证明「真实 GUI 鼠标点击」**（见下方限制）。

## 实测数据（host5.log，UTC 时间窗自 2026-11-25T11:04:14Z）

- 客户端：`abi=0x10003 version=1.3.0`、`connectPersistent rc=0`、`srp_ok`、`sessionRunning=1`；
  8 次 `sendInput` 全部 `rc=0`（见 `client-e2e.out`）。
- 服务端：`input_rx` 8 条，`seq` 严格 0..7 单调：
  - seq 0..5：`MouseMove`，`x_norm` 依次 1000/2000/3000/4000/5000/6000，`y_norm=5000`（0..10000 归一口径）；
  - seq 6..7：`Key`，`scan_code=30`（Set-1 make code，A 键，与 CLI selftest 一致），`down=true/false` 成对。
- `input_stats applied=9 dropped_stale=0 merged_moves=0 rejected=0 release_all=1`
  （applied 含 8 条输入 + 1 次会话结束 ReleaseAll）。
- 与 CLI `--input-selftest`（9×MouseMove 九宫格 + 3 组按键）模式不同，排除 selftest 冒充。

## 文件索引

| 文件 | 内容 |
|---|---|
| `client-e2e.out` | 最终 E2E 客户端 stdout：8 次 sendInput 均 rc=0 |
| `host5.log` / `host5.err` | 最终 E2E 服务端日志：8 条 input_rx + input_stats |
| `host2.log` / `host3.log` / `host4.log` | 同方式的三次前置 E2E（队列丢弃策略加固前后各一轮，结果一致） |
| `app.log` / `host.log` | 18:57 桌面 app 经 `NYCDESK_AUTOCONNECT` 真实连接 host 的会话（`srp_ok` + `video_rx` 453 帧），0 输入——证明桌面 app 会话页可达，但该轮未操作输入板 |

## 限制与纪律（如实）

1. 未做「真实 GUI 鼠标点击桌面 app 输入板」：computer-use 默认在隔离桌面（child_session），
   无法操作主桌面运行的 Flutter 进程；历史实测也记录过合成点击对 Flutter 无效。
   因此不伪造 UI 点击截图/日志，也不声称「UI 真点击已验证」——这是本项目一贯纪律。
2. 如需 UI 真点击验收，可在可交互桌面会话中人工操作：启动 host（参数见下），
   启动桌面 app（`NYCDESK_AUTOCONNECT=127.0.0.1:47802:310002`），在会话页「远程输入」区
   点击/拖动并点方向键，观察 host stdout 的 `input_rx` 增长。
3. 全程未执行 git commit/push；未改 Android / server / host 业务逻辑。

## 复现命令

```bash
# host
./build/win_media/nycdesk_host.exe --listen 127.0.0.1:47802 --require-code 310002 \
  --echo-input --video --stimulus-bmp reports/evidence/gcad0-local/wgc-window-stimulus.bmp
# 客户端：apps/desktop_ui 下 dart --packages=.dart_tool/package_config.json run <harness>
```

## 队列丢弃策略的最终修正（verifier 残余反例）

verifier 用真实头文件跑探针复现：cap=2 时 `downA` 已被会话线程泵出、`upA` 仍滞留队列，
再 Push 触发丢弃时旧策略把 `upA` 当「孤立 up」删掉 → host 卡键。已改为**永不丢弃 toggle up**
的三段策略（`InputInjector::DropOldestSafe`）：

1. 段1：从队首丢一条非 toggle（MouseMove / MouseWheel / ReleaseAll），无副作用；
2. 段2：丢任意一条 toggle down（丢 down 永远安全，其 up 只会被 host 忽略）；
3. 段3（兜底，理论上不可达）：队列只剩 up 时 pop_front 最旧 up，并置 `release_all_pending_`；
   `TakeReleaseAllIfPending` 由会话线程补发一条 `ReleaseAll`，让 host 从卡键状态彻底复位。
   该接口在锁内**同时要求队列为空**才分配 seq：pump 的 `drained` 只是快速路径，避免
   「判定已排空」与「取 ReleaseAll」之间 UI 线程 Push 的事件拿到更小 seq 却被后发，
   被 host 的 seq 窗口判为 stale（verifier 第二轮抓到的 seq 倒序残余）。发送遇通道 Busy 时
   `MarkReleaseAllPending` 放回请求，下一拍重试。

本轮验证（2026-11-25 二次收口）：

- `ctest` **33/33** 全绿；`input_injector` 套件 **12 个用例**全绿，含 verifier 反例的回归用例
  `input_injector_keeps_up_when_down_already_sent`、段3 用例 `input_injector_all_up_triggers_release_all`、
  seq 倒序回归 `input_injector_release_all_waits_for_empty_queue`；
- `build_win_media.sh` 零告警（/W4 /WX）；
- CLI 回归：`tools/test/smoke-transport.sh` 200/150 条均 PASS（未挂 injector 的 CLI 路径行为不变）；
- 门禁 5/5：dup / boundary / contract / secret / metrics 全 PASS；
- 上述 E2E 实测数据产生于本次修正之前，但正常路径队列远未达容量，泵出逻辑与 wire 格式未变，结论不受影响。

