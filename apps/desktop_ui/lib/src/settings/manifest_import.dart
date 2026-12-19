// 「导入 manifest 文件并当场验签」。
//
// 为什么单独一层：验签本身在 manifest_trust.dart（契约实现），这里只负责
// 「读文件 → 验签 → 给出人能看懂的原因 → 验过了才落盘」这条流程。
// 关键点：**失败必须带原因**。只显示"导入失败"会让运维去猜是路径错了、文件坏了、
// 还是签名不匹配——而这三件事的处置完全不同（改路径 / 重新导出 / 查密钥与时钟）。

import 'dart:io';

import '../trust/manifest_trust.dart';
import '../trust/trust_hints.dart';

/// 一次导入验签的结果。
class ManifestInspection {
  const ManifestInspection({
    this.verified,
    this.failure,
    this.detail,
    this.keyringEmpty = false,
  });

  final VerifiedManifest? verified;
  final ManifestFailure? failure;

  /// 具体原因（来自 [ManifestTrustException.detail]），原样显示。
  final String? detail;

  /// 本构建没有内置验签公钥：此时任何签名都不可能通过，必须单独说清。
  final bool keyringEmpty;

  bool get ok => verified != null;

  /// 界面主文案：失败时是「分类：细节」。
  String get summary {
    if (verified != null) {
      return '验签通过 · 版本=${verified!.version} · key_id=${verified!.keyId}';
    }
    final ManifestFailure? kind = failure;
    if (kind == null) {
      return '验签失败';
    }
    final String reason = detail == null || detail!.isEmpty ? '' : '：$detail';
    return '${kind.label}$reason';
  }

  /// 失败时补一句「所以现在不能导入」+「怎么解决」，避免用户以为文件已经生效。
  ///
  /// 处置动作来自 [manifestRemedy]，按失败分类给不同的一句：签名不对、时间过期、
  /// 本机没验签能力，这三件事的处理方式互不相通。
  String? get hint {
    if (verified != null) {
      return null;
    }
    if (keyringEmpty) {
      return '本构建没有内置 manifest 验签公钥，任何签名都无法验证（发版时填入 trust_keys.dart）；'
          '文件未导入。${manifestRemedy(ManifestFailure.noKeyring)}';
    }
    final ManifestFailure? kind = failure;
    if (kind == null) {
      return '文件未导入，当前生效的仍然是原来那份身份。';
    }
    return '文件未导入，当前生效的仍然是原来那份身份。${manifestRemedy(kind)}';
  }
}

/// 对一份 manifest 文本做完整验签（含时间窗、作废线、回滚线不在这里——那是 resolveTrust 的事）。
ManifestInspection inspectManifestText({
  required String text,
  required ManifestKeySet keys,
  required EcdsaVerifier verifier,
  required DateTime now,
}) {
  final bool empty = keys.length == 0;
  try {
    final VerifiedManifest verified = verifyManifest(text, keys, verifier, now);
    return ManifestInspection(verified: verified, keyringEmpty: empty);
  } on ManifestTrustException catch (error) {
    return ManifestInspection(failure: error.failure, detail: error.detail, keyringEmpty: empty);
  }
}

/// 读一个文件并验签。文件不存在/不可读也给出原因，不抛给界面。
Future<ManifestInspection> inspectManifestFile({
  required String path,
  required ManifestKeySet keys,
  required EcdsaVerifier verifier,
  required DateTime now,
}) async {
  final File file = File(path.trim());
  if (path.trim().isEmpty) {
    return const ManifestInspection(
      failure: ManifestFailure.malformed,
      detail: '没有给出文件路径',
    );
  }
  if (!await file.exists()) {
    return ManifestInspection(
      failure: ManifestFailure.malformed,
      detail: '文件不存在：${file.path}',
    );
  }
  final String text;
  try {
    text = await file.readAsString();
  } on FileSystemException catch (error) {
    return ManifestInspection(
      failure: ManifestFailure.malformed,
      detail: '读取失败：${error.osError?.message ?? error.message}',
    );
  }
  return inspectManifestText(text: text, keys: keys, verifier: verifier, now: now);
}

/// 验签通过后把文件复制到运维下发的位置（`%PROGRAMDATA%\nycdesk\endpoint.json`）。
///
/// 只在 [ManifestInspection.ok] 时调用；写入失败（常见原因：普通用户对 PROGRAMDATA
/// 没有写权限）必须如实报出来——"导入成功"但文件没落地是最坏的一种提示。
Future<String?> importVerifiedManifest({
  required String sourcePath,
  required String destinationPath,
}) async {
  final File source = File(sourcePath.trim());
  final File destination = File(destinationPath);
  try {
    await destination.parent.create(recursive: true);
    await source.copy(destination.path);
    return null;
  } on FileSystemException catch (error) {
    return '写入 ${destination.path} 失败：${error.osError?.message ?? error.message}'
        '（该目录需要管理员权限）';
  }
}
