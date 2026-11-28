import 'dart:convert';
import 'dart:io';
import 'dart:typed_data';

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/settings/manifest_import.dart';
import 'package:nycdesk_desktop_ui/src/trust/manifest_trust.dart';

final String _pinA = 'aa' * 32;
final String _pinB = 'bb' * 32;

/// 假验签器：不看签名数学，只回答"通过 / 不通过 / 本机无法验签"。
class _Verifier implements EcdsaVerifier {
  _Verifier(this.answer);

  final bool? answer;

  @override
  bool? verify(Uint8List signatureDer, Uint8List digest32, Uint8List publicKeySpki) => answer;
}

String _manifest({
  String keyId = 'nycd-test-key',
  String signature = '3045022100aa0220bb',
  String validUntil = '2027-03-01T00:00:00Z',
  int version = 7,
}) {
  return jsonEncode(<String, Object?>{
    'schema': 1,
    'version': version,
    'endpoints': <Object?>[
      <String, Object?>{
        'host': 'signal.example.com',
        'port': 3000,
        'pins': <String>[_pinA],
        'session_pins': <String>[_pinB],
      },
    ],
    'valid_from': '2026-11-01T00:00:00Z',
    'valid_until': validUntil,
    'signing_key_id': keyId,
    'signature': signature,
  });
}

ManifestKeySet _keyset({String keyId = 'nycd-test-key'}) {
  final Uint8List spki = Uint8List(91)
    ..[0] = 0x30
    ..[1] = 0x59
    ..[26] = 0x04;
  return ManifestKeySet(<ManifestKey>[ManifestKey(keyId, spki)]);
}

ManifestInspection _inspect(String text, {ManifestKeySet? keys, bool? verdict = true}) {
  return inspectManifestText(
    text: text,
    keys: keys ?? _keyset(),
    verifier: _Verifier(verdict),
    now: DateTime.utc(2026, 11, 28, 12),
  );
}

void main() {
  test('验签通过：摘要带版本与 key_id，可写入', () {
    final ManifestInspection inspection = _inspect(_manifest());
    expect(inspection.ok, isTrue);
    expect(inspection.summary, contains('版本=7'));
    expect(inspection.summary, contains('key_id=nycd-test-key'));
    expect(inspection.hint, isNull);
    expect(inspection.verified!.endpoint.host, 'signal.example.com');
    expect(inspection.verified!.endpoint.sessionPins, <String>[_pinB]);
  });

  test('没有签名：原因点名"没有签名"，并说明文件未导入', () {
    final ManifestInspection inspection =
        _inspect(_manifest(signature: ''), verdict: true);
    expect(inspection.ok, isFalse);
    expect(inspection.failure, ManifestFailure.unsigned);
    expect(inspection.summary, contains('manifest 没有签名'));
    expect(inspection.hint, contains('未导入'));
  });

  test('key_id 不在内置公钥表：原因带出 key_id 本身', () {
    final ManifestInspection inspection =
        _inspect(_manifest(keyId: 'someone-else'), verdict: true);
    expect(inspection.failure, ManifestFailure.unknownKey);
    expect(inspection.summary, contains('signing_key_id 不在内置公钥表里'));
    expect(inspection.summary, contains('someone-else'));
  });

  test('签名不匹配：原因说清是签名校验失败（不是文件坏了）', () {
    final ManifestInspection inspection = _inspect(_manifest(), verdict: false);
    expect(inspection.failure, ManifestFailure.badSignature);
    expect(inspection.summary, contains('签名校验失败'));
    expect(inspection.summary, contains('ECDSA'));
  });

  test('本机无法验签：不能当成"通过"', () {
    final ManifestInspection inspection = _inspect(_manifest(), verdict: null);
    expect(inspection.ok, isFalse);
    expect(inspection.failure, ManifestFailure.verifierUnavailable);
    expect(inspection.hint, contains('原生 DLL 缺少验签原语'));
  });

  test('过期：原因带时间，并提示查本机时间', () {
    final ManifestInspection inspection =
        _inspect(_manifest(validUntil: '2026-01-01T00:00:00Z'));
    expect(inspection.failure, ManifestFailure.window);
    expect(inspection.summary, contains('已过期'));
    expect(inspection.hint, contains('valid_from'));
  });

  test('空公钥表：单独说清"本构建没有任何验签公钥"', () {
    final ManifestInspection inspection = _inspect(
      _manifest(),
      keys: ManifestKeySet(const <ManifestKey>[]),
      verdict: true,
    );
    expect(inspection.ok, isFalse);
    expect(inspection.keyringEmpty, isTrue);
    expect(inspection.hint, contains('内置 manifest 验签公钥'));
  });

  test('结构非法（多了一个未知字段）：拒绝并点名字段', () {
    final String text = _manifest().replaceFirst('{', '{"surprise":1,');
    final ManifestInspection inspection = _inspect(text);
    expect(inspection.failure, ManifestFailure.malformed);
    expect(inspection.summary, contains('surprise'));
  });

  group('读文件', () {
    test('文件不存在：给原因而不是抛异常', () async {
      final Directory dir = Directory.systemTemp.createTempSync('nycdesk-import-');
      addTearDown(() => dir.deleteSync(recursive: true));
      final ManifestInspection inspection = await inspectManifestFile(
        path: '${dir.path}/nope.json',
        keys: _keyset(),
        verifier: _Verifier(true),
        now: DateTime.utc(2026, 11, 28),
      );
      expect(inspection.ok, isFalse);
      expect(inspection.detail, contains('文件不存在'));
    });

    test('空路径：明说"没有给出文件路径"', () async {
      final ManifestInspection inspection = await inspectManifestFile(
        path: '  ',
        keys: _keyset(),
        verifier: _Verifier(true),
        now: DateTime.utc(2026, 11, 28),
      );
      expect(inspection.ok, isFalse);
      expect(inspection.detail, contains('没有给出文件路径'));
    });

    test('验签通过后写入目标路径，内容逐字节一致', () async {
      final Directory dir = Directory.systemTemp.createTempSync('nycdesk-import-');
      addTearDown(() => dir.deleteSync(recursive: true));
      final File source = File('${dir.path}/incoming.json')..writeAsStringSync(_manifest());
      final String destination = '${dir.path}/programdata/nycdesk/endpoint.json';
      final String? error =
          await importVerifiedManifest(sourcePath: source.path, destinationPath: destination);
      expect(error, isNull);
      expect(File(destination).readAsStringSync(), source.readAsStringSync());
    });
  });
}
