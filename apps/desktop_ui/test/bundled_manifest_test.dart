// 随包内置的签名 manifest：公钥、asset 与仓库产物三者必须自洽。
//
// 三个会安静失败的点（Android 的 BundledManifestTest 同口径）：
//   1. `kProductionKeys` 里的 hex 拼错一位 → 验签永远失败，界面只会说"没有可信身份"；
//   2. manifest 过期 / 地址或 pin 不对 → 连接落到别的服务器或 TLS_PIN_MISMATCH；
//   3. 重签了 `pki/manifest.json` 却忘了换 asset → 新旧两份身份。
//
// 真实签名数学走原生 DLL（Dart 没有 P-256）；没设 `NYCDESK_FFI_DLL` 时那一组如实跳过。
import 'dart:convert';
import 'dart:io';
import 'dart:typed_data';

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/ffi.dart';
import 'package:nycdesk_desktop_ui/src/endpoint/endpoint_config.dart';
import 'package:nycdesk_desktop_ui/src/trust/bundled_manifest.dart';
import 'package:nycdesk_desktop_ui/src/settings/manifest_import.dart';
import 'package:nycdesk_desktop_ui/src/trust/dev_trust.dart';
import 'package:nycdesk_desktop_ui/src/trust/manifest_trust.dart';
import 'package:nycdesk_desktop_ui/src/trust/trust_keys.dart';

/// 仓库根的 `pki/`（app 侧工作目录是 apps/desktop_ui）。
final Directory _pkiDir = () {
  for (final String candidate in <String>['../../pki', '../pki', '../../../pki']) {
    if (File('$candidate/manifest.json').existsSync()) {
      return Directory(candidate);
    }
  }
  throw StateError('找不到仓库里的 pki/manifest.json');
}();

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();

  test('内置公钥：恰好一把、key_id 与 pki/README 一致、91 字节 SPKI', () {
    final ManifestKeySet keys = builtinKeySet();
    expect(keys.length, 1, reason: '多一把就多一条没人守着的信任路径');
    final ManifestKey? key = keys.lookup('nycd-prod-2026b');
    expect(key, isNotNull, reason: 'key_id 必须是 pki/README.md 里那个');
    final Uint8List spki = key!.spki;
    expect(spki.length, 91, reason: 'P-256 SPKI DER 是 91 字节');
    expect(spki[0], 0x30, reason: 'DER SEQUENCE 头');
    expect(keys.revokedAt('nycd-prod-2026b'), isNull);
  });

  test('内置 hex 与 pki/manifest-pub.pem 是同一把公钥（防抄写错误全绿）', () {
    final String pem = File('test/support/manifest_pub.pem').readAsStringSync();
    expect(File('${_pkiDir.path}/manifest-pub.pem').readAsStringSync(), pem,
        reason: '测试夹具与仓库产物分叉：夹具必须就是 pki/ 里那一份');
    final Uint8List spki = _spkiFromPem(pem);
    expect(spki, builtinKeySet().lookup('nycd-prod-2026b')!.spki,
        reason: 'trust_keys.dart 的 hex 拼错一位时，内置公钥就永远验不过');
  });

  test('随包 asset 与仓库 pki/manifest.json 逐字节相同', () {
    final String repo = File('${_pkiDir.path}/manifest.json').readAsStringSync();
    final String asset = File('assets/manifest/endpoint.manifest.json').readAsStringSync();
    expect(asset, repo, reason: '重签后忘了换 asset，客户端会带着旧身份发版');
  });

  test('asset 描述的是生产端点：100.27.204.28:8443 + CA pin，且没有 session_pins', () {
    final String asset = File('assets/manifest/endpoint.manifest.json').readAsStringSync();
    final EndpointDocument doc = parseEndpointDocument(asset);
    expect(doc.version, 20261219);
    expect(doc.signingKeyId, 'nycd-prod-2026b');
    final EndpointSpec spec = doc.endpoints.first;
    expect(spec.host, '100.27.204.28');
    expect(spec.port, 8443);
    expect(spec.pins, <String>[
      'b4dda2d562468a1ef4bace50bd49b6cc7d7bcafc5aa009c22d6512cd683d5d9f',
    ]);
    expect(spec.sessionPins, isEmpty,
        reason: '宿主会话证书是进程内自签，不能写进 manifest');
  });

  test('rootBundle 真的能读到 asset（打包漏了它要在测试里红，而不是上线后红）', () async {
    final String? bundled = await loadBundledManifest();
    expect(bundled, isNotNull);
    expect(bundled, File('assets/manifest/endpoint.manifest.json').readAsStringSync());
  });

  group('内置 manifest 与 devtrust 的优先级（人审 F1）', _devTrustPriorityTests);

  test('真实 DLL 验签随包 manifest（需要 NYCDESK_FFI_DLL）', () {
    final String? dllPath = Platform.environment['NYCDESK_FFI_DLL'];
    if (dllPath == null || !File(dllPath).existsSync()) {
      markTestSkipped('未设置 NYCDESK_FFI_DLL（本机没有构建好的 DLL），本组用例未执行');
      return;
    }
    final NycdeskFfi ffi = NycdeskFfi.open(dllPath);
    expect(ffi.supportsManifestVerify, isTrue);
    final String manifest = File('assets/manifest/endpoint.manifest.json').readAsStringSync();
    final VerifiedManifest verified = verifyManifest(
      manifest,
      builtinKeySet(),
      _DllVerifier(ffi),
      DateTime.utc(2026, 12, 19),
    );
    expect(verified.keyId, 'nycd-prod-2026b');
    expect(verified.version, 20261219);

    // 反例：改掉签名的最后一个字节 → 必须判"签名不对"，而不是"无法验签"或"通过"。
    final Map<String, Object?> json =
        jsonDecode(manifest) as Map<String, Object?>;
    final String signature = json['signature']! as String;
    json['signature'] =
        signature.substring(0, signature.length - 2) + (signature.endsWith('00') ? '01' : '00');
    expect(
      () => verifyManifest(jsonEncode(json), builtinKeySet(), _DllVerifier(ffi),
          DateTime.utc(2026, 12, 19)),
      throwsA(isA<ManifestTrustException>()
          .having((ManifestTrustException e) => e.failure, 'failure', ManifestFailure.badSignature)),
    );
  });

  test('设置页「导入并验签」的整条路径：真验签 + 真落盘（需要 NYCDESK_FFI_DLL）', () async {
    final String? dllPath = Platform.environment['NYCDESK_FFI_DLL'];
    if (dllPath == null || !File(dllPath).existsSync()) {
      markTestSkipped('未设置 NYCDESK_FFI_DLL（本机没有构建好的 DLL），本组用例未执行');
      return;
    }
    final NycdeskFfi ffi = NycdeskFfi.open(dllPath);
    // 与 settings_page._inspectManifest 完全同一条：文件 → builtinKeySet() → 原生验签 → 落盘。
    final ManifestInspection inspection = await inspectManifestFile(
      path: '${_pkiDir.path}/manifest.json',
      keys: builtinKeySet(),
      verifier: _DllVerifier(ffi),
      now: DateTime.utc(2026, 12, 19),
    );
    expect(inspection.ok, isTrue, reason: inspection.summary);
    expect(inspection.keyringEmpty, isFalse);
    expect(inspection.verified!.keyId, 'nycd-prod-2026b');
    expect(inspection.verified!.version, 20261219);
    expect(inspection.hint, isNull);

    final Directory temp = Directory.systemTemp.createTempSync('nycd-import-');
    try {
      final String destination = '${temp.path}${Platform.pathSeparator}endpoint.json';
      final String? error = await importVerifiedManifest(
        sourcePath: '${_pkiDir.path}/manifest.json',
        destinationPath: destination,
      );
      expect(error, isNull);
      expect(File(destination).readAsStringSync(),
          File('${_pkiDir.path}/manifest.json').readAsStringSync());
    } finally {
      temp.deleteSync(recursive: true);
    }
  });
}

/// 从 SPKI PEM 里取出 DER 字节（不引入依赖：去头尾、去空白、base64 解码）。
Uint8List _spkiFromPem(String pem) {
  final String body = pem
      .split(String.fromCharCode(10))
      .where((String line) => !line.contains('-----'))
      .join()
      .trim();
  return base64Decode(body);
}

/// 恒通过的假验签器：这组用例只验"取值走哪条路"，签名数学由下面的真 DLL 用例负责。
class _AlwaysTrue implements EcdsaVerifier {
  @override
  bool? verify(Uint8List signatureDer, Uint8List digest32, Uint8List publicKeySpki) => true;
}

void _devTrustPriorityTests() {
  final String asset = File('assets/manifest/endpoint.manifest.json').readAsStringSync();

  test('随包 asset 存在 + devtrust 开 → devTrust（开发机覆盖生产信任锚）', () {
    final Directory dir = Directory.systemTemp.createTempSync('nycd-devtrust-');
    addTearDown(() => dir.deleteSync(recursive: true));
    final ResolvedTrust resolved = resolveTrust(
      DateTime.utc(2026, 12, 19),
      TrustOptions(
        manifestPath: '${dir.path}${Platform.pathSeparator}endpoint.json',
        storePath: '${dir.path}${Platform.pathSeparator}last-good.json',
        keys: builtinKeySet(),
        verifier: _AlwaysTrue(),
        bundled: asset,
        devTrust: true,
        devDocument: kDevDocument,
      ),
    );
    expect(resolved.source, TrustSource.devTrust,
        reason: '带 asset 的构建若把 devtrust 走死，开发机就只剩明文会话');
    expect(resolved.pins, isNotEmpty);
  });

  test('随包 asset 存在 + 生产模式 → bundled', () {
    final Directory dir = Directory.systemTemp.createTempSync('nycd-prod-');
    addTearDown(() => dir.deleteSync(recursive: true));
    final ResolvedTrust resolved = resolveTrust(
      DateTime.utc(2026, 12, 19),
      TrustOptions(
        manifestPath: '${dir.path}${Platform.pathSeparator}endpoint.json',
        storePath: '${dir.path}${Platform.pathSeparator}last-good.json',
        keys: builtinKeySet(),
        verifier: _AlwaysTrue(),
        bundled: asset,
        devTrust: false,
      ),
    );
    expect(resolved.source, TrustSource.bundled);
    expect(resolved.verified.keyId, 'nycd-prod-2026b');
    expect(resolved.verified.version, 20261219);
  });
}

class _DllVerifier implements EcdsaVerifier {
  _DllVerifier(this._ffi);

  final NycdeskFfi _ffi;

  @override
  bool? verify(Uint8List signatureDer, Uint8List digest32, Uint8List publicKeySpki) =>
      _ffi.verifyEcdsaP256(signatureDer, digest32, publicKeySpki);
}
