// 新增测试共用的夹具：临时目录、pin 字面量、manifest 文本与假公钥表。
//
// 抽出来的理由只有一条：同一段构造在多个测试文件里各写一遍时，改动一个字段就要改 N 处，
// 而门禁的重复体积（tools/ci/dupcheck.py）也会把这几份算成复制。夹具本身不产生新断言。

import 'dart:convert';
import 'dart:io';
import 'dart:typed_data';

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/ffi.dart';
import 'package:nycdesk_desktop_ui/src/trust/manifest_trust.dart';

/// 64 位 hex 的 pin 字面量：`hexPin('ab')` = 32 个 "ab"。
String hexPin(String pair) => pair * (64 ~/ pair.length);

/// 每个测试自己的临时目录，tearDown 时删掉（不留持久状态）。
Directory tempDir(String prefix) => Directory.systemTemp.createTempSync(prefix);

/// 建目录并登记 `addTearDown`：用例失败或异常退出也会清理。
///
/// 与 [tempDir] 的区别是清理由这个函数登记，调用方不必再抄一遍
/// 「createTempSync + addTearDown(deleteSync)」——那段抄写正是门禁算作复制的部分。
Directory tempDirForTest(String prefix) {
  final Directory dir = Directory.systemTemp.createTempSync(prefix);
  addTearDown(() => dir.deleteSync(recursive: true));
  return dir;
}

/// 一份"结构合法、签名由假验签器裁决"的 manifest。
String manifestText({
  String keyId = 'nycd-test-key',
  String signature = '3045022100aa0220bb',
  String validUntil = '2027-03-01T00:00:00Z',
  String host = 'signal.example.com',
  int port = 3000,
  int version = 7,
}) {
  return jsonEncode(<String, Object?>{
    'schema': 1,
    'version': version,
    'endpoints': <Object?>[
      <String, Object?>{
        'host': host,
        'port': port,
        'pins': <String>[hexPin('aa')],
        'session_pins': <String>[hexPin('bb')],
      },
    ],
    'valid_from': '2026-11-01T00:00:00Z',
    'valid_until': validUntil,
    'signing_key_id': keyId,
    'signature': signature,
  });
}

/// 假公钥表：公钥内容不参与判定（假验签器不看它），但必须是 91 字节的 P-256 SPKI 形状。
ManifestKeySet fakeKeySet({
  String keyId = 'nycd-test-key',
  Map<String, int>? revoked,
}) {
  final Uint8List spki = Uint8List(91)
    ..[0] = 0x30
    ..[1] = 0x59
    ..[26] = 0x04;
  return ManifestKeySet(<ManifestKey>[ManifestKey(keyId, spki)], revoked);
}

/// 打开 `NYCDESK_FFI_DLL` 指向的真实 DLL；没设或文件不存在时如实跳过整条用例。
///
/// 跳过不等于通过：调用方拿到 null 直接 return，报告里必须写明这一组未执行。
NycdeskFfi? openFfiDllOrSkip() {
  final String? dllPath = Platform.environment['NYCDESK_FFI_DLL'];
  if (dllPath == null || !File(dllPath).existsSync()) {
    markTestSkipped('未设置 NYCDESK_FFI_DLL（本机没有构建好的 DLL），本组用例未执行');
    return null;
  }
  return NycdeskFfi.open(dllPath);
}

/// 把 DLL 的验签原语接成 [EcdsaVerifier]（真实验签用例共用）。
class DllVerifier implements EcdsaVerifier {
  DllVerifier(this._ffi);

  final NycdeskFfi _ffi;

  @override
  bool? verify(Uint8List signatureDer, Uint8List digest32, Uint8List publicKeySpki) =>
      _ffi.verifyEcdsaP256(signatureDer, digest32, publicKeySpki);
}
