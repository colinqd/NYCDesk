# Android 端装机指南

适用：把 NYCDesk APK 装到被控端/主控端手机（首次安装与升级）。APK 由本仓库
`apps/android` 构建产出（`assembleRelease`，签名口径见仓库构建文档）。

## 标准安装（adb）

```bash
adb install -r app-release.apk     # -r = 升级时保留应用数据
```

升级用同一条命令；**不要 uninstall**（会清掉配对码、服务器列表、直连 pin 等本地身份）。

## MIUI / HyperOS（Redmi、小米）首装被拦

现象：`adb install` 报 `INSTALL_FAILED_USER_RESTRICTED`，手机上没有可见弹窗。

这是 MIUI 的安装限制（环境问题，不是应用缺陷），两种解法任选：

1. **提前打开「USB 安装」**：设置 → 我的设备 → 全部参数 → 连点「OS 版本」进开发者选项
   → 打开「USB 安装」（部分 MIUI 版本叫「USB 装机」）。开着它 `adb install` 直接通过。
2. **盯着屏幕点允许**：不开 USB 安装时，`adb install` 会在手机上弹一次确认框
   （部分版本弹窗很短甚至无提示，看起来像"没反应"）；重试同一条命令并守着屏幕点「继续安装」。

无线 adb（`_adb-tls-connect`）安装同样受以上限制；MIUI 上建议优先用 USB 线装。

## 其它常见失败

| 报错 | 原因 | 处置 |
|---|---|---|
| `INSTALL_FAILED_UPDATE_INCOMPATIBLE` | 之前装过不同签名的包 | 只能先卸载（会丢本地身份，需重新配对） |
| `INSTALL_PARSE_FAILED_NO_CERTIFICATES` | 拿到了未签名/调试错签的包 | 用仓库发布口径的 `assembleRelease` 产物 |
| 安装成功但打不开 | MIUI 后台限制 | 给应用开「后台弹出界面」「锁屏显示」权限 |

## 装好之后

- 被控端：进「被控端」页开启服务；主控端：进「主控端」页连接（见 `docs/controlled-mode.md`）。
- 配对码在宿主（桌面端）上显示；连接成功后主控端会记住配对码，重启后自动预填，不需重新配对
  （宿主上改过配对码的情况除外——重输一次即可）。
