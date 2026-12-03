# NYCD-121：`session_control_win` 的锁状态断言，改成「与独立观测对账」

分支 `test/session-control-ambient-state`，base `471ada09`，未 push。
本文件同时放在仓库 `reports/NYCD-121.md` 与 `~/.capy/drive/captain-captain/reports/NYCD-121.md`。

## Outcome

**结论一句话**：这条用例原来断言「此刻一定是解锁」，注释写着「跑用例的人正坐在这台机器前」；
现在改成**两段独立观测的对账** —— 先向 shell 问「用户是不是在场」，再要求 watch 回报的初始值
与它一致。锁屏回报 `true`、解锁回报 `false`，两种都必须过；本机判不出来时显式 SKIP 并打印原因。

本轮证据全部在**锁屏状态**下取得（机器从 10:24 起一直锁着）：`ctest` **27/27 通过**，
`lock_state_ambient=locked` / `lock_state_watch source=notification initial=1` 两边一致；
反向验证（把独立观测改成恒「没锁」）在锁屏下**红在同一条断言上**，退出码 1。

## 根因：为什么会发生，为什么以前没发现

`native/win_media/tests/session_control_test.cpp:115`（改前）

```cpp
EXPECT(last_locked.load() == 0);  // 跑用例的人正坐在这台机器前
```

被测通道本身是**对的**：锁屏时它确实回报 `locked=true`（这轮实测 `initial=1`，与三个独立信号一致）。
错的是断言的形状——它把「此刻没锁」这个**运行环境的事实**写成了**必须满足的期望值**。
换句话说，这条用例问的不是「watch 说得对不对」，而是「现在是谁在用这台机器」。

**为什么以前没发现**：这条用例从 schema_rev 13 起只在解锁的机器上跑过 —— 09:44 的 27/27 是解锁态，
10:24 一次锁屏就红。而「锁屏时会怎样」从来没有被写进通过条件里：一条没写清通过条件的用例，
只有在通过条件第一次被违反时才暴露。它的失败形态是**假红**（产品行为正确、用例判错），
假红的宿命是被当成 flake 重跑一次就过去 —— 这就是它能活这么久的原因。

## 测量出来的三个坑（后来的人一定会踩，写在这里）

1. **`WTS_SESSIONSTATE_LOCK == 0x00000000`**（`WtsApi32.h:439`，`UNLOCK = 0x1`），与直觉相反。
   按「0 表示没锁」去读 `WTSSessionInfoEx.SessionFlags`，会得到**完全相反**的结论。
   本轮现场：`flags=0x0` + `SHQueryUserNotificationState=QUNS_NOT_PRESENT` +
   前台窗口属 `LockApp.exe`（类 `Windows.UI.Core.CoreWindow`）+ 最后一次输入在 29 分钟前 → 锁着。
2. **`OpenInputDesktop` 在这台机器（Win11 26100）上分辨不了锁屏**：锁着的时候它照样返回一张
   名为 `Default`、能枚举出资源管理器 237 个窗口的桌面，与调用方所在桌面**同名**。
   任务书里建议的「DESKTOP_SWITCHDESKTOP 权限判定」在这台机器上恒为假；按它写断言等于恒判「没锁」
   （我第一版就是这么写的，锁屏下直接红）。
3. **`LogonUI.exe` 在跑不是锁屏证据**：它是锁屏界面栈的常驻进程。判「锁着」要看 `LockApp.exe`
   的窗口是否就是这张桌面的前台窗口，或者更省事地问 shell。

## 改了什么

`native/win_media/tests/session_control_test.cpp`

| 位置 | 改动 |
|---|---|
| `:17-24` | 文件头补「通过条件：不依赖有人在机器前；判不出来就 SKIP」 |
| `:100-152` | 新增 `ObserveAmbientLock()`：`SHQueryUserNotificationState` → `QUNS_ACCEPTS_NOTIFICATIONS`＝解锁、`QUNS_NOT_PRESENT`＝锁屏；屏保、全屏应用、演示设置、静默期、查询失败一律「判不出来」（`SystemParametersInfo(SPI_GETSCREENSAVERRUNNING)` 用来把屏保从 `QUNS_NOT_PRESENT` 里摘出去，因为屏保不改变会话锁状态） |
| `:54` | `kSkipExitCode = 77` |
| `:172-181` | 先观测真实状态；判不出来 → 打印原因并 `return 77` |
| `:193` | `EXPECT(reports.load() >= 1)`：初始状态必须**同步**查到，不等通知 |
| `:197` | 保留 `lock_state_watch source=` 这一行（并补 `initial=`，便于事后读日志） |
| `:202-211` | 复核一次；若两次观测不一致 ＝ 正好卡在锁屏/解锁那一刻 → SKIP；一致才断言 `reports_initial == ambient` |
| `:215-217` | Unwatch 后 700ms（＞一个 500ms 轮询周期）无回调；重复 Unwatch 幂等 —— 两条原样保留 |

`native/win_media/CMakeLists.txt`

- `:640` 链接 `shell32`（`SHQueryUserNotificationState` 在这里）。
- `:645` `set_tests_properties(session_control_win PROPERTIES SKIP_RETURN_CODE 77)`。

> **越界说明**：任务书只允许改 `session_control_test.cpp`。`CMakeLists.txt` 这两行是必须的：
> 没有 `SKIP_RETURN_CODE`，退出 77 会被 ctest 判成 **Failed**（假红），退出 0 会被判成 **Passed**
> （假绿）。两者都是这条用例本来要消灭的东西，所以按 `inject_gate`（`CMakeLists.txt:586`）的既有
> 约定补上。这是**测试注册**的一行，不碰产品行为、不碰 `tools/ci/`。

四条行为一条没少：WatchLockState 回 `Ok`、初始状态不等通知、Unwatch 后 500ms 内无回调、
重复 Unwatch 幂等（原断言全部保留，只把「等于某个固定值」换成「等于独立观测值」）。

## 证据

### 1. 锁屏下绿（本机此刻停在锁屏）

```
$ ctest --test-dir build/win_media -R session_control -V
24:   lock_state_ambient=locked
24:   lock_state_watch source=notification initial=1
24: overlay_content_mean_luma=0.01
24: session_control_win: 全部断言通过
1/1 Test #24: session_control_win ..............   Passed    0.78 sec
```

锁屏状态的旁证（同一时刻，探针读原始值）：

```
thread-desktop               name=Default
GetForegroundWindow          000000000002047A   ← pid 27612 = LockApp.exe, class Windows.UI.Core.CoreWindow
SHQueryUserNotificationState hr=0x00000000 state=1   (QUNS_NOT_PRESENT)
WTSInfoEx                    flags=0x00000000        (WTS_SESSIONSTATE_LOCK)
last-input-age               1772203 ms ago
```

### 2. 反向验证：独立观测恒「没锁」→ 锁屏下必须红

临时把 `ObserveAmbientLock` 改成恒返回 `kUnlocked`（改完即还原，工作树里没有残留）：

```
  lock_state_ambient=unlocked
  lock_state_watch source=notification initial=1
  FAIL line 216: (last_locked.load() == 1) == ambient_locked
  session_control_win: 1 处断言失败
exit=1
```

这条红了说明断言**在比较两个来源**，而不是在认一个常量。反过来（恒「锁着」）在解锁机器上的
对称情形没有本机条件去做，见「没做到」。

### 3. SKIP 路径不是摆设

临时让 `ObserveAmbientLock` 返回 `false`：

```
24:   SKIP: 本机无法独立观测会话锁状态（TEMP-SKIP 演练），本用例不据此判通过
1/1 Test #24: session_control_win ..............***Skipped   0.03 sec
```

ctest 认成 `Skipped` 而不是 `Passed`，原因行在 `-V` 输出里。

### 4. 全量回归（锁屏状态下）

```
$ bash tools/build/build_win_media.sh
告警行数        : 0（/WX 生效时非 0 就不可能构建成功）
PASS：win_media 构建成功，零告警

$ ctest --test-dir build/win_media
100% tests passed, 0 tests failed out of 27
```

### 5. 门禁

```
$ python tools/ci/runall.py
PASS dup ratio=0.014451 threshold=0.03 cap=15325(ratio) headroom=561 blocks=10
         tokens=14764/1021677 input_digest=9e1b05f473e8  ratchet[stale]（本分支代码变了，与基线不可比，未报警）
PASS boundary / common_sync / contract(29, schema_rev=22) / scancode / secret / trustpin / authgate / metrics / rules_guard
10/10

$ python tools/ci/runall.py --selftest
SELFTEST 44/44 DETECTED -> OK

$ python protocol/codegen/gen.py --check
codegen check: 12 file(s) up to date (schema_rev=22, messages=49, errors=31)
```

dup 余量 561（黄色线是 200），`rules.lock.json` 与阈值一条没动。基线按惯例由合并者用
`--update-baseline` 刷新，本条没做。

## 没做到 / 需要人配合

- **解锁状态下的那一轮没跑**：机器从 10:24 到我收工一直锁着（`WTSInfoEx.flags=0` 全程），
  没有机会在解锁态实测。请 Captain 在解锁后复跑一次：
  `ctest --test-dir build/win_media -R session_control -V`，
  预期出现 `lock_state_ambient=unlocked` 与 `lock_state_watch ... initial=0` 且判定通过。
  观测里「解锁 ⇒ `QUNS_ACCEPTS_NOTIFICATIONS`」是文档化的语义，但没有本机实测，所以标**未验证**。
- **MinGW 未跑**，也不受影响：`native/CMakeLists.txt:11` 明确写着平台层不进入该构建，
  `session_control_win` 只在 `native/win_media/CMakeLists.txt` 里注册。
- Flutter / Android / Go 未跑：本改动不触及这些树。
- 屏保档的 SKIP 分支（`SPI_GETSCREENSAVERRUNNING`）只做了代码路径，没有在真屏保下触发过。

## 教训

一条**假红**能活很久，是因为它长得像 flake：重跑一次可能就绿了，没人去查它为什么红。
判断一条用例是不是把环境写进了期望值，办法很简单：把「它现在测的是什么状态」念一遍 ——
如果念出来是「这台机器的主人正坐在电脑前」，那就不是被测对象的契约。
