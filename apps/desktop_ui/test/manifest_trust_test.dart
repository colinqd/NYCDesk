// 签名 manifest 的验签与取值（`docs/pin-manifest.md`）。
//
// 这组用例的"独立来源"约定：
//  * **规范化字节**用 Go 侧生成的对拍向量（`vector-v1.json` / `vector-v2-session-pins.json`）
//    逐字节比对——三端各写一遍规范化，必然有人写歪，这条就是"歪了立刻红"的哨兵。
//  * **验签数学**在这里用假实现（返回 true/false/null），因为 Dart 没有 P-256 实现；
//    真实验签由 `verifyEcdsaP256_realDll` 覆盖（需要 `NYCDESK_FFI_DLL` 指向已构建的 DLL），
//    没设环境变量时它打印原因并跳过——**跳过不等于通过**，报告里必须如实写。
//
// 假验签器只说明"判定链怎么走"，不说明"签名真的被验证了"；两者缺一不可。

import 'dart:convert';
import 'dart:io';
import 'dart:typed_data';

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/ffi.dart';
import 'package:nycdesk_desktop_ui/src/endpoint/endpoint_config.dart';
import 'package:nycdesk_desktop_ui/src/trust/dev_trust.dart';
import 'package:nycdesk_desktop_ui/src/trust/manifest_trust.dart';

/// 假验签器。
///
/// `verdict` 给出统一结论（true/false/null=本机没有验签能力）；`rejectFirstByte`
/// 用于"候选坏、副本好"这类场景——按签名的首字节区分，避免整组用例只有一个结论。
class _FakeVerifier implements EcdsaVerifier {
  _FakeVerifier(this.verdict, {this.rejectFirstByte});

  final bool? verdict;
  final int? rejectFirstByte;

  @override
  bool? verify(Uint8List signatureDer, Uint8List digest32, Uint8List publicKeySpki) {
    if (verdict == null) {
      return null;
    }
    if (rejectFirstByte != null && signatureDer.isNotEmpty && signatureDer.first == rejectFirstByte) {
      return false;
    }
    return verdict;
  }
}

/// 固定时钟：2026-12-15，落在向量与夹具的有效期内。
final DateTime _now = DateTime.utc(2026, 12, 15);
final DateTime _later = DateTime.utc(2027, 6, 1);

// 夹具 pin：与任何现役部署值无关的构造值。
const String _pinA = '1111111111111111111111111111111111111111111111111111111111111111';
const String _pinB = '2222222222222222222222222222222222222222222222222222222222222222';

/// 向量文件目录（与 Android/Kotlin 侧同一份夹具）。找不到就红：不许静默跳过。
final Directory _vectorDir = () {
  for (final String candidate in <String>[
    '../../server/signaling/internal/pinmanifest/testdata',
    '../server/signaling/internal/pinmanifest/testdata',
    '../../../server/signaling/internal/pinmanifest/testdata',
  ]) {
    if (File('$candidate/vector-v1.json').existsSync()) {
      return Directory(candidate);
    }
  }
  throw StateError('找不到 pinmanifest 的跨语言向量（vector-v1.json）');
}();

/// 向量里的一把内置公钥（P-256，91 字节 SPKI）。
ManifestKeySet _vectorKeys(String name) {
  final Map<String, Object?> root =
      parseStrictJson(File('${_vectorDir.path}/$name').readAsStringSync()) as Map<String, Object?>;
  final String keyId = root['key_id']! as String;
  final Uint8List spki = hexToBytes(root['public_key_spki_hex']! as String)!;
  return ManifestKeySet(<ManifestKey>[ManifestKey(keyId, spki)]);
}

String _vectorManifest(String name) {
  final Map<String, Object?> root =
      parseStrictJson(File('${_vectorDir.path}/$name').readAsStringSync()) as Map<String, Object?>;
  return jsonEncode(root['manifest']);
}

String _vectorScope(String name) {
  final Map<String, Object?> root =
      parseStrictJson(File('${_vectorDir.path}/$name').readAsStringSync()) as Map<String, Object?>;
  return root['signing_scope_utf8']! as String;
}

/// 现造一份 manifest 文本（签名由假验签器"通过"，只用于验证判定链）。
String _manifestText({
  int version = 20261201,
  String pin = _pinA,
  String validUntil = '2027-03-01T00:00:00Z',
  String keyId = 'nycd-test-key',
  String signature = '3045022100' 'aa' '0220' 'bb',
}) {
  return '{"schema":1,"version":$version,"endpoints":[{"host":"127.0.0.1","port":3443,'
      '"pins":["$pin"]}],"valid_from":"2026-11-01T00:00:00Z","valid_until":"$validUntil",'
      '"signing_key_id":"$keyId","signature":"$signature"}';
}

ManifestKeySet _keyset({String keyId = 'nycd-test-key', Map<String, int>? revoked}) {
  // 公钥内容不影响判定链（假验签器不看它），但必须是 91 字节的 P-256 SPKI 形状。
  final Uint8List spki = Uint8List(91)
    ..[0] = 0x30
    ..[1] = 0x59
    ..[26] = 0x04;
  return ManifestKeySet(<ManifestKey>[ManifestKey(keyId, spki)], revoked);
}

Directory _tempDir() {
  final Directory dir = Directory.systemTemp.createTempSync('nycd-trust-');
  addTearDown(() => dir.deleteSync(recursive: true));
  return dir;
}

TrustOptions _options(
  Directory dir, {
  ManifestKeySet? keys,
  EcdsaVerifier? verifier,
  bool devTrust = false,
  String? bundled,
}) {
  return TrustOptions(
    manifestPath: '${dir.path}${Platform.pathSeparator}endpoint.json',
    storePath: '${dir.path}${Platform.pathSeparator}$kLastGoodFileName',
    keys: keys ?? _keyset(),
    verifier: verifier ?? _FakeVerifier(true),
    bundled: bundled,
    devTrust: devTrust,
    devDocument: devTrust ? kDevDocument : null,
  );
}

void main() {
  group('规范化与对拍', () {
    test('canonicalBytes 与 Go 向量逐字节一致（v1）', () {
      final String fileScope = _vectorScope('vector-v1.json');
      final EndpointDocument document = parseEndpointDocument(_vectorManifest('vector-v1.json'));
      final String keyId = _vectorKeys('vector-v1.json').lookup('nycd-test-vector-1')!.keyId;
      final String scope = utf8.decode(canonicalBytes(document, keyId));
      expect(scope, fileScope);
    });

    test('canonicalBytes 与 Go 向量逐字节一致（v2：含 session_pins）', () {
      final String fileScope = _vectorScope('vector-v2-session-pins.json');
      final String manifest = _vectorManifest('vector-v2-session-pins.json');
      final EndpointDocument document = parseEndpointDocument(manifest);
      final String keyId =
          (parseStrictJson(manifest) as Map<String, Object?>)['signing_key_id']! as String;
      expect(utf8.decode(canonicalBytes(document, keyId)), fileScope);
    });

    test('session_pins 为空与缺省规范化成同一段字节', () {
      final String withEmpty = _manifestText().replaceFirst('"pins":["$_pinA"]',
          '"pins":["$_pinA"],"session_pins":[]');
      final Uint8List implicit =
          canonicalBytes(parseEndpointDocument(_manifestText()), 'nycd-test-key');
      final Uint8List explicit =
          canonicalBytes(parseEndpointDocument(withEmpty), 'nycd-test-key');
      expect(utf8.decode(explicit), utf8.decode(implicit));
    });
  });

  group('验签判定', () {
    test('签名通过时返回命中的 key_id 与 pins', () {
      final ManifestKeySet keys = _keyset();
      final VerifiedManifest verified =
          verifyManifest(_manifestText(), keys, _FakeVerifier(true), _now);
      expect(verified.keyId, 'nycd-test-key');
      expect(verified.endpoint.pins, <String>[_pinA]);
    });

    test('签名不通过 → badSignature', () {
      expect(
        () => verifyManifest(_manifestText(), _keyset(), _FakeVerifier(false), _now),
        throwsA(isA<ManifestTrustException>()
            .having((ManifestTrustException e) => e.failure, 'failure', ManifestFailure.badSignature)),
      );
    });

    test('本机没有验签能力 → verifierUnavailable（不是"通过"）', () {
      expect(
        () => verifyManifest(_manifestText(), _keyset(), _FakeVerifier(null), _now),
        throwsA(isA<ManifestTrustException>().having(
            (ManifestTrustException e) => e.failure, 'failure', ManifestFailure.verifierUnavailable)),
      );
    });

    test('过期 → window', () {
      expect(
        () => verifyManifest(_manifestText(validUntil: '2026-12-10T00:00:00Z'), _keyset(),
            _FakeVerifier(true), _later),
        throwsA(isA<ManifestTrustException>()
            .having((ManifestTrustException e) => e.failure, 'failure', ManifestFailure.window)),
      );
    });

    test('key_id 未内置 → unknownKey', () {
      expect(
        () => verifyManifest(_manifestText(keyId: 'nycd-not-built-in'), _keyset(),
            _FakeVerifier(true), _now),
        throwsA(isA<ManifestTrustException>()
            .having((ManifestTrustException e) => e.failure, 'failure', ManifestFailure.unknownKey)),
      );
    });

    test('key 已作废（签名有效也拒）→ keyRevoked', () {
      expect(
        () => verifyManifest(_manifestText(), _keyset(revoked: <String, int>{'nycd-test-key': 20261201}),
            _FakeVerifier(true), _now),
        throwsA(isA<ManifestTrustException>()
            .having((ManifestTrustException e) => e.failure, 'failure', ManifestFailure.keyRevoked)),
      );
    });

    test('缺签名 → unsigned', () {
      final String unsigned = _manifestText().replaceFirst(RegExp(r',"signature":"[0-9a-f]+"'), '');
      expect(
        () => verifyManifest(unsigned, _keyset(), _FakeVerifier(true), _now),
        throwsA(isA<ManifestTrustException>()
            .having((ManifestTrustException e) => e.failure, 'failure', ManifestFailure.unsigned)),
      );
    });

    test('重复键 → malformed（验签看到的内容必须等于生效的内容）', () {
      final String duplicated =
          _manifestText().replaceFirst('"version":20261201', '"version":20261201,"version":1');
      expect(
        () => verifyManifest(duplicated, _keyset(), _FakeVerifier(true), _now),
        throwsA(isA<ManifestTrustException>()
            .having((ManifestTrustException e) => e.failure, 'failure', ManifestFailure.malformed)),
      );
    });

    test('未知字段 → malformed（字段表是封闭的）', () {
      final String extra = _manifestText().replaceFirst('"schema":1', '"schema":1,"manifest_rev":2');
      expect(
        () => verifyManifest(extra, _keyset(), _FakeVerifier(true), _now),
        throwsA(isA<ManifestTrustException>()
            .having((ManifestTrustException e) => e.failure, 'failure', ManifestFailure.malformed)),
      );
    });

    test('带小数秒的时间 → malformed（规范化只到秒）', () {
      final String fractional =
          _manifestText(validUntil: '2027-03-01T00:00:00.500Z');
      expect(
        () => verifyManifest(fractional, _keyset(), _FakeVerifier(true), _now),
        throwsA(isA<ManifestTrustException>()
            .having((ManifestTrustException e) => e.failure, 'failure', ManifestFailure.malformed)),
      );
    });

    // COL-78：devtrust 的意义就是"不依赖系统 keyring 的开发身份"，所以空 keyring 下
    // 它必须仍然可达——否则本机构建永远拿不到会话身份，只能明文会话。
    test('COL-78：空 keyring + devtrust → 取到开发身份（含 session_pins）', () {
      final Directory dir = _tempDir();
      final ResolvedTrust resolved = resolveTrust(_now,
          _options(dir, keys: ManifestKeySet(<ManifestKey>[]), devTrust: true));
      expect(resolved.source, TrustSource.devTrust);
      expect(resolved.pins, isNotEmpty);
      expect(resolved.sessionPins, isNotEmpty,
          reason: '没有 session_pins 就只能明文会话，等于 devtrust 白开');
    });

    test('没有内置公钥表 → 取值阶段明确失败（noKeyring）', () {
      final Directory dir = _tempDir();
      expect(
        () => resolveTrust(_now, _options(dir, keys: ManifestKeySet(<ManifestKey>[]))),
        throwsA(isA<ManifestTrustException>()
            .having((ManifestTrustException e) => e.failure, 'failure', ManifestFailure.noKeyring)),
      );
    });
  });

  group('取值与回退', () {
    test('没有 manifest → 明确失败，不回退到任何内置值', () {
      final Directory dir = _tempDir();
      expect(
        () => resolveTrust(_now, _options(dir)),
        throwsA(isA<ManifestTrustException>().having(
            (ManifestTrustException e) => e.failure, 'failure', ManifestFailure.noVerifiedManifest)),
      );
    });

    test('候选通过 → source=candidate 且落盘副本', () {
      final Directory dir = _tempDir();
      File('${dir.path}${Platform.pathSeparator}endpoint.json').writeAsStringSync(_manifestText());
      final ResolvedTrust resolved = resolveTrust(_now, _options(dir));
      expect(resolved.source, TrustSource.candidate);
      expect(resolved.rejected, isNull);
      expect(File('${dir.path}${Platform.pathSeparator}$kLastGoodFileName').existsSync(), isTrue);
    });

    test('候选验签通过但副本写盘失败：仍用候选，并带出 persistWarning（D-05）', () {
      final Directory dir = _tempDir();
      final File blocker = File('${dir.path}${Platform.pathSeparator}blocker');
      blocker.writeAsStringSync('not a directory');
      final TrustOptions options = TrustOptions(
        manifestPath: '${dir.path}${Platform.pathSeparator}endpoint.json',
        storePath: '${blocker.path}${Platform.pathSeparator}$kLastGoodFileName',
        keys: _keyset(),
        verifier: _FakeVerifier(true),
      );
      File(options.manifestPath!).writeAsStringSync(_manifestText());
      final ResolvedTrust resolved = resolveTrust(_now, options);
      expect(resolved.source, TrustSource.candidate,
          reason: '写盘失败不许把已验签通过的候选当成被拒');
      expect(resolved.rejected, isNull);
      expect(resolved.persistWarning, isNotNull);
      expect(resolved.persistWarning, contains('写副本'));
    });

    test('候选被拒 → 用上次已验证副本，并带出拒绝原因', () {
      final Directory dir = _tempDir();
      File('${dir.path}${Platform.pathSeparator}$kLastGoodFileName').writeAsStringSync(_manifestText());
      // 首字节 0xde 的签名被判坏，其余按通过：模拟"候选被改、副本完好"。
      File('${dir.path}${Platform.pathSeparator}endpoint.json')
          .writeAsStringSync(_manifestText(pin: _pinB, signature: 'deadbeef'));
      final ResolvedTrust resolved =
          resolveTrust(_now, _options(dir, verifier: _FakeVerifier(true, rejectFirstByte: 0xde)));
      expect(resolved.source, TrustSource.lastGood);
      expect(resolved.rejected, isNotNull);
    });

    test('回滚候选（版本更低）→ 用副本并说明回滚', () {
      final Directory dir = _tempDir();
      File('${dir.path}${Platform.pathSeparator}$kLastGoodFileName')
          .writeAsStringSync(_manifestText(version: 20270101));
      File('${dir.path}${Platform.pathSeparator}endpoint.json')
          .writeAsStringSync(_manifestText(version: 20261201, pin: _pinB));
      final ResolvedTrust resolved = resolveTrust(_now, _options(dir));
      expect(resolved.source, TrustSource.lastGood);
      expect(resolved.rejected.toString(), contains('低于已接受'));
    });

    test('devtrust 只在"一个 manifest 都没有"时生效', () {
      final Directory dir = _tempDir();
      final ResolvedTrust resolved =
          resolveTrust(_now, _options(dir, devTrust: true));
      expect(resolved.source, TrustSource.devTrust);
      expect(resolved.pins, isNotEmpty);
    });

    test('有候选但验不过时，devtrust 也不接管', () {
      final Directory dir = _tempDir();
      File('${dir.path}${Platform.pathSeparator}endpoint.json').writeAsStringSync(_manifestText());
      expect(
        () => resolveTrust(_now, _options(dir, devTrust: true, verifier: _FakeVerifier(false))),
        throwsA(isA<ManifestTrustException>().having(
            (ManifestTrustException e) => e.failure, 'failure', ManifestFailure.noVerifiedManifest)),
      );
    });

    test('副本文件存在但验不过时，devtrust 也不接管', () {
      final Directory dir = _tempDir();
      File('${dir.path}${Platform.pathSeparator}$kLastGoodFileName').writeAsStringSync('{"schema":1}');
      expect(
        () => resolveTrust(_now, _options(dir, devTrust: true)),
        throwsA(isA<ManifestTrustException>()),
      );
    });
  });

  group('开发身份的文件覆盖（NYCDESK_DEVTRUST_FILE）', () {
    test('给了存在的文件 → 读它的内容；缺失/空变量 → null（不静默换成别的文档）', () {
      final Directory dir = _tempDir();
      final File file = File('${dir.path}${Platform.pathSeparator}dev.json');
      file.writeAsStringSync(kDevDocument);
      expect(
        devTrustDocumentOverride(environment: <String, String>{
          'NYCDESK_DEVTRUST_FILE': file.path,
        }),
        kDevDocument,
      );
      expect(
        devTrustDocumentOverride(environment: <String, String>{
          'NYCDESK_DEVTRUST_FILE': '${dir.path}${Platform.pathSeparator}missing.json',
        }),
        isNull,
      );
      expect(devTrustDocumentOverride(environment: const <String, String>{}), isNull);
    });
  });

  group('开发模式开关', () {
    test('release 构建里恒为关（即便显式请求）', () {
      expect(devTrustEnabled(releaseBuild: true, request: 'on'), isFalse);
    });

    test('非 release 但没有显式请求 → 关', () {
      expect(devTrustEnabled(releaseBuild: false, request: ''), isFalse);
    });

    test('非 release + 显式 on → 开', () {
      expect(devTrustEnabled(releaseBuild: false, request: 'on'), isTrue);
    });
  });

  group('真实 DLL 验签（需要 NYCDESK_FFI_DLL）', () {
    test('用 Go 向量验签通过（跨语言证据）', () {
      final String? dllPath = Platform.environment['NYCDESK_FFI_DLL'];
      if (dllPath == null || !File(dllPath).existsSync()) {
        markTestSkipped('未设置 NYCDESK_FFI_DLL（本机没有构建好的 DLL），本组用例未执行');
        return;
      }
      final NycdeskFfi ffi = NycdeskFfi.open(dllPath);
      expect(ffi.supportsManifestVerify, isTrue, reason: 'DLL 必须导出 nycdesk_verify_ecdsa_p256');
      final Map<String, Object?> root =
          parseStrictJson(File('${_vectorDir.path}/vector-v1.json').readAsStringSync())
              as Map<String, Object?>;
      final Map<String, Object?> manifest = root['manifest']! as Map<String, Object?>;
      final ManifestKeySet keys = _vectorKeys('vector-v1.json');
      final VerifiedManifest verified = verifyManifest(
        jsonEncode(manifest),
        keys,
        _DllVerifier(ffi),
        DateTime.utc(2026, 12, 15),
      );
      expect(verified.keyId, 'nycd-test-vector-1');

      // 反例：把签名最后一个字节改掉，必须判"不通过"（而不是"无法验签"）。
      final String signature = manifest['signature']! as String;
      final String broken =
          signature.substring(0, signature.length - 2) + (signature.endsWith('00') ? '01' : '00');
      expect(
        () => verifyManifest(jsonEncode(<String, Object?>{...manifest, 'signature': broken}), keys,
            _DllVerifier(ffi), DateTime.utc(2026, 12, 15)),
        throwsA(isA<ManifestTrustException>()
            .having((ManifestTrustException e) => e.failure, 'failure', ManifestFailure.badSignature)),
      );
    });
  });
}

/// 把 DLL 的验签原语接成 [EcdsaVerifier]。
class _DllVerifier implements EcdsaVerifier {
  _DllVerifier(this._ffi);

  final NycdeskFfi _ffi;

  @override
  bool? verify(Uint8List signatureDer, Uint8List digest32, Uint8List publicKeySpki) =>
      _ffi.verifyEcdsaP256(signatureDer, digest32, publicKeySpki);
}
