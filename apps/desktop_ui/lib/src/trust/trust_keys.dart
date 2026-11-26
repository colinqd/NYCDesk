// 本构建内置的 manifest 验签公钥表（桌面端，契约 §3）。
//
// **这里是桌面端唯一的信任锚位置。** 生产签名密钥就位前它是空的——空表的意思是
// "本构建不接受任何签名 manifest"，于是客户端在没有运维下发 manifest 时明确拒绝连接，
// 而不是拿一个编译进来的 pin 连上去（W1.5 之前的做法）。
//
// 发版时把生产的 P-256 公钥 SPKI（91 字节 hex）填进 [kProductionKeys]，
// 并把作废线写进 [kProductionRevoked]。两者只随客户端版本更新：v1 不联网取公钥
// （契约 §9：客户端还没有可信通道，从网络拉公钥是循环论证）。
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
const List<BuiltinKey> kProductionKeys = <BuiltinKey>[];

/// 随版本发布的作废表：`key_id → 从哪个内容版本起作废`。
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
