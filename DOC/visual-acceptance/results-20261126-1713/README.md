# V-D-06 采集会话（2026-11-26 17:08–17:12）

一次会话内 fit → 铺满 → 1:1 → 适应窗口，每档一张。目的：验收「切回 fit 时画面与第一张位置尺寸一致（±2px）」。

## 两次尝试，第一次失败但值得留着

| 文件前缀 | 时刻 | 结果 |
|---|---|---|
| `V-D-06-20261126-*` | 17:08–17:09 | **失败**：只拍到第一张 `1-fit.png` 之后三次都报「截图里找不到黑背板」 |
| `V-D-06-*` | 17:11–17:12 | 成功：四张齐全 |

失败原因不是脚本写错，而是**会话已经结束**：桌面壳的常驻会话有 15 秒接收预算
（`FfiPairingGateway.timeout` = 15s → `nycdesk_ffi.cpp:342` 的 `receive_sec`），
`V-D-06-20261126-app.err` 里那句 `client: 到达接收时长上限（已收 460 帧）` 就是它；
17:09 的窗口截图拍到的是会话结束后的连接页（白底表单），所以「找不到黑背板」。

第一次的做法是「bash 起 host+app → 四次独立调用 python 点击/截图」，光解释器与 ffmpeg 启动就吃掉预算；
改成 `drive_switch.py` **单进程**连拍四张（约 7 秒跑完）后一次成功。这条经验写进了
`results-20261126-1113/REPORT.md` §V-D-06。

## 成功那次的文件

| 文件 | 内容 |
|---|---|
| `img/V-D-06-{1-fit,2-fill,3-actual,4-fit-again}.png` | 四张整窗截图（1256×979，客户区 1240×940，含标题栏） |
| `measure-v2/*.json` | 每张的 `measure_frame.py`（判据 v2）原始输出 |
| `vd06-compare.txt` | 第 1 张与第 4 张的逐项差值（背板 + 四角块 + 中心块，最大 0px） |
| `V-D-06-switch.txt` | 每次点击的客户区坐标，以及当场从截图里找到的工具条文字块坐标 |
| `V-D-06-{host.log,app.out,app.err}` | host / 客户端日志（`video_rx frames=... fps=30.x` 证明画面在跑） |

复现：

```bash
cd DOC/visual-acceptance/results-20261126-1713
bash ../collect_switch.sh V-D-06 ../results-20261126-1113/stimulus-16x10.bmp 47881
```
