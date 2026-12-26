# pki/deploy —— 部署信任物料（随包文件）

## signaling-ca.pem

信令服务器的**签发 CA 证书**（公钥物料，公开物）。来源与验证（2026-12-26，NYCD-431 增量）：

- 从生产信令（100.27.204.28:8443）TLS 握手链提取（`openssl s_client -showcerts`）；
- SPKI SHA-256 = `b4dda2d562468a1ef4bace50bd49b6cc7d7bcafc5aa009c22d6512cd683d5d9f`，
  与 `pki/manifest.json`（签名 manifest，key_id=nycd-prod-2026b）里钉的 pin **逐位一致**——
  manifest 是信任锚，这份文件只是把「锚是谁」的公钥物料随包带上。

**为什么随包**（NYCD-428 现场证据）：Schannel 手动校验模式（SCH_CRED_MANUAL_CRED_VALIDATION）
**不缓存**握手时对端出示的中间证书——全新 Win10 1809 机器上「本机 CA 库恰好有签发者」不成立。
客户端降级顺序（native/win_media/tls_schannel.cpp `FindIssuerFromFallbackSources`）：

1. 对端出示链（0x5F/0x75，Win11 正常路径）；
2. **随包 signaling-ca.pem**（本文件；模块 exe/dll 旁）；
3. 本机证书库（CurrentUser\CA → LocalMachine\CA → CurrentUser\ROOT，兜底）；
4. 都没有 → TLS_CHAIN_INCOMPLETE（fail-closed，绝不退回叶子校验）。

随包文件只是「提示」：能不能当签发者要过验签（`CryptVerifyCertificateSignatureEx`），
是不是预期身份仍由 pin 常量时间比较裁决——文件被换最多导致 PinMismatch，不可能假接受。

## 交付与轮换

- **打包**：把本文件拷到客户端/桌面交付目录里 `nycdesk_client.exe` / `nycdesk_ffi.dll` 旁边，
  文件名保持 `signaling-ca.pem`。
- **换 CA 时**：本文件与 `pki/manifest.json` 里的 pin 必须同一次部署一起换——只换一边，
  1809 客户端会在「随包 CA 验签通过但 pin 不符」上报 TLS_PIN_MISMATCH（真实身份会在
  日志里给出，不是静默降级）。
- CLI 验证一行（对这份文件）：
  `openssl x509 -in pki/deploy/signaling-ca.pem -pubkey -noout | openssl pkey -pubin -outform DER | openssl sha256`
  输出必须等于 manifest 里的 pin。
