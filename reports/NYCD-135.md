# NYCD-135：dup 门禁回绿（抽 `tests/support` 两块公共段）

- 分支：`fix/dedup-support-backends`（基于 `main` 7b96aa4a）
- 改动范围：**只动 `tests/`**（4 个改，2 个新增），产品代码 0 行
- 结论：`dup_status=pass`，`headroom −76 → +561`（黄线 200 以上），两条 ctest 全绿、`nycdesk_tests` 648 用例 0 失败、门禁 10/10 + 自测 44/44

## 1. dup 前后（同一 worktree，改前树干净）

| | dup / total | 比例 | cap | headroom | input_digest |
|---|---|---|---|---|---|
| 改前（7b96aa4a 干净树） | 15803 / 1048483 | 1.51% | 15727 | **−76** | `9d3e7565bc8b` |
| 改后（本分支工作树） | **15165 / 1048400** | **1.45%** | 15726 | **+561** | `d34b4127f490` |

命令与输出：

```
# 改前
python tools/ci/dupcheck.py
FAIL dup 15803/1048483 (1.51%) cap=15727(1.50%) headroom=-76 ... input 9d3e7565bc8b
  tests/support/stalling_capture_backend.hpp:70 <-> tests/support/uniform_capture_backend.hpp:57 (154 tokens)
  tests/native/host_black_frame_test.cpp:75 <-> tests/native/host_tick_span_test.cpp:76 (110 tokens)
  ...

# 改后
python tools/ci/dupcheck.py
PASS dup 15165/1048400 (1.45%) cap=15726(1.50%) headroom=561 ... input d34b4127f490
  native/linux_media/socket_linux.cpp:87 <-> native/win_media/socket_win.cpp:75 (84 tokens)   ← 现在最大的块
  ...
```

两处 digest 不同是**因为树变了**（`d34b4127f490` 就是本次改动的输入），所以这两个数是「改前树 / 改后树」各一次测量，不是同一棵树量两遍；按 CREW「跨线程比 dup 必须连 digest 报」的口径写在这里。

净效果：dup **−638 token**（154×2 的头号块 + 110×2 的第二块，再把 93×2 的尾部残块一并消掉），cap 因分母同步缩小只降了 1，headroom 从 −76 回到 **+561**。

改后报告出的 10 块里只剩 1 块涉及 `tests/`：`native/client/main.cpp:30 ↔ tests/native/viewport_ack_truth_test.cpp:9`（67 token）——改前它排第 10，被上面两块挤在后面，现在顶上来；它与本次改动无关（客户端 CLI 参数表 ↔ 用例里的期望值）。现在最大的块是平台层 `socket_linux.cpp` ↔ `socket_win.cpp`（84×2）、`host_instance_linux/win`（73×2）这类"两个平台各一份实现"的合法重复。**本次动的这四个文件已不出现在任何重复块里。**

## 2. 根因（为什么会这样，为什么门禁这么晚才响）

NYCD-134 给 `host_tick_span` 造新用例时，把 `host_black_frame` 里的搭台段又贴了一遍 —— 134 已经抽了 `tests/support/host_log_line.hpp`（读日志的三个函数），但**只抽了"读"，没抽"起"**：`StdoutCapture → InProcessHost::Start → Handshake → PumpUntil → Stop → Read` 这一整套。两个假采集后端更早（NYCD-133 / 134 各自写的），`FrameBuffer` 的装配 8 行与三个 override 从一开始就是两份。

而 cap 是**比例制**（1.5% × 总 token），新测试同时抬高分母，所以"每批新用例复制一份 setup"在一两批内是隐性的 —— 这正是 2026-12-01 定的那条规则（新测试先找 `tests/support`）想挡的形状，只是当时没人回头清这两块存量，直到 headroom 被吃到 −76。

## 3. 搬了什么（file:line）

### 3.1 采集后端的「帧形状」→ `tests/support/frame_buffer_shape.hpp`（新）

| 搬的东西 | 原位置（改前） | 新位置 |
|---|---|---|
| `*out = FrameBuffer{}` + data/capacity/size/width/height/stride/format 赋值 | `stalling_capture_backend.hpp:70-77`、`uniform_capture_backend.hpp:57-64` | `frame_buffer_shape.hpp:31` `inline AttachBuffer(...)` |
| `Release` / `EnumerateDisplays` / `Shutdown` 三个 override（逐字相同） | `stalling:81-88`、`uniform:68-76` | `frame_buffer_shape.hpp:45` `BufferBackedCaptureBackend`（`media::CaptureBackend` 的子类），`buffer_` 成员一起搬进基类 `protected` |
| 调用点 | —— | `stalling:71`、`uniform:58` 各一行 `AttachBuffer(...)`；两个类改继承 `BufferBackedCaptureBackend`（`stalling:33`、`uniform:30`） |

为什么 override 走基类而赋值走自由函数：先把只做赋值的那段抽成 `AttachBuffer` 后，剩下 93 token 的 `AttachBuffer(...); return Ok; } Release{...} EnumerateDisplays{...} Shutdown{...}` **仍然逐字相同**——自由函数化之后调用点照样重复，dup 门禁数的正是这个（实测：只抽 `AttachBuffer` 时 headroom 是 +376，把那三个 override 也搬走才是 +561）。

### 3.2 真宿主会话的搭台 → `tests/support/host_session_harness.hpp`（新）

| 搬的东西 | 原位置（改前） | 新位置 |
|---|---|---|
| `Run` 结构（started / handshook / log） | `host_black_frame_test.cpp:47-52`、`host_tick_span_test.cpp:46-50` | `host_session_harness.hpp:32` `struct HostSession` |
| `StdoutCapture(TempLogPath(tag))` → `InProcessHost::Start` → `Handshake` → `PumpUntil(..., run_ms+600, ...)` → `Stop` → `capture.Read()` | `black:74-87`、`tick:75-87` | `host_session_harness.hpp:44` `RunHostSession(config, log_tag, &out, grace_ms=600)` |
| 调用点 | —— | `black:69`（`Run` 派生自 `HostSession`，只多挂一个 `acquires`，见 `black:47`）、`tick:68`；`tick` 的 `RunHostWith` 返回类型改成 `HostSession` |

装配（`HostConfig` 的各个字段、`SetEncoderPacketMode`、`DefaultLadder`）**留在各用例**：它们才是两个用例真正不同的地方（`static_skip` true/false、阶梯、forced、fps）。抽完之后这两份文件不再出现在任何重复块里（门禁的窗口是 40 token，剩下的公共前缀都短于它）。这不是"把代码改得不一样来骗门禁"——差异（`static_skip`、阶梯、forced、fps、日志名）本来就该留在用例这一层。

## 4. 行为凭什么没变

### 4.1 结构上：只搬不改

- `git diff -U0 tests/native | grep -cE "^[-+].*(CHECK|CHECK_EQ)"` = **0**：断言一条没动、没删。
- 4 个改的文件共 `+22 / −92` 行：删掉的 92 行是八段实现（两段帧装配、六个 override、两段搭台、两个 `Run` 结构），它们原样出现在两个新头文件里（逐段对照见 §3）；注释是按新位置重写的，因为"为什么"变了——原来解释"这段为什么要 Tick"，现在解释"为什么这段要共用"。

### 4.2 语义上：逐项对齐

`AttachBuffer`：8 行赋值的**字段、顺序、取值**与原代码逐字相同（含 `format = PixelFmt::BGRA8`），只是 `buffer_`/`width_`/`height_`/`stride_` 变成参数；调用点在两处的位置也与原来一致 —— stalling 在"判空 → stall → `++acquires_`/`++acquires_total_` → fail 分支"之后，uniform 在"`Paint` → `++filled_`"之后。

`BufferBackedCaptureBackend`：三个 override 逐字搬（`Release` 的 nullptr 判断、`EnumerateDisplays` 返回空 vector、`Shutdown` 清 `buffer_`）；`buffer_` 成员整个搬进基类，派生类的 `Init`/`Acquire`/`Paint` 操作的是**同一个**对象，`AttachBuffer` 指过去的也是它 —— 所以"Release 之后继续往同一块内存画下一帧"这条路径不变。

后端的差异一件都没进基类：`stall_ms_`、`fail_status_`/`ok_frames_`/`failed_`（失败后不再"好起来"）、`black_frames_`/`filled_`（黑帧数）、`level_`、`stride_` 全部留在各自类里；`acquires()` / `acquires_total()` 的计数语义（每代重置 / 跨代累计）一行没动。

`RunHostSession`：步骤顺序与条件逐字保留（`capture.active()` 才起宿主、`started && channel()!=nullptr` 才握手、`PumpUntil` 之后 `Stop`、最后 `Read`）。两处小归并都**恒等**：

- 握手码：原代码是 `host.Handshake(kPairCode)` 而 `config.require_code = kPairCode`，现在统一取 `config.require_code`（同一个 `std::string`，且删掉了"两处可能写得不一样"的失败面）；
- 预算：原 `run_ms + 600`，现在 `config.video_duration_ms + grace_ms(600)`，两个用例里 `config.video_duration_ms` 都赋值成 `run_ms`（`black:62`、`tick:62`）。

### 4.3 变异实验：这套断言真的盯着新夹具（CREW「我怎么让它红过」）

没有新增断言，所以对**搬走的实现**做了两个必红的输入（各一次：改 → 重建 → 跑 → 还原 → 重建）：

| 变异 | 观察到的红 |
|---|---|
| `host_session_harness.hpp` 里跳过真握手（`out->handshook = true`） | `host_black_frame` 3/3 红在 `SessionWasReal(run)`；`host_tick_span` 红在 `backend.acquires() > 0` / `!slow.empty()` / `dur_us >= 2s` 等 4 处 |
| `frame_buffer_shape.hpp` 里 `out->data = nullptr` | `host_black_frame_all_black_degrades_and_is_not_static` 红 6 处（`capture_black degraded=1` 缺失、`streak` 0≠8、`host_state capture_degraded` 0≠1、`skipped`、`degradations`）＋ tick_span 3 个用例红 |

还原后 `dupcheck` 的 `input_digest` 回到 `d34b4127f490`（与提交树逐字节一致），全量 ctest 再跑一次仍然 68/68 —— 不是"变异还留在树上"的绿。

## 5. 验证数字（静机，串行跑，没有并发构建）

| 项 | 结果 |
|---|---|
| MinGW 构建（`cmake -S native -B D:/CapyData/build/nycd135-mingw -G Ninja -DCMAKE_BUILD_TYPE=Debug -DNYCDESK_WERROR=ON`） | **0 告警**（`-Wall -Wextra -Wpedantic -Werror`） |
| MinGW ctest `-E local_input` | **68/68**，三次：61.69 s / 59.67 s / **59.79 s（回滚变异实验后这一次）** |
| `nycdesk_tests.exe` 直跑 | **648 用例 / 失败 0 / 断言失败 0**（任务书下限 642，未减；本次改动只碰 `viewport_ack_truth_tests` 的源文件） |
| MSVC 构建（`tools/build/build_win_media.sh`，`D:/CapyData/build/nycd135-msvc`，`/W4 /WX`） | **零告警**（`告警行数: 0`，200 个目标） |
| MSVC ctest `-E local_input` | **27/27**（97.98 s） |
| 门禁 `python tools/ci/runall.py` | **10/10 PASS**：dup `ratio=0.014465 tokens=15165/1048400 cap=15726 headroom=561 blocks=10 ratchet[stale]`、boundary 148/0、common_sync 66/65 excluded=4 missing=0、contract 29、scancode 102、secret 782/0、trustpin 447/0、authgate 40/40、metrics `reuse=0.6924 dup=0.014465`、rules_guard 50 keys changed=0 |
| 门禁自测 `runall.py --selftest` | **44/44 DETECTED -> OK**（含 `dup_status_boundary_199_200_neg1`：199 → yellow、200 → pass、−1 → fail） |
| 按名字跑到用例名（防止"绿但没跑"） | `viewport_ack_truth_tests.exe --filter=host_black_frame` → 3 个用例名逐个 OK；`--filter=host_tick_span` → 5 个用例名逐个 OK |

## 6. 没做 / 未验证

1. **Flutter / Android / Go / Linux 没跑**：`git diff --stat` 只含 `tests/` 下 6 个文件，不涉及 `apps/`、`server/`、`protocol/`、`native/`，所以按任务书只跑原生与门禁。
2. **MSVC 侧不编译这两个用例**：`tests/native/host_*_test.cpp` 只进 MinGW 的 `viewport_ack_truth_tests`（`native/CMakeLists.txt:318/321`），所以 MSVC 的 27/27 只证明"别处没被弄坏"，**不覆盖**本次改动。
3. **dup 棘轮仍是 `ratchet[stale]`**：`tools/ci/dup_baseline.json` 与 `rules.lock.json` 按任务书没动。合并后需要跑一次 `python tools/ci/dupcheck.py --update-baseline` 把 `15165 / d34b4127f490` 钉成新基线。
4. **`reports/stage-b-metrics.md` 没进提交**：它是 `metrics` 门禁的生成物（每次跑 `runall.py` 都会被重写、不含时间戳），而主工作区里同一文件有用户 WIP；我跑完门禁后已 `git checkout --` 还原。合并后跑一次 `runall.py` 会自动刷成 `15165 / headroom 561` 的新数字。

## 7. 下一步建议

- 合并后先 `--update-baseline`，再继续开工；现在 headroom 561，按"一份 40 行夹具约 200 token"的口径能容纳两三批新用例，但 `tests/support` 里仍有可抽的口子（例如 `host_parent_gone` 那一路的搭台）。
- 若要继续压：平台层 `socket_linux.cpp` ↔ `socket_win.cpp` 的 84×2、`host_instance_linux/win` 的 73×2 是"两个平台各一份实现"的合法镜像，抽了会引入角色开关，不建议动；真正值得盯的是新测试再来一遍 setup 复制。
