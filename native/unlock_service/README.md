# native/unlock_service —— SYSTEM 助手服务（远程解锁阶段 1）

一个 Windows 服务（`NYCDeskInput`，`SERVICE_WIN32_OWN_PROCESS`）+ 一条本机命名管道 +
三个命令（`ping` / `inject_key` / `inject_mouse`）。它是「远端在锁屏/登录界面上输入」这条
能力的执行端：登录界面在 Winlogon 安全桌面上，只有 SYSTEM 权限的进程才能 `OpenInputDesktop`
+ `SetThreadDesktop` 之后把输入送上去。

当前交付到**阶段 1**：管道、认证、注入链路与安装/卸载全部就位，并用会话内实例验到
「目标窗口确实收到按键与点击」。安全桌面（锁屏）与跨会话投递是阶段 2，见文末。

## 组成

| 文件 | 作用 |
|---|---|
| `src/protocol.cpp` | 定长头（20B）+ 载荷 + HMAC-SHA256 尾的消息编解码；严格拒绝截断/尾随/超长/错版本 |
| `src/control.cpp` | 控制命令解析 + `sc.exe` 安装计划（install/uninstall/start/stop/query） |
| `src/client.cpp` | 宿主侧 `UnlockClient`（结论分类）与服务端 `RequestHandler`（重放守卫、修饰键状态） |
| `src/keyfile.cpp` | 会话密钥文件（原子写 + 收窄 DACL；**密钥永不上管道**） |
| `src/pipe_win.cpp` | 命名管道实例（ACL）+ 客户端令牌校验 + 带截止时间的读写 |
| `src/inject_win.cpp` | `OpenInputDesktop` + `SetThreadDesktop` + `SendInput` |
| `src/service_win.cpp` | SCM 状态机、管道循环、每条连接的身份校验与请求分发 |
| `src/service_main.cpp` / `src/ctl_main.cpp` | 两个 exe 的入口（服务/控制 与 宿主侧客户端） |
| `scripts/*.cmd` | 管理员用的安装/卸载入口（只转调 exe，参数只有一份） |

## 用法

```
# 安装（管理员；服务名 NYCDeskInput，自启 + 三次退避重启）
scripts\install-service.cmd

# 前台调试（不需要管理员；在**当前会话**里注入，阶段 1 的验证方式）
nycdesk_unlock_service.exe serve --console

# 宿主侧：先为本会话生成密钥，再打命令
nycdesk_unlock_ctl.exe keygen
nycdesk_unlock_ctl.exe ping
nycdesk_unlock_ctl.exe key 30 down
nycdesk_unlock_ctl.exe key 30 up
nycdesk_unlock_ctl.exe mouse move 5000 5000
nycdesk_unlock_ctl.exe mouse button left down 5000 5000
nycdesk_unlock_ctl.exe mouse button left up 5000 5000
```

退出码：`0` 成功 / `2` 用法错误 / `3` 服务不可达 / `4` 认证失败 / `5` 请求被拒 / `6` 响应非法。
认证失败与「服务不可达」必须是两个码：前者重试一万次也不会变对。

## 三条安全边界（都写进了代码与用例）

1. **密钥不经过管道**：宿主每会话用 CSPRNG 生成 32 字节，经 `crypto::WriteFileAtomically`
   落盘（DACL = 所有者 + SYSTEM），服务每次连接时读。管道上只有 HMAC 结果。
2. **先认人再谈消息**：管道 ACL 只放行 SYSTEM / Administrators / 目标会话用户；
   连接建立后再按令牌确认会话号、SID 与完整性级别（≥ Medium）。
3. **单调序号**：每条请求自增，服务端按连接维护最大值；重放的合法帧一律拒。

## 已知边界（阶段 2 的工作）

- **跨会话**：服务跑在会话 0，用户桌面在会话 1。阶段 1 只服务「与自身同一会话」的连接；
  跨会话注入会**明确返回 `UnsupportedDesktop`**，不会假装成功（`service_win.cpp` 的
  `SessionGuardSink`）。阶段 2 需要会话内助手（`WTSQueryUserToken` + `CreateProcessAsUser`）。
- **安全桌面**：`OpenInputDesktop` 已经返回访问掩码 `0x000F01FF` 的句柄并 `SetThreadDesktop`
  ——锁屏时它会拿到 Winlogon 桌面，这就是阶段 2 的入口动作；`BitBlt` 抓该桌面同属阶段 2。
- **文本**：本阶段只有 `inject_key`/`inject_mouse`。锁屏密码要逐字符进 `WM_CHAR`，
  需要一条 `inject_text`（`KEYEVENTF_UNICODE`，实现已在 `win_media/input_win.cpp`），列入阶段 2。
- **多屏坐标**：`inject_mouse` 按整块虚拟桌面归一（单屏正确）。多屏要接 `DisplayMap`
  的两步换算，与 `session.input` 的 `display_id` 一起做。
- **前置设计文档冲突**：`docs/service-ipc-preprint.md`（E9 预研稿，未冻结）写的是
  「服务不代为注入」。远程解锁的登录界面没有用户态代理可代劳，本交付按任务书改为
  服务在活动桌面上注入；该文档需要随评审更新，本次未改文档。
