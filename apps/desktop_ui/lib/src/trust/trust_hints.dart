// 界面错误文案的「怎么解决」那一半。
//
// 用户 2026-12-18 定的纪律：错误提示不能只说问题，必须带处置动作。
// 这里把 manifest 的十种失败各自映射成一句可执行的处置——它们的处理方式完全不同
// （重签 / 校对时间 / 递增版本 / 升级客户端），复制粘贴同一句"请检查配置"等于没说。
//
// 分类口径与 `docs/pin-manifest.md` §7、Go `pinmanifest`、Kotlin `ManifestTrust` 逐条一致：
// 文案可以本地化，分类不能各写一套。

import 'manifest_trust.dart';

/// 一种验签失败该怎么处理。返回一句以「处置：」开头的中文。
String manifestRemedy(ManifestFailure failure) {
  switch (failure) {
    case ManifestFailure.malformed:
      return '处置：按 pki/manifest.json 的字段表重新签发（未知字段一律删除），不要手改已签名的 JSON。';
    case ManifestFailure.unsigned:
      return '处置：让运维用仓库的 manifesttool sign 签发后再下发；未签名的配置只能当地址建议，不能当身份。';
    case ManifestFailure.unknownKey:
      return '处置：这份 manifest 用的 key_id 本构建不认识——升级客户端到内置该 key 的版本，或让运维用本构建内置的 key_id 重签。';
    case ManifestFailure.keyRevoked:
      return '处置：该 key 从这一版本起已作废——让运维换新 key_id 重签，version 不得低于作废线。';
    case ManifestFailure.badSignature:
      return '处置：文件被改过或与内置公钥不配对——让运维用私钥重新签发，导入时选 pki/manifest.json 原件。';
    case ManifestFailure.window:
      return '处置：先校对本机时间，并核对 manifest 的 valid_from / valid_until；'
          '若确实过期，让运维重签并把 valid_until 往后推。';
    case ManifestFailure.rollback:
      return '处置：下发的版本比本机已接受的更旧——让运维重签时递增 version。';
    case ManifestFailure.noVerifiedManifest:
      return '处置：导入运维签发的 pki/manifest.json（设置 → 安全与身份 → 导入 manifest），'
          '或把签名后的 endpoint.json 放到 %PROGRAMDATA%\\nycdesk\\ 后重开本页。';
    case ManifestFailure.noKeyring:
      return '处置：本构建没有内置验签公钥，导入任何文件都无法建立信任——只能换一份内置了公钥的正式构建。';
    case ManifestFailure.verifierUnavailable:
      return '处置：原生 DLL 缺少验签原语（ABI < v1.11 或 DLL 缺失），本机无法验证签名——'
          '重装随包的 nycdesk_ffi.dll 或升级客户端。';
  }
}
