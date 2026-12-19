// 本构建内置的 manifest 验签公钥表（桌面端，契约 §3）。
//
// **这里是桌面端唯一的信任锚位置。** 表里那把公钥对应仓库里的 `pki/manifest-pub.pem`；
// 签名私钥永不进仓库（离线签发机，见 `pki/README.md`）。
//
// 轮换规则：新 key_id 进下一版客户端的公钥表，旧 key 的作废线写进 [kProductionRevoked]。
// 两者只随客户端版本更新：v1 不联网取公钥（契约 §9：客户端还没有可信通道，从网络拉公钥是循环论证）。
//
// 空表不是"回退到开发值"的入口：没有内置公钥的构建拒绝一切签名 manifest，
// 界面必须明确报"本构建验不了"（见 manifest_trust.dart 的 noKeyring）。
//
// 开发信任值不在这里：见 dev_trust.dart（生产构建里 RuntimeMode 判据恒为 false）。

import 'dart:typed_data';

import 'manifest_trust.dart';

/// 一条内置公钥：`key_id → SPKI DER（hex）`。
class BuiltinKey {
  const BuiltinKey(this.keyId, this.spkiHex);

  final String keyId;
  final String spkiHex;
}

/// 随版本发布的验签公钥。空 = 本构建不信任任何签名 manifest。
///
/// `nycd-prod-2026b`：2026-12-19 生成的生产 manifest 签名密钥（指纹 `4f897f560fb8bba4`）。
/// 上一把 `nycd-prod-2026a` 的私钥已在开发机上丢失，无法再签发——它**不留在表里**：
/// 留一把签不出新文档、只能验证旧文档的公钥等于多一条没人能轮换的信任路径。
const List<BuiltinKey> kProductionKeys = <BuiltinKey>[
  BuiltinKey(
    'nycd-prod-2026b',
    // 91 字节 P-256 SPKI DER（与 pki/manifest-pub.pem 逐字节一致）。
    '3059301306072a8648ce3d020106082a8648ce3d0301070342000420b785'
        '9cdefc3a81b5570080f29bcff5f1643abdb42e2fcf865893f446400b0e1c'
        'a895c05f64dec348832cc5d426dfc2f32322d62a5a7d650ac44b7b2afe9b23',
  ),
];

/// 随版本发布的作废表：`key_id → 从哪个内容版本起作废`。
///
/// 当前为空：唯一一把旧 key（`nycd-prod-2026a`）已从表里删除，作废线对不在表里的
/// key_id 没有意义（匹配不到就是 `unknownKey`）。真正需要这条表的时候是
/// "旧 key 仍被本版本信任、但它的新文档不许再被接受"——那才要写版本线。
const Map<String, int> kProductionRevoked = <String, int>{};

/// 构造内置公钥表。
ManifestKeySet builtinKeySet() {
  final List<ManifestKey> keys = <ManifestKey>[];
  for (final BuiltinKey entry in kProductionKeys) {
    final Uint8List? spki = hexToBytes(entry.spkiHex);
    if (spki == null) {
      throw ManifestTrustException(
          ManifestFailure.malformed, '内置公钥 ${entry.keyId} 的 spki_hex 不是 hex');
    }
    keys.add(ManifestKey(entry.keyId, spki));
  }
  return ManifestKeySet(keys, kProductionRevoked);
}
