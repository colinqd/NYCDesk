# 宿主生命周期归属（NYCD-92，2026-12-02）

> 分支 `fix/host-lifetime-binding`（`dac70531`）→ 合入 main `7af1db23`。契约与判据的正文在
> [docs/host-instance.md](../docs/host-instance.md)「生命周期归属」一节；这里只记现场、改了什么、怎么验的。

## 现场

09:02 有一个 `nycdesk_host.exe`（PID 7856）在跑，而 `nycdesk_desktop_ui.exe` 没有在跑。它持有生产档位的
命名互斥与实例记录，于是用户再打开桌面端只看到「本机已有另一个被控端在运行（PID 7856）」，而那个
"另一个"没有窗口、没有托盘、也没有任何入口能停它 —— 桌面壳进入 `conflict` 或 `failed`，
用户唯一能做的事是去任务管理器里翻进程。

## 根因

拆分本身是对的（输入后端必须活在被控进程里，界面进程绝不碰注入）。缺的是**生命周期归属**：
谁起的它、活多久、谁负责收尸、界面退出后它该不该活。

Windows 上 `Process.start` 不建立任何父子生存期关系，所以壳一退出（正常关闭、崩溃、被强杀），
宿主就变成一个没人管的孤儿并继续握着生产锁。此前 `docs/host-instance.md` 的「单实例 + 接管」只回答了
"两个宿主不能抢同一身份" 和 "能不能接管一个**还该活着**的宿主"，从没回答"这个宿主还该不该活着"；
因此 `ControlledSessionController._adoptAfterHeld` 在记录缺失时只能 `_fail('…没能接管它…')` ——
那不是可以用代码修的分支，是缺了一条契约。

## 改动

### 1) 生命周期绑定：`--parent-pid`

| 位置 | 内容 |
|---|---|
| `native/host/main.cpp:153` | `--help` 契约（不给 = 手工起的，不受任何人收走） |
| `native/host/main.cpp:734` | 解析：只收正整数，0/负数/非数字 `exit 2` |
| `native/host/main.cpp:1087` | 取到锁之后起看门狗；父进程消失 → `stop_requested` + `host_parent_watch state=gone action=shutdown`；绑不上就 stderr 留证据、照常启动 |
| `native/common/include/nycdesk/platform/parent_watch.hpp` | 契约 + 唯一一份"一个对象只观察一个父进程、回调归谁、怎么收工" |
| `native/win_media/parent_watch_win.cpp` | 等**进程句柄**（PID 复用骗不了它） |
| `native/linux_media/parent_watch_linux.cpp` | 轮询 `/proc/<pid>` 创建时刻；僵尸也算结束 |
| `native/common/src/session/host_runner.cpp:2617` | 会话循环顶部同一判定：正在被控时父进程没了也走正常收工（放键 → 关通道 → 会话日志） |
| `apps/desktop_ui/lib/src/controlled/controlled_host.dart:359` | `describe` 与 `start` 共用 `_launchArguments`，尾巴加 `--parent-pid <本进程 PID>` |

**为什么不用 Job 对象**（`JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`）：那是强杀，宿主来不及放锁、删记录、
停采集，下一任只能去捡无主锁，用户看到的仍然是"有一个宿主占着身份"。这条通道要的是**收工**。

**`--parent-pid` 不进参数摘要**（`native/host/main.cpp:995`、`controlled_host.dart:208`）：它是生命周期
参数，壳每次启动的 PID 都不同；留在摘要里会让"本版本、同配置"永远不成立，接管永远不可用。

### 2) 界面看得见、能接管、能停掉

| 位置 | 内容 |
|---|---|
| `controlled_session_controller.dart:274/303/317` | `refreshInventory()` / `adoptRunningHost()` / `stopRunningHost()` |
| `controlled_page.dart:83/619` | 进页即盘点；`_RunningHostCard`：`PID 7856 · 端口 7812 · 启动于 2026-12-02 09:02:11` + 「接管它」「停止它」「重新检测」 |

「接管它」只在能证明**同版本同配置**（参数摘要一致）时出现：接管后界面会显示配对码，猜错就是替用户
伪造一个凭证。它走的是与宿主 `exit 3` 完全相同的判定（`_adoptAfterHeld`），不新起进程。

### 3) 孤儿判定

| 位置 | 内容 |
|---|---|
| `native/common/src/platform/host_instance_meta.cpp:112` | 记录新增 `parent_pid=<n>`（缺失 = 0 = 无绑定，旧记录照常解析） |
| `duplicate_host_probe.dart:170/276/317/499` | `HostConflictKind.orphan`、`_ownerGone`、孤儿判定排在"能不能接管"之前、`_ownersAlive` |
| `duplicate_host_probe.dart:590` | CIM 查询多取一列 `ParentProcessId` |

判据（详见 docs）：

| 情形 | 判定 |
|---|---|
| 记录有 `parent_pid`，而它不在已证实活着的集合里 | 孤儿 |
| 记录没有绑定，系统报的父进程也没了（或根本没有） | 孤儿 |
| 主人还活着 | 不是孤儿（照旧 接管 / 版本不符） |
| **查不动**（tasklist 失败 / 非 Windows） | 不断言。宁可漏判一个孤儿，也不要给出指向健康宿主的「停止它」 |

孤儿**不静默接管**：它不会随本界面退出，接管等于把同一个坑留给下一次。界面只给「停止它」。

## 验证（2026-12-02，合并后主工作区 `7af1db23`）

| 项 | 命令 | 结果 |
|---|---|---|
| 门禁 | `python tools/ci/runall.py` | **9/9 PASS** |
| 门禁自测 | `python tools/ci/runall.py --selftest` | **38/38 DETECTED** |
| dup 三数 | 同上 | dup **14444** / cap **14548** / headroom **104** / 646 files |
| 生成物 | `python protocol/codegen/gen.py --check` | 12 文件 up to date（schema_rev=22, messages=49, errors=31） |
| MSVC（`/W4 /WX` 全量） | `cmake -S native/win_media -B build -G Ninja -DNYCDESK_WIN_MEDIA=ON` | 构建 0 告警 |
| MSVC ctest | `ctest --output-on-failure` | **25/25 passed** |
| MinGW | `cmake --preset common-mingw-debug` + `cmake --build --preset` | 构建通过 |
| MinGW ctest | `ctest --test-dir build/ci/common-mingw-debug` | **58/58 passed** |
| Flutter | `flutter analyze` / `flutter test -j 1` | No issues / **540 通过、2 跳过** |
| 跨进程 e2e | `NYCDESK_HOST_E2E_EXE=… flutter test -j 1 test/host_instance_e2e_test.dart` | **5/5**（含两条父进程消失用例） |
| Go | `cd server/signaling && go vet ./... && go test ./... -race -count=1` | 全 ok（本次未改动，按规程复跑） |
| Linux（WSL 22.04） | `g++ -fsyntax-only -Wall -Wextra -Wpedantic -Werror` + 临时行为验证程序 | `gone=1 waited_ms=400` / 取消时 `cancelled_gone=0` |

**父进程消失的判据是事实而不是日志措辞**（`test/host_instance_e2e_test.dart`）：杀父进程后宿主 **exit 0**
（强杀拿不到），`host_instance-*.lock` 被删掉（强杀会留在盘上），同样参数再起一个是 `lock=acquired`
（不是 `adopted`，证明锁真的还回去了）。

## 未验证 / 已知边界

1. **"会话进行中父进程消失"没有端到端验收**：代码路径在 `host_runner.cpp:2617`，真机验证需要完整的
   SRP + TLS 客户端接进来。e2e 覆盖的是空闲宿主那一段。
2. **Linux 全目标构建与 ctest 未跑**：WSL 缺 `libva-dev`，`NYCDESK_LINUX_CAPTURE=ON` 配置不过；本机无 Docker。
   Windows 侧 `/W4 /WX` 全量构建 + 25/25 ctest 是真跑了。
3. **Android 未跑**（本次无 Kotlin/gateway 改动）。
4. **dup 余量 104（黄色）**：起始 372。下一批开工前先抽公共段，优先候选是 `controlled_page_test.dart` 与
   `session_cpu_frame_test.dart` 共有的 `testWidgets + pump + 两条 expect` 样板（60 token 块）。
   **不抬 cap。**

## 顺带修掉的旧红

`apps/desktop_ui/test/host_instance_e2e_test.dart` 在 2026-12-01（NYCD-82 把"空码 = 跳过认证"翻成
"默认拒绝"）之后**已经跑不起来**：每个宿主都 `exit 3 auth mode=refused reason=no-code-and-no-allow-unauthenticated`。
它只在给了 `NYCDESK_HOST_E2E_EXE` 时才跑，所以一直没人发现。本次补 `--require-code 310002`
（走产品默认的认证路径，而不是声明"不认证"绕过 authgate）。
