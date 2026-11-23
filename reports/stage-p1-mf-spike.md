# P1-5 第 1 天决策门：MF 软件 H.264 编码 MFT 探针

> 日期：2026-11-23｜执行：trae｜任务书：`DOC/plan/P1-implementation-tasks.md` §P1-5（风险条款：「MF 软件 H.264 MFT 在 Win11 企业版的可用性与许可需实测确认……决策点在 P1-5 第 1 天」）
> **结论：采用 Media Foundation 软件 H.264 MFT（D6 软件编码），不启用 openh264 退路。**

---

## 1. 探针

- 源码：`build/spike/mft_probe.cpp`（一次性探针，不进产品树）
- 编译：MSVC 14.44.35207 + Windows SDK 10.0.26100.0，`/utf-8 /W4 /WX`，**零告警**
- 链接：`mfplat.lib mfuuid.lib ole32.lib`
- 动作：`MFTEnumEx` 枚举 `MFT_CATEGORY_VIDEO_ENCODER`（NV12 → H.264）→ 激活 → 配 1920×1080@30、8 Mbps → `GetInputStatus`

## 2. 原始输出

```
CoInitializeEx hr=0x00000000
MFStartup hr=0x00000000
MFTEnumEx(software) hr=0x00000000 count=1
[0] H264 Encoder MFT
    ActivateObject hr=0x00000000
    SetOutputType(H264 1080p30 8Mbps) hr=0x00000000
    SetInputType(NV12 1080p30) hr=0x00000000
    GetInputStatus hr=0x00000000 accept_data=1
MFTEnumEx(hardware) hr=0x00000000 count=3 (P2 参考)
usable_software_encoders=1
probe_rc=0
```

## 3. 判定

| 判据 | 结果 |
|---|---|
| 存在可枚举的软件 H.264 编码 MFT | ✅ 1 个（`H264 Encoder MFT`） |
| 可激活 | ✅ `ActivateObject` S_OK |
| 可配置 1080p30 / 8 Mbps | ✅ `SetOutputType` / `SetInputType` 均 S_OK |
| 可立即喂帧 | ✅ `MFT_INPUT_STATUS_ACCEPT_DATA` |
| 硬编可用（仅 P2 参考） | 3 个硬件编码器可枚举，P1 按 D6 不使用 |

## 4. 对 P1-5 实现的直接影响

1. **编码器实现路径确定**：`native/win_media/encoder_mf.cpp`，MFT 同步模式；不需要引入 openh264，SBOM 无新增许可项。
2. **像素格式**：MFT 输入为 **NV12**，捕获层输出为 **BGRA** ⇒ P1-5 必须包含 `BGRA→NV12` 转换（纯算术，放 `native/common/src/media/`，可单测，不放平台层）。
3. **同尺寸编码**：探针只验证了 1920×1080 输入/输出同尺寸；任务书 §P1-5「诚实边界」仍成立——捕获层不缩放，P1 不做编码缩放。
4. **码控**：MFT 需通过 `ICodecAPI` 设置 `CODECAPI_AVEncCommonRateControlMode`（P1 用 CBR 或质量码控，按 `EncoderConfig` 目标码率），下一步实现时验证。
5. **关键帧**：`CODECAPI_AVEncVideoForceKeyFrame` 可用性需在实现时验证；不可用时退 `MFT_MESSAGE_COMMAND_FLUSH` + 重配。

## 5. 下一步（P1-5 第 1 批交付）

1. `native/common/include/nycdesk/media/encoder.hpp`（additive v2-P1，按任务书 §P1-5 签名）。
2. `native/common/src/media/bgra_to_nv12.cpp` + 单测（奇数尺寸、stride 不对齐、越界）。
3. `native/win_media/encoder_mf.cpp`：实现 `VideoEncoder`，先跑通「读 BMP → 编码 60 帧 → 落 H.264 Annex-B」的离线验收，再接 `media_engine`。
4. 离线验收通过后，再把 `host/client` 的 `--save-frame` 换成真实媒体帧，进入 E3 判定（判据按 A2：图案/SSIM，而非 `non_black_ratio`）。
