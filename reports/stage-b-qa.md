# Stage B 独立 QA 验证报告（B1–B6 + 4 项门禁修复回归）

> 验证者：QA（严过关）。立场：**证伪**——工程师自验全绿不作为结论，全部自己造输入、自己写测试、自己重算。
> 环境：Windows 10 + Git Bash、g++ 16.1.0 (MinGW-w64 UCRT)、CMake 4.3.1 + Ninja 1.13.2、Go 1.26.3 windows/amd64、Python 3.13。
> 验证时间窗：2026-11-21 17:04–17:20（期间其它成员并发写入 Stage C 交付物，见 §1.3）。
> 约束遵守：未修改任何产品代码 / 生成物 / 门禁脚本；临时夹具建在 `native/win_media/`、`tests/qa/`、`server/signaling/test/qa/`，
> **全部已删除**（`find . -name "*qa*"` 复核为空，见 §1.3）。

---

## 0. 结论

```
QA VERDICT: PASS-WITH-ISSUES
```

| | |
|---|---|
| 阻断级（P0） | 0 |
| 严重（P1） | **1**（register/lookup 回包绕过协议事实源，阻塞跨语言联调） |
| 中等（P2） | **4**（WS 控制帧规则缺失、WS 关闭不发 close、WS 未接入进程、阶梯失败无退避） |
| 轻微（P3） | **6**（采样共振、全黑/无数据不可区分、相对位移取整不对称、bye 不联网、shared_loc 口径、门禁对工作树敏感） |

- **Stage A 的 4 项门禁修复（P2-②/③、P3-④/⑤）全部真修好了**（P2-②/③、P3-④/⑤ 都经过我自造夹具的反向验证，不是复跑工程师的命令）。
- **C++ 核心逻辑**：我独立写的 **368 条断言全部通过**（0 失败），语义与我从 header/任务书独立推导的期望一致；
  另记录 3 条"能过但值得管"的行为（采样共振、全黑=NoData、取整不对称）。
- **Go 信令**：自写 14 个测试函数（展开 10 个子测试）共 **23 个测试项：20 通过 / 3 失败**，失败全部落在 WS 控制帧与关闭语义上（真缺陷）。`-race` 干净。
- **报告数字复核**：86 用例 / 8/8 ctest / 81.0%·90.4%·83.2% 覆盖率 / 0 告警 WERROR / 45 文件 1.8810% dup
  **全部与工程师声称一致**（我按快照口径逐一重算，见 §2.5）。

---

## 1. 方法与独立性声明

### 1.1 我没有做什么（避免"复跑他的命令"）

| 不采信的做法 | 我的替代做法 |
|---|---|
| 跑 `ctest` 就认为 C++ 对 | 自己写 `tests/qa/stage_b_qa.cpp`（368 断言），**不 include** `tests/native/mini_test.hpp`，不复用任何用例 |
| 跑 `go test ./...` 就认为 Go 对 | 自己写 `server/signaling/test/qa/qa_test.go`（14 个测试函数 / 23 个测试项），**不复用** registry/wire 的表驱动夹具，配对码 TTL/一次性/限流/Sweep 全部自造输入 |
| 复跑 `smoke-signaling.sh` 就算双进程 | 自己写 `tests/qa/qa_two_process.sh`（另选端口、自己解析回包、逐步断言服务端日志），并显式验证 `bye` 是否联网 |
| 看 `metrics.py` 输出就认账 | 自己枚举 dup 候选文件集（fnmatch 独立实现）+ 自己写 LOC 计数器（独立注释剥离） |
| 看报告说"WS 是生产承载" | 去查 `NewWebSocketServer` 的**生产调用点**（结果：0 个，见 B-P2-3） |

### 1.2 反向验证（每条 PASS 都配一个"它真的会响"的证明）

- 门禁 P2-②：3 个违规变体必须 FAIL + 1 个合法文件必须 PASS（合法文件 `files=1 / LOC=16` 证明不是"没扫到"）。
- 门禁 P2-③：在**真实生成物**上改名错误码 + 改 Go json tag，必须 FAIL；还原后必须 18/18。
- 门禁 P3-④：读 selftest 源码确认它真的调用了 `check_manifest` 的 FAIL 路径（不是恒真断言）。
- 门禁 P3-⑤：改 manifest 哈希**末位** + 改文件**最后一个字节**，看输出能否看出差异。

### 1.3 临时文件与清理证明

```
$ find . -name "*qa*" -not -path "./build/*" -not -path "./.git/*" | grep -v "reports/"
（空）
$ ls tests/
fixtures  hil  native
$ python tools/ci/runall.py
PASS dup ratio=0.018261 threshold=0.03 files=46 tokens=846/46327 blocks=10
PASS boundary files=0 violations=0 platform_loc={'native/win_media': 0, ...}
PASS contract checks=18 files=10 schema_rev=1
PASS metrics reuse=n/a(平台层 0 行,不可度量) (min 0.6) dup=0.018261 platform_loc=0
```

**一处必须披露的偏差**：Go 的 `internal` 包只能被 module 内代码 import，所以 Go QA 测试临时放在
`server/signaling/test/qa/`（不在 `tests/qa/` 下），跑完即删；C++ 与 shell 脚本都在 `tests/qa/`。

**另一处必须披露的事实**：验证期间有**其他成员在同一棵树上写入 Stage C 交付物**
（`tests/hil/**`、`tools/hil/**`，mtime 17:05–17:08）。因此凡是"对工作树敏感"的数字我都给了两个口径：
交付基线快照（剔除 `tests/hil`、`tools/hil`）与当前树。详见 §6。

---

## 2. 六大类验证表

### 2.1 门禁修复回归（Stage A 的 P2-② / P2-③ / P3-④ / P3-⑤）

| # | 项 | 我用的命令 | 实际输出（节选） | 判定 |
|---|---|---|---|---|
| 1 | **Stage A P2-② 变体①**：平台层 `#include "nycdesk/profiles_gen.hpp"` | 写入 `native/win_media/_qa_v1_include.cpp` → `python tools/ci/boundary_check.py` | `rule5 ..._qa_v1_include.cpp:6 profile 参数表下沉：平台层 include 了 profiles_gen.hpp`；`:12 profile 限定名 ProfileParams` | PASS（点名行号） |
| 2 | **Stage A P2-② 变体②**：`if (p == ProfileId::Cad)` | `_qa_v2_profileid.cpp` | `rule3 ...:16 profile 代码分支：if (p == ProfileId::Cad)`；`rule5 ...:16 profile 限定名 ProfileId::`；`rule5 ...:17 派生字面量 '12000'` | PASS（点名行号） |
| 3 | **Stage A P2-② 变体③**：`if (chroma == Chroma::Yuv420)` | `_qa_v3_chroma.cpp` | `rule5 ...:16 profile 限定名 Chroma::：if (chroma == Chroma::Yuv420)`；`rule5 ...:16 派生字面量 'Yuv420'` | PASS（点名行号） |
| 4 | **Stage A P2-② 假阳性**：合法 OS API 文件（`<windows.h>/<d3d11.h>` + `GetClientRect/ProcessIdToSessionId`） | 只放 `_qa_only_legit.cpp` → `boundary_check.py` | `PASS boundary files=1 violations=0 platform_loc={'native/win_media': 16, ...}` | PASS（扫到了、零误报） |
| 5 | **Stage A P2-② 残余盲区**（探针）：数值等价比 Yuv444、无被禁字面量 | `_qa_v4_numeric.cpp`：`if (chroma_value == 1)` / `if (width > 2500) return 20000;` | `v4_numeric: ZERO HITS`（`files=5` 证明它被扫了） | 已知残余，工程师 §8.5-3 已披露；我定量确认仍可绕过 |
| 6 | **Stage A P2-③ C++ 错误码改名**：`Busy = 3,` → `BusyRenamed = 3,` | 改真实 `errors_gen.hpp` → `python tools/ci/contract_check.py` | `[FAIL] cpp_errors: 声明顺序 第 3 项 '<未知 BusyRenamed>' != schema 'BUSY'；BUSY id=None != 3` | PASS（第 N 项 + 名字） |
| 7 | **Stage A P2-③ Go json tag 改名**：`json:"version"` → `json:"version_x"` | 改真实 `messages_gen.go` → 同上 | `[FAIL] go_messages: id=1 字段名 第 1 项 'version_x' != schema 'version'` | PASS（字段名 + 序号） |
| 8 | **Stage A P2-③ 还原** | `cp` 回备份 → 同上 | `PASS contract checks=18 ...`，`[ok] gen_check: exit=0 codegen check: 11 file(s) up to date` | PASS |
| 9 | **P3-④ selftest 是否真跑 FAIL 路径** | 读 `contract_check.py:919-1000` `_case_manifest_roundtrip` + 实跑 `--selftest` | 代码依据：临时目录建 manifest → `check_manifest()` **4 次**：①干净副本必须全 ok；②翻掉最后 1 字节 → 断言 `"manifest_hashes" in _failed_names(dirty)`；③去头部 → `generated_header` FAIL；④多登记外文件 → `manifest_coverage` FAIL。**四段都是对 check_manifest 行为的断言**，不是 `sha256(夹具) != sha256(生成物)` 这种恒真式 | PASS（真修好） |
| 10 | **P3-⑤ 哈希末位（manifest 侧）** | 把 manifest 里 `errors_gen.hpp` 的 sha256 末位 `…e5dc` 改 `…e5d1` → `contract_check.py` | `[FAIL] manifest_hashes: …（6096 字节）sha256 实际=4406ef26…e5dc 声明=4406ef26…e5d1` | PASS（完整 64 位，肉眼可辨末位） |
| 11 | **P3-⑤ 文件最后 1 字节** | `0x0a` → `0x0b` → `contract_check.py` | `[FAIL] manifest_hashes: …（6096 字节）sha256 实际=bb76ac47… 声明=4406ef26…` | PASS（不再 `x != x`）；**但真实路径不打印差异位置**，只有 `--selftest` 的 note 打印 `首个差异在第 6095 字节：0b != 0a` → 记为 P3 遗留（口径差异，不阻塞） |
| 12 | 门禁整体 | `python tools/ci/runall.py` / `--selftest` | 4 行 PASS / `SELFTEST 7/7 DETECTED -> OK` | PASS |

### 2.2 C++ 核心逻辑（自写测试，368 断言）

构建（临时目录，已删）：

```bash
g++ -std=c++17 -Wall -Wextra -Wpedantic -Wno-comment -I native/common/include \
    tests/qa/stage_b_qa.cpp build/native/common/libnycdesk_common.a -o build/qa/stage_b_qa.exe
# 结果：合计：368 条断言，失败 0 条   （EXIT=0）
```

| 项 | 我造了什么输入 | 实际 | 判定 |
|---|---|---|---|
| 黑帧：输入面 | 空 span / w=0 / h=0 / `stride < w*4` / 缓冲不足 | `NoData` / `BlankSurface`×4 | PASS |
| 黑帧：1×1 三态 | (0,0,0,255) / (16,16,16,255) / 白 | `NoData` / `UniformBlack` / `Content` | PASS（语义见 B-P3-2） |
| 黑帧：反转 | 全 0xFF（含 alpha） | `Content` | PASS（阈值不杀亮平面） |
| 黑帧：奇数宽高 | 7×5 全 16 / 全 200 | `UniformBlack` / `Content` | PASS |
| 黑帧：`stride ≠ w*4` | padding 填 0xFF，步长 `w*4+32` | 与无 padding 同判 `Content`（padding 被忽略） | PASS |
| 黑帧：NV12 只读 Y | UV=0xFF + Y=200 / Y=0 / Y=16 / Y=30 / 仅 Y 平面 | `Content` / `NoData` / `UniformBlack` / `UniformBlack`（近黑平坦）/ `Content` | PASS |
| 黑帧：单像素白点 | 64×64 全黑 + (0,0) 白 | `UniformBlack`，`last_non_black_ratio = 0.01` | PASS |
| 黑帧：逐行间隔黑带 | 奇偶行 0/255 | `Content` | PASS |
| 黑帧：**7 周期共振** | 亮行全部落在 `y % 7 == 1`（9/64 行亮） | `UniformBlack`（`[info]`） | **B-P3-1** |
| 黑帧：统计量 | 4 组随机帧（种子 20261121），**第二份独立像素统计**对比 | `inspected` / `black` 完全相等；`luma_mean` Δ<1e-3；`non_black_ratio` Δ<1e-6 | PASS |
| 黑帧：`max_samples` 上限 | 100×100、步长 1、上限 10、前 10 点亮 | `inspected=10` 且 `Content` | PASS |
| 黑帧：Reset | Reset 后统计清零、配置不变（步长仍 7） | 符合 | PASS |
| 阶梯：8 帧阈值 | 第 1–7 帧 `Black` | 前 7 帧全 `Keep`，第 8 帧 `SwitchLevel` → `dxgi_duplication`，事件 `wgc_display->dxgi_duplication:8` | PASS |
| 阶梯：1500ms 去抖 | 切换后立刻再喂 8 帧 → 推进 1499ms → 再 +1ms | 窗口内全 `Keep`（`switches=1`）；恰好 1500ms 时 `SwitchLevel`（`switches=2`） | PASS |
| 阶梯：Content 清零 streak | 7 黑 + Content + 7 黑 | `switches=0`，仍在 `WgcDisplay` | PASS |
| 阶梯：init 失败 2 次 | `InitFailed`×2 | 第 1 次 `RetrySameLevel`，第 2 次 `SwitchLevel` | PASS |
| 阶梯：GDI 再失败 | 走到 `GdiDesktop` 后继续黑 | 攒满 8 帧 → `GiveUp`，`exhausted()=true`，再来仍 `GiveUp` | PASS |
| 阶梯：`allow_gdi_final=false` | 到 `WgcWindow` 后攒 8 帧 | `GiveUp` 且**不进入 GDI**，级别停在 `WgcWindow` | PASS |
| 阶梯：NoFrame 同权 + 恢复 | 全程 `NoFrame` → `GiveUp` → `Content` | 同样降级；`Content` 解除 `exhausted` | PASS |
| 阶梯：Reset | 切 1 次后 Reset | 回 `WgcDisplay`、`switches=0`、去抖窗口清空（再 8 帧可立刻切） | PASS |
| 阶梯：**失败无退避** | `switch_fn` 恒返回 `IoError`，连喂 16 帧 | `[info] 16 帧内尝试切换 9 次（每帧一次，无退避）`；级别/`switches` 不变 | **B-P2-4** |
| 坐标：负坐标副屏 | 主屏 1920×1080@100% + 左副屏 `x=-1920`@150% | `ToPhysical(0,0)=(-1920,0)`，`ToPhysical(1,1)=(-1,1079)` | PASS |
| 坐标：端点语义 | u/v = 0 / 0.5 / 1 | `(0,0)` / `(960,540)` / `(1919,1079)`（用 `width-1`，不溢出屏外） | PASS |
| 坐标：相对位移 | 150% `±100`、125% `±8`、speed 0/NaN/负数 | `±150`、`±10`；非法 speed 按 1.0（`13`） | PASS |
| 坐标：SendInput | 0 / 0.5 / 1 / 越界 / NaN | `0` / `32768` / `65535` / 钳位 / `0` | PASS |
| 坐标：虚拟边界 | 三屏布局 | `x=-1920 y=0 w=3840 h=2160` | PASS |
| 坐标：非法布局 | 空 / 重复 ID / 双 primary / 重叠 1px / 零宽高 / scale 0 与 16 / dpi 0 | 8 种全部 `InvalidArgument` 且**旧布局行数不变** | PASS |
| 坐标：只切不重建 | `SelectDisplay` 前后比较 `&displays()[0]` | 指针不变（没有重建布局） | PASS |
| 坐标：相对位移取整 | 150% 下 `+1` / `-1` | `+2` / `-1`（`[info]` 净漂 +1） | **B-P3-3** |
| 重组：乱序 3 片 | 2,0,1 到达 | `Complete`，payload 按 index 拼 `{1,1,1,2,2,3}`，取一次后为空 | PASS |
| 重组：重复分片 | 同片发两次 | 幂等，payload 不重复 | PASS |
| 重组：NACK | 缺 1、2 | 首个 NACK 在 `t=0` 返回 nullopt（限流 `timeout/4=30ms`），30ms 后返回 `{1,2}`，同刻再问 nullopt | PASS（附 `[info]` 语义说明） |
| 重组：`frag_total` 变化 | 4 片的帧中途来 3 片 | `Dropped{TotalMismatch}` + `PollKeyframeRequest()=3` | PASS |
| 重组：非法分片 | `frag_index>=total` / `total=0` / 空 payload / size=0 | 4 种全 `NoData` | PASS |
| 重组：`Overflow` | `total=5 > max_fragments=4` | `Overflow` + 关键帧请求 | PASS |
| 重组：frame_id 回退 / 迟到 | 20 在拼时来 19；20 交付后来 20 的缺片 | `TooOld`；`TooOld` 且**没有第二次交付** | PASS |
| 重组：跨帧跳跃 | gap=1 / 2 / 3（`frame_gap_drop=2`） | 1、2 不要关键帧；3 → 请求 36 | PASS |
| 重组：超时 | 119999us / 120000us | 差 1us 帧还在；恰好 120ms 被清 + 关键帧请求 40 | PASS |
| 重组：Reset | `None` / `Timeout` | `None` 不请求关键帧；`Timeout` 请求；`last_reset_reason` 正确 | PASS |
| 重组：随机 5000 次乱序 | 自己的种子 20260101，随机丢片/重复/乱序/Reset | `完成 3194 帧，payload 不一致 0，重复交付 0`，无崩溃 | PASS |
| 会话机：穷举 65 | 5 态 × 13 事件，逐组合构造前置状态 | 见下表；合法 36 / 非法 29，与我的独立合法性表**逐格一致**；非法全部 `InvalidArgument` 且 `from==to==原状态` | PASS |
| 会话机：Closed | Closed 上跑 13 事件 | 只有 `Reset` 被接受（`accepted=1`），其余状态不变 | PASS |
| 会话机：标志位正交 | Active + PeerLocked/Degraded/Headless | 状态不变、flags 置位/清除；`CaptureRecovered` 同时清 headless | PASS |
| 会话机：心跳 3 次 | t=3000/6000/9000 各 Tick | `false/false/true`，第 3 个窗口判 `Closed`；t=12000、60000 再 Tick 均 `false`（只触发一次） | PASS |
| 会话机：一次跨 3 窗口 | t=0 锚点后直接 Tick(9000) | `true`（不等到下一次 Tick） | PASS |
| 会话机：事件刷新窗口 | Tick(3000) 后 `PeerLocked@3000` | `misses` 归零，重新累计 3 个窗口才超时 | PASS |
| 会话机：Idle/Closed 心跳 | Idle 与 Closed 上 Tick(1e6) | 均 `false` | PASS |
| 会话机：时钟回退 | last=50000 时 Tick(1000) | 不误判超时，以 1000 为新基准 | PASS |
| 会话机：Hook | 合法/非法事件交替 | Hook 只在有效转移时 +1（非法事件不回调） | PASS |
| profile | Office/Cad 逐字段 + 9 种非法配置 | `Ok`/`Ok`、两者参数确实不同；9 种非法全部拒绝；成功时 reason 被清空 | PASS |
| 接口面 | `static_assert(is_abstract<...>)`、MockEngine 全实现、`sizeof(MediaHeader)==16` | 编译期证明；Mock 可实例化并可调用 | PASS |
| 接口面：纯虚证明 | `struct Nothing : MediaEngine {}` 编译 | **必须失败**并列出 8 个未实现纯虚（`Init/Start/Stop/capture/input/QueryCaps/RequestKeyframe/Stats`） | PASS（`interfaces.hpp` 共 20 个 `= 0;` = CaptureBackend 6 + InputBackend 6 + MediaEngine 8，另有 3 个 `= default` 析构） |
| 接口面：未定义符号时机 | `nm -C libnycdesk_common.a \| grep -c CreateMediaEngine`；调用它的探针链接 | `0`；探针 `undefined reference to nycdesk::media::CreateMediaEngine(MediaEngine**)` + `ld returned 1` | PASS（库自身链接无悬空符号，只有调用者才失败） |
| 平台头隔离 | `grep -rn "Windows.h\|X11\|d3d11" native/common` | 无输出（exit 1） | PASS |

会话机 65 组合矩阵（我实测输出，`rej` = `InvalidArgument` 且状态不变）：

```
state\event    Connect  HelloOk  AuthOk   AuthFailed StartOk  PeerLocked PeerUnlocked PeerHeadless CaptureDegraded CaptureRecovered Bye     Timeout  Reset
Idle           ->Connecting rej  rej      rej        rej      ->Idle     ->Idle       ->Idle       ->Idle          ->Idle           rej     rej      ->Idle
Connecting     rej      ->Authenticating rej rej     rej      ->Connecting ->Connecting ->Connecting ->Connecting ->Connecting ->Closed ->Closed ->Idle
Authenticating rej      rej      ->Active ->Closed   rej      ->Authenticating …           …            …               …            ->Closed ->Closed ->Idle
Active         rej      rej      rej      rej        ->Active ->Active   ->Active     ->Active     ->Active        ->Active         ->Closed ->Closed ->Idle
Closed         rej      rej      rej      rej        rej      rej        rej          rej          rej             rej              rej      rej      ->Idle
[info] 65 组合：合法 36 / 非法 29
```

### 2.3 Go 信令（自写 23 个用例，`-race`）

| 项 | 我造了什么输入 | 实际 | 判定 |
|---|---|---|---|
| 配对码格式 | 注册 1 台设备 | 6 位纯数字，`ExpiresAt-now=10m` | PASS |
| TTL 边界 | TTL-1ms 查询 → 成功且销毁；第二次 `PAIR_CODE_INVALID` | 符合 | PASS |
| TTL 恰好到期 | `now == expires` | `PAIR_CODE_EXPIRED`；**再查一次变 `PAIR_CODE_INVALID`**（码已删） | PASS（语义变化已记录） |
| 非法配对码 | `""/"12345"/"1234567"/"abcdef"/"12345a"/" 123456"` | 6 种全 `PAIR_CODE_INVALID` | PASS |
| **并发一次性** | 100 goroutine 同时 lookup 同一 code（`RequesterAddr=""` 避开限流） | 成功 **1** 次、`PAIR_CODE_INVALID` **99** 次、其它 0 | PASS |
| **并发注册** | 100 goroutine 各自 register（固定种子伪随机源） | 100 个码全唯一、全 6 位、0 错误 | PASS（第一版我用"递增字节"作随机源，8 字节 mod 1e6 周期只有 32 → 全部撞码，**是我的夹具错误**，换源后通过） |
| 重复注册 | 同 device 注册两次（中间 Connect 一次） | 新码≠旧码；旧码失效；候选替换为新的；**会话仍在**（`ExchangeCandidate` 成功） | PASS |
| 限流 | `MaxFailPerIP=3, window=1s`，同 IP 连错 3 次 | 前 3 次 `PAIR_CODE_INVALID`，第 4 次 `RATE_LIMITED` + `RetryAfter∈(0,1s]`；其它 IP 不受影响；窗口过期恢复；成功清零 | PASS |
| Sweep 边界 | `timeout=9s`，恰好 9s / 9s+1ms | `9s` 不清理，`+1ms` 清理 1 台 | PASS |
| 清理后行为 | 心跳 / 配对码 / 会话 / 重新注册 | `DEVICE_OFFLINE` / `PAIR_CODE_INVALID` / `DEVICE_OFFLINE` / 重注册后心跳恢复 | PASS |
| 心跳保活 | 每 8s 心跳一次连做 5 轮 Sweep | 不被清理 | PASS |
| WS 正常路径（对照） | text / 分片 / ping→pong / 粘包两帧一次 write | 全对（先证明"拒绝"用例不是在坏服务上跑的） | PASS |
| WS RSV≠0 | `0x40` 置 RSV1 | `ErrBadFrame` | PASS |
| WS 未掩码客户端帧 | masked=false | `ErrBadFrame` | PASS |
| WS 64 位长度 MSB=1 | length=`1<<63` | 报错（`ErrTooLarge`） | PASS |
| WS 64 位超上限 | `1<<30` | `ErrTooLarge`（**未分配内存即拒**） | PASS |
| WS 孤儿 continuation | 0x00 首帧 | `ErrBadFrame` | PASS |
| WS 未知 opcode | 0x3 | `ErrBadFrame` | PASS |
| WS 嵌套起始帧 | text(FIN=0) + text(FIN=1) | `ErrBadFrame` | PASS |
| WS 半包 | 头+5/10 字节后断开 | 报错，不 panic | PASS |
| **WS 控制帧 >125** | ping 载荷 200 字节 | **被接受**，回 `opcode=0xA` 的 200 字节 pong | **B-P2-1** |
| **WS 控制帧 FIN=0** | `FIN=0` 的 ping + 随后 text | **被接受**，分片 ping 被当正常事件，后续消息继续处理 | **B-P2-1** |
| **WS 优雅关闭** | 服务端 `ws.Close()` 后客户端读帧 | 客户端读到 **EOF**，没有 `opcode=0x8` close 帧 | **B-P2-2** |
| **进程级全链路** | `go build ./cmd/signaling-windows` 起真进程 + 独立 TCP 客户端 | register→lookup→connect→candidate→ping 全通；第二次 lookup `PAIR_CODE_INVALID`；未注册设备 connect `DEVICE_OFFLINE` | PASS |
| **双进程 + signtool** | 自己的 `tests/qa/qa_two_process.sh`（服务端 1 进程 + 每步 1 个客户端进程） | 10 项断言全过，服务端日志含 `register device=`/`lookup device=`/`connect session=` | PASS |
| `signtool bye` | `bye -addr 127.0.0.1:1`（必然连不上） | 仍然 exit 0，输出 `{"bye":true}` | **B-P3-4** |
| relay(105) | 客户端发 105 | `{"code":"VERSION_UNSUPPORTED","message":"未知消息 id"}` | 方向符合 schema（relay 是 server→client），但**服务端无任何代码下发 105**（`registry.Relay` 无调用者）→ P3 |

Go QA 用例统计（`go test ./test/qa/ -count=1 -race`）：14 个测试函数（含 8+2 个子测试）→ **23 个测试项中 20 通过、3 失败**（失败项 = 2 个 WS 控制帧子测试（同源）+ 1 个关闭帧用例，合计 3 个缺陷），`-race` 无竞态报告。

### 2.4 薄壳纪律与边界

| 项 | 命令 / 方法 | 实际 | 判定 |
|---|---|---|---|
| `cmd/*/main.go` 行数 | `wc -l` + 去空行/注释 | windows **15 行/8 代码行**，linux **16/8**（≤40 ✅）；signtool 105/90 | PASS |
| 薄壳无业务判断 | `grep -n "if \|switch \|for \|range "` 两个入口 | 无输出（只有 `os.Exit(app.Main(...))`） | PASS |
| `internal/app` 可独立测试 | 读代码 + 实跑 `go test ./internal/app` | `Serve(ctx, wire.Conn, Registry, logger)` 可注入；`Config.Ready` 提供真实端口；10 个用例通过，覆盖 `ctx 取消 → Run 返回 nil` | PASS |
| `registry` 隐藏全局状态 | `grep "^var \|^const "`（非测试文件） | 只有 2 个 `const` 块；无包级 `var` | PASS |
| `app` 包级状态 | 同上 | 无包级 `var` | PASS |
| 平台层边界 | `boundary_check.py` | `files=0 violations=0`（平台目录为空） | PASS |
| LOC 复核（我自己的计数器） | 非空非注释行 | `native/common` 2413（手写 C++ 1445 + 生成物 968）；`server/signaling/internal` **3318**（与报告**完全一致**）；`apps/desktop_ui/lib` **945**（一致）；`tests/native` 1346 | PASS（口径差 ±1.5%，见注） |

> LOC 口径差异说明：我数到的手写 C++ 是 1445 行、报告是 1425，差 20 行全部是 `#ifndef/#define/#endif`——报告的
> `count_code_lines` 跳过非 `#include` 的 `#` 行，我的计数器不跳。数字可解释，不构成缺陷。

### 2.5 指标与报告真实性

| 项 | 我用的命令 | 实际 | 判定 |
|---|---|---|---|
| dup `files=45 / 1.8810%` | 在**剔除 Stage C 新增文件**的快照上 `dupcheck.py --root /tmp/qa_snap` | `PASS dup ratio=1.8810% (dup 846/44975 tokens, 45 files)`；`--include-tooling` → `4.1607% (3006/72248, 58 files)` | PASS（与报告逐位一致） |
| 当前树 dup | `python tools/ci/dupcheck.py` | `1.8261% (846/46327, 46 files)` —— 因 Stage C 的 `tests/hil/gcad0/probe_skeleton.cpp`（1352 token）进入扫描 | 现象，见 B-P3-6 |
| 是否靠 rules.toml 排除手写代码 | 自己用 `fnmatch` 复现 `exclude_globs`，枚举 4 语言后缀 | 51 个候选文件（去 Stage C 后 50）；**逐个确认 17 个手写产品/测试文件都在扫描集内**；`protocol_gen.hpp` / `protocol/gen/manifest.json` / `tests/fixtures/**` 被排除 | PASS（只排除生成物与故意重复的夹具） |
| 45 vs 50 的差 | `dupcheck.scan(min_tokens_per_file=0)` | `files=51`（含我的 2 个 QA 文件）→ 默认 48 → 剔我的文件 46 → 剔 Stage C 45；差值是 `min_tokens_per_file=120` 丢掉的小文件 | PASS（账面可对平） |
| reuse=n/a 判定逻辑 | 读 `metrics.py:146,285` + `--json` | `reuse_ratio=null, reuse_status="n/a"`；`passed = platform_ok and dup_ok and (reuse_ok is not False)` → n/a 不参与判定 | 合理（平台层 0 行时分母为 0，任何百分比都是退化值） |
| shared_loc 口径 | 逐文件数生成物 | `shared_loc=6635` 中 **2741 行是生成物**（protocol_gen 770 + errors_gen 139 + profiles_gen 59 + Go 4 个 gen 828 + Dart 3 个 gen 945）+ **1293 行是 `internal` 内的 Go 测试** → **约 60% 不是手写产品代码** | B-P3-5（不影响当前 n/a 判定，但基线数字易被误读） |
| 「86 用例」 | `nycdesk_tests.exe --list \| wc -l` / 无过滤运行 | **86** / `用例 86 个，失败 0 个，断言失败 0 处` | PASS |
| 「8/8 ctest」 | `ctest -N` / `ctest` | `Total Tests: 8` / `100% tests passed, 0 tests failed out of 8` | PASS |
| 「90.4% / 83.2% / 81.0%」 | `go test ./internal/... ./test/e2e/... -count=1 -race -cover` | `app 81.0%`、`registry 90.4%`、`wire 83.2%` | PASS（逐位一致） |
| 「69 个 Test 函数」 | `grep -rh "^func Test"` | 69（app 10 / registry 33 / wire 23 / e2e 3） | PASS |
| 「WERROR 0 告警」 | 全新 `build/native-qa-werror` + `-DNYCDESK_WERROR=ON` | configure 0、build 0、`warning:` 计数 **0**、`-Werror` 出现 **15** 次、ctest 通过 | PASS |
| 报告 §5.5 交叉编译 | 未复跑（工程已交付产物） | — | 未验证（非本次必查项，风险低） |

### 2.6 协议单一事实源缺口（D3 核查）

**核实结论：确实存在一处"协议外的 wire 格式"，而且比"字段待补"更严重——它把服务端内部状态直接暴露在回包上。**

进程级实测回包（`signtool`，两个独立进程）：

```json
{"id":101,"body":{"DeviceID":"qa-two-dev","PairCode":"435252","ExpiresAt":"2026-11-21T17:27:07.7587721+08:00"}}

{"id":102,"body":{"Device":{"ID":"qa-two-dev","PubKey":"c2lnbnRvb2wtcHVia2V5",
 "Candidates":[{"addr":"127.0.0.1","port":24992,"priority":1,"proto":"udp","kind":"host"}],
 "Capabilities":["h264"],"Profile":"office","Addr":"","LastSeen":"2026-11-21T17:17:07.7587721+08:00"},
 "Candidates":[...],"ExpiresAt":"2026-11-21T17:27:07.7587721+08:00"}}
```

事实链：

1. `protocol/schema/protocol.toml` 的 `[signaling.register]` / `[signaling.lookup]` 只有 `direction="client_to_server"` 的**请求**字段，
   **没有回包消息**（也无 `pair_code` 字段）。`signaling.relay(105)` 是 `server_to_client`，但 `app.Serve` 没有 105 分支。
2. `app.Serve` 直接 `send(conn, id, reply)` 传 `registry.RegisterReply` / `LookupReply`，于是 wire 上的字段名是 **Go 字段名**：
   `DeviceID / PairCode / ExpiresAt / Device.ID / PubKey / Capabilities / Profile / Addr / LastSeen`。
3. 同一条回包里 `Candidates` 却是 **snake_case**（`registry.Candidate = protocol.Candidate` 别名，走生成物 tag）——
   **一条消息里两种命名风格**。
4. 暴露的 `LastSeen`（服务端内部时钟）、`Addr`（服务端观测地址）、`PubKey`（未验签的透传）都不是协议字段。

**违反的规则**：D3「C++ 只生成 struct/enum…」的同一精神——协议只有一份事实源；`protocol.toml` 是唯一可机读定义。
回包自造结构 = 第二份协议定义，且有 Dart/Android 端必然要解析它（P0 交付里 `apps/android` 是目标平台之一）。

**严重度：P1**（跨语言阻塞）。理由：P0 内部 Go-only e2e 不受影响，但任何非 Go 客户端目前只能靠"猜 Go 结构体字段名"接信令；
一旦 Dart 端按 snake_case 写解析，就会在联调时静默失败。

**修复建议（按成本从低到高）**：

- 最小：在 `protocol.toml` 增 `[signaling.register_reply]`（`id=101, direction="server_to_client"`, 字段 `device_id/pair_code/expires_at_ms`）
  与 `[signaling.lookup_reply]`（`device(Device)/candidates(list<Candidate>)/expires_at_ms`），把 `Device` 收敛为协议结构（`device_id/pub_key/candidates/capabilities/profile`，**去掉 `LastSeen`/`Addr`**），重新 codegen，`app.Serve` 改用生成结构体。
- 同时把 `registry.Relay` 接到某条路径（或明确标注 P2 未接线），否则 `signaling.relay` 是"定义了但永远发不出"的消息。

---

## 3. 缺陷清单

### B-P1-1 register/lookup 回包绕过协议事实源，且暴露内部状态（详见 §2.6）

- **复现**：`bash tests/qa/qa_two_process.sh`（已删，命令见 §2.3）或直接 `signtool register/lookup`。
- **期望**：回包 body 由 `protocol.toml` 生成的结构体承载，字段 snake_case，只含协议字段。
- **实际**：`DeviceID/PairCode/ExpiresAt`、`Device.LastSeen/Addr`，一条消息内 PascalCase 与 snake_case 混用。
- **修复位置**：`protocol/schema/protocol.toml`（缺 reply 消息）→ `server/signaling/internal/app/server.go`（`send` 调用点）→ `internal/registry/registry.go`（`RegisterReply`/`LookupReply` 作为 wire 类型）。
- **严重度**：P1（阻塞 Dart/Android 联调；不阻塞 Stage B 内部验收）。工程师已在 `stage-b-signaling.md §7.1` 登记，但定性为"待补字段"，低估了"独立状态泄漏 + 命名混用"。

### B-P2-1 WebSocket 控制帧规则完全缺失（RFC6455 §5.5）

- **复现**：`TestWSControlFrameRulesRecorded`（我写的，已删）。ping 载荷 200 字节 → 服务端回 `opcode=0xA` 的 200 字节 pong；
  `FIN=0` 的 ping → 被当正常事件，后续消息继续处理。
- **期望**：控制帧（opcode&0x08）必须 `FIN=1` 且 `payload ≤ 125`，否则 `ErrBadFrame`。
- **实际**：两条都接受。
- **修复位置**：`server/signaling/internal/wire/ws.go:readFrame`（读完 length 之后、读 mask 之前加
  `if opcode&0x08 != 0 && (!fin || length > 125) { return ErrBadFrame }`）。
- **严重度**：P2（当前 P0 二进制未启用 WS，见 B-P2-3；一旦启用即为协议面缺陷）。

### B-P2-2 WebSocket 优雅关闭不发 close 帧

- **复现**：`TestWSCloseSendsCloseFrame`：服务端 `ws.Close()` 后，客户端读帧得到 `EOF`（而不是 `opcode=0x8`）。
- **根因**：`Close()` 先 `state.markClosed()`（`closed=true`），随后 `writeFrame(opClose,nil)` 内部 `beginWrite()` 见 `closed` 直接返回 `ErrClosed`，
  该错误被 `_ =` 吞掉 → 只关了 TCP。
- **修复位置**：`internal/wire/ws.go:327-333`（`Close`）与 `internal/wire/conn.go:beginWrite`。建议加 `writeFrameRaw`（跳过 `beginWrite`）专供 close 帧。
- **严重度**：P2。

### B-P2-3 WebSocket 承载根本没有接入进程（报告措辞与实现不一致）

- **证据**：`grep -rn "NewWebSocketServer" --include=*.go server/signaling | grep -v _test.go` → **0 个调用点**；
  `app.Run` 第 116 行硬编码 `wire.NewNDJSON(c)`；`launch.go` 没有任何 ws/http 开关。
- **影响**：`stage-b-signaling.md §2` 写「NDJSON 本机联调/脚本可见；**真实部署走 WebSocket**」，与代码不符。
  B-P2-1/B-P2-2 因此没有被真实路径暴露（也说明"两个实现共用 Conn 接口"目前只体现在单测里）。
- **修复位置**：`internal/app/server.go`（按 flag 选承载）+ `launch.go`（`-ws` 开关），或在报告中改为「WS 仅单测覆盖，P1 接入」。
- **严重度**：P2（文档/证据可信度 + WS 缺陷被掩盖）。

### B-P2-4 捕获阶梯切换失败无退避（每帧重试一次）

- **复现**：`switch_fn` 恒返回 `IoError`，连喂 16 帧 → `[info] 16 帧内尝试切换 9 次（每帧一次，无退避）`。
- **根因**：`TryAdvance` 只在**成功**切换后更新 `last_switch_us_`；失败返回 `RetrySameLevel` 不更新计时，
  而 `black_streak_` 已 ≥8 且不清零 → 下一帧又进 `TryAdvance`。
- **期望**：失败也进入退避窗口（≥ `min_ms_between_switches`），否则 30fps 下每秒 30 次 WGC/DXGI Init（真实后端是百毫秒级重操作）。
- **修复位置**：`native/common/src/capture_ladder.cpp:TryAdvance`（失败分支里 `last_switch_us_ = now_us; has_switched_ = true;` 或引入独立 backoff 时间戳）。
- **严重度**：P2（Stage C 真机接上后端后会直接表现为采集线程抖动/日志风暴）。

### B-P3-1 黑帧采样与内容周期共振（确定性假黑）

- **复现**：64×64，亮行落在 `y % 7 == 1`（9/64 行 = 14% 亮），其余为 16 → 判定 `UniformBlack`。
  若黑行取 0 则判 `NoData`（同一现象的另一面）。
- **根因**：`sample_stride_px=7` 同时用于 x/y 且起点固定为 0，与 7px 周期内容共振（CAD 细网格线是现实场景）。
- **修复位置**：`native/common/src/black_frame.cpp:Inspect`（采样起点加固定相移 `y0=3,x0=5`，或要求连续 2 帧一致才判黑）。
- **严重度**：P3（触发条件窄，但会误触发回退 → 掉分辨率）。

### B-P3-2 「全黑」与「无数据」不可区分（BGRA/RGBA 可用 alpha 区分）

- **复现**：1×1 `(0,0,0,255)` → `NoData`；真实黑屏（RGB=0、alpha 有效）也被当成"捕获链路没送数据"。
- **修复建议**：BGRA/RGBA 用 alpha>0 判"有数据"→ `UniformBlack`；NV12 无 alpha，文档化这条限制。
- **位置**：`black_frame.cpp` 的 `zero == total` 分支。
- **严重度**：P3（header 已声明为有意设计；但会让 `NoData`/`UniformBlack` 的统计与阶梯输入失真）。

### B-P3-3 `ScaleRelative` 正负取整不对称（每对 ±1 净漂 1px）

- **复现**：150% 下 `ScaleRelative(+1)=2`、`ScaleRelative(-1)=-1`（`[info] 净漂 +1`）。
- **根因**：`RoundToPixel` 用 `floor(x+0.5)`（向 +∞ 取半），负数半值被吃。
- **修复**：`x >= 0 ? floor(x+0.5) : ceil(x-0.5)` 或 `llround`。
- **位置**：`native/common/src/display_map.cpp:RoundToPixel`。
- **严重度**：P3（1px 级漂移，长时间单向拖动可感知）。

### B-P3-4 `signtool bye` 是本地打印，B6 验收链的 "→bye" 名义化

- **复现**：`signtool bye -addr 127.0.0.1:1`（必然连不上）→ exit 0，输出 `{"bye":true}`；服务端日志无任何 bye 记录。
- **影响**：`B6 验收：register→lookup→connect→candidate→heartbeat→bye` 的最后一步没有真正发生。
- **建议**：在验收链里改成"断开连接"或补一条真正的会话 BYE（属于会话协议，需先冻结）。
- **位置**：`server/signaling/cmd/signtool/main.go:88-92`。
- **严重度**：P3（证据强度，不是功能缺陷）。

### B-P3-5 `shared_loc=6635` 里 60% 是生成物与测试

- **证据**：生成物 2741 行（C++ 968 + Go 828 + Dart 945）+ `internal` 内 Go 测试 1293 行 = 4034 / 6635 ≈ 61%。
- **影响**：一旦 P1 平台层落地、reuse 恢复判定，分子会被生成物/测试"虚高"。
- **建议**：`shared_loc` 拆三行（手写产品 / 生成物 / 测试），复用率只用"手写产品"。
- **位置**：`tools/ci/metrics.py`。
- **严重度**：P3（当前 n/a，无判定影响）。

### B-P3-6 两个比值型门禁对工作树敏感（可被"加代码"稀释）

- **证据（同一台机器、同一天、只差文件）**：
  - 交付基线快照：`45 files / 846·44975 / 1.8810%`
  - 加 Stage C 的 `probe_skeleton.cpp`：`46 / 846·46327 / 1.8261%`
  - 再加我自己的 2 个 QA 测试文件（14444 + 7881 token）：`48 / 846·68652 / 1.3241%`
- **影响**：`dup_tokens` 分子没变、分母变大 → 比值下降。也就是说"往 tests/ 里放大段新代码"可以让 3% 门禁更容易变绿。
- **建议**：报告里固定记录 `files/tokens` 快照；CI 对固定 commit 跑；把 `tests/hil/**` 与临时 QA 目录纳入 `exclude_globs`（它们不是产品代码）。
- **位置**：`tools/ci/rules.toml [dup].exclude_globs`、`reports/stage-b-metrics.md`。
- **严重度**：P3（口径/可信度）。

---

## 4. 覆盖率复核：工程师声称 vs 我的重算

| 指标 | 工程师声称 | 我的实测 | 差 |
|---|---|---|---|
| C++ 用例数 | 86 | **86**（`--list \| wc -l`，无过滤运行 86/0 失败） | 0 |
| CTest 套件 | 8/8 | **8/8**（`ctest -N` → Total Tests: 8；`ctest` → 100% passed） | 0 |
| WERROR 告警 | 0 | **0**（全新目录 + `-DNYCDESK_WERROR=ON`，`-Werror` 15 处生效） | 0 |
| Go `internal/app` | 81.0% | **81.0%** | 0 |
| Go `internal/registry` | 90.4% | **90.4%**（门禁阈值 ≥75%） | 0 |
| Go `internal/wire` | 83.2% | **83.2%**（阈值 ≥80%） | 0 |
| Go Test 函数 | 69 | **69**（10/33/23/3） | 0 |
| dup 文件/比例 | 45 / 1.8810% | **45 / 1.8810%**（快照口径）；当前树 46 / 1.8261% | 0（口径已说明） |
| reuse | n/a | **null / n/a**（不可度量，移出 PASS-FAIL） | — |
| 手写 C++ LOC | 1425 | **1445**（差 20 行 = `#ifndef/#define/#endif` 口径） | +1.4% |
| Go `internal` LOC | 3318 | **3318** | 0 |

> 结论：报告里的数字**没有虚报**。唯一"对不上"的两处（dup 46/1.83%、shared_loc 构成）都能用"树被并发改动"和"口径含生成物/测试"解释，不是造假。

---

## 5. 进入 Stage C 的放行意见

```
放行（有条件） —— Stage B 的核心逻辑可信，条件不阻塞 Stage C 的"清单/脚本"交付，但阻塞端侧联调。
```

**可以放行的依据**

1. C++ 六模块（黑帧/阶梯/坐标/重组/会话机/接口面）在**我的 368 条独立断言**下全部符合我从 header 与任务书推导的语义；
   含 5000 次随机乱序注入（3194 帧完成、0 错拼、0 重复交付）与 65 组合穷举状态机。
2. Go 信令的配对码一次性/TTL 边界/100 并发/限流/Sweep 心跳/进程级全链路全部通过（`-race` 干净）；
   `registry 90.4% / wire 83.2%` 覆盖率达到门禁。
3. 4 项门禁修复经我自造夹具反向验证**真的会响**（且合法代码零误报），`--selftest 7/7`。
4. Stage C 的**本机可执行**验收项我顺手实测也通过（虽然不属于本轮范围）：
   `python tests/hil/gcad0/ssim_compare.py --selftest` → **15/15 通过**；
   `python tools/hil/longrun_summary.py tests/hil/longrun/sample.log.sample` → 输出 `判定：PASS`（212s / 208 条样本）。

**放行条件（必须在端侧联调前完成）**

1. **B-P1-1**：register/lookup 回包进 schema 并 codegen；否则 Dart/Android 端无法按协议实现（这是 Stage C/B 之后第一个会撞上的墙）。
2. **B-P2-1/2/3**：WS 要么接入进程并补齐控制帧/关闭语义，要么在报告里明确"WS 未接入，仅单测"，二选一（不能既说"真实部署走 WS"又不接线）。
3. **B-P2-4**：阶梯失败退避（Stage C 真机接 WGC/DXGI 后这是第一批会被打到的路径）。

**Stage C 的 BLOCKED 事实（不因本报告改变）**

- `CreateMediaEngine` 仍无实现（`nm` 证明 common 库无定义，只有调用者链接失败）→ 媒体链路无法端到端。
- `native/win_media`、`native/linux_media`、`apps/android/android` 仍是 0 行；本机无 MSVC/Windows SDK/GPU/X11。
- 30 分钟长稳、锁屏/息屏/dummy plug、SolidWorks 视口可见性：全部需要工作站，**无法在本机验证**。

---

## 6. 未验证项与风险（如实登记）

| 项 | 原因 | 现有替代证据 | 风险 |
|---|---|---|---|
| **Dart/Android 端解析 register/lookup 回包** | 本机无 Dart/Flutter/Android SDK | 只能证明 Go 端 wire 形状（PascalCase + 泄漏 `LastSeen`） | **P1**：B-P1-1 一落地就会暴露；当前是"必然要返工"而非"可能" |
| 真实 WGC/DXGI/GDI 采集、黑屏/锁屏/息屏 | D5 BLOCKED（无 MSVC/SDK/GPU） | 只有算法层单测 + 我的造数 | P1（整条媒体链未验证） |
| WS 真实客户端互通（浏览器） | 服务端 WS 未接入进程，且无浏览器环境 | 我的 14 个帧级用例（含 8 类非法帧） | P2 |
| 黑帧/阶梯阈值标定（luma 16、2%、1.5、8 帧、1500ms） | 无真实素材（HDR/广色域/4K） | 参数化用例证明"策略行为符合预期"，不证明"数值选对" | P2（真机可能要调参） |
| `frame_gap_drop`/NACK 策略的带宽影响 | 无真实 UDP 链路 | 乱序注入 + 限流用例 | P3 |
| relay(105) 端到端 | 无 TURN，`registry.Relay` 无调用者 | 只验证了方向与错误码 | P3（P2 范围） |
| `stage-b-signaling.md §5.5` 交叉编译 | 未复跑（非本次必查项） | 工程内已有 `build/signaling-linux-amd64` | P3 |
| Stage C 交付物质量 | 不在本轮范围（验证期间由其他成员写入） | 仅确认：全部带 `BLOCKED` 标记、CI 不执行它们、SSIM/长稳两个本机脚本可跑 | P3 |

### 6.1 我对仓库状态做过的改动（全部可解释）

1. 临时夹具：`native/win_media/_qa_v{0..4}*.cpp`、`tests/qa/**`、`server/signaling/test/qa/**`、`build/qa/**` —— **已全部删除**；
   `find . -name "*qa*" -not -path "./build/*" | grep -v reports/` 为空，`boundary_check.py` 回到 `files=0`。
2. 真实生成物篡改（P2-③/P3-⑤ 复现）—— 全部用备份还原并校验哈希：
   `errors_gen.hpp = 4406ef26…e5dc`、`messages_gen.go = e4dde162…75a0`、`manifest.json = f8126d37…acd9`（与开工前基线逐字节相同），
   还原后 `contract_check.py` 回到 18/18 `[ok]`。
3. `reports/stage-b-metrics.md` 被 `runall.py` **重新生成**（该文件由脚本产出，头部即写"请勿手改，下次运行会覆盖"）。
   由于 Stage C 文件在此期间落地，重新生成后的数字是 `dup 1.83% / tools 11 文件 1599 行`（交付版是 `1.88% / 10 文件 1182 行`）。
   我**没有**手工改回——那样会把一个生成物变成手写文件；请以 §2.5 的快照口径为准。
