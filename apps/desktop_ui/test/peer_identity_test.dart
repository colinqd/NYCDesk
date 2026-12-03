// 对端证书指纹的单元测试：ASN.1 定位 + 摘要口径 + 展示形态。
//
// 夹具说明：这里用**构造出来的证书 DER**，不是真证书。期望摘要 `a8fed2d7…` 由 openssl
// 对同一段 SPKI 独立算出（`openssl dgst -sha256`），所以它不是"Dart 自己算一遍再比自己"。
// 真实证书的端到端口径（对端自己打印的 `spki_pin=` 与这里一致）见报告里的实测记录。

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/trust/peer_identity.dart';

/// 合成证书：v3（带 [0] version），SPKI 是 23 字节的固定内容。
const List<int> _certificateV3 = <int>[
  0x30, 0x3e, 0x30, 0x33, 0xa0, 0x03, 0x02, 0x01, 0x02, 0x02, 0x01, 0x01, //
  0x30, 0x03, 0x06, 0x01, 0x2a, 0x30, 0x03, 0x06, 0x01, 0x2b, 0x30, 0x03, //
  0x06, 0x01, 0x2c, 0x30, 0x03, 0x06, 0x01, 0x2d, 0x30, 0x15, 0x30, 0x05, //
  0x06, 0x03, 0x2b, 0x65, 0x70, 0x03, 0x0b, 0x00, 0xaa, 0xbb, 0xcc, 0xdd, //
  0xee, 0xff, 0x00, 0x11, 0x22, 0x33, 0x44, 0x30, 0x03, 0x06, 0x01, 0x2e, //
  0x03, 0x02, 0x00, 0x99,
];

/// 同一张证书的 v1 形态（没有 version 字段）：偏移全都不一样，定位逻辑必须两种都吃得下。
const List<int> _certificateV1 = <int>[
  0x30, 0x39, 0x30, 0x2e, 0x02, 0x01, 0x01, 0x30, 0x03, 0x06, 0x01, 0x2a, //
  0x30, 0x03, 0x06, 0x01, 0x2b, 0x30, 0x03, 0x06, 0x01, 0x2c, 0x30, 0x03, //
  0x06, 0x01, 0x2d, 0x30, 0x15, 0x30, 0x05, 0x06, 0x03, 0x2b, 0x65, 0x70, //
  0x03, 0x0b, 0x00, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff, 0x00, 0x11, 0x22, //
  0x33, 0x44, 0x30, 0x03, 0x06, 0x01, 0x2e, 0x03, 0x02, 0x00, 0x99,
];

/// 上面那段 SPKI（`3015300506032b6570030b00aabbccddeeff0011223344`）的 SHA-256（openssl 算的）。
const String _expectedSpkiSha256 = 'a8fed2d70c565f66065ecf67e1fb67a5db201630856a9f8e8d20c3c770bf4bfb';

void main() {
  group('从证书 DER 取 SPKI 摘要', () {
    test('v3 证书：定位到 SubjectPublicKeyInfo 并出摘要（与 openssl 一致）', () {
      expect(spkiSha256FromCertificateDer(_certificateV3), _expectedSpkiSha256);
    });

    test('v1 证书（无 version 字段）得出同一个值', () {
      expect(spkiSha256FromCertificateDer(_certificateV1), _expectedSpkiSha256);
    });

    test('摘要覆盖的是 SPKI 本身：把签名段改掉不影响结论', () {
      final List<int> tampered = List<int>.of(_certificateV3);
      tampered[tampered.length - 1] = 0x00; // signatureValue 的最后一个字节
      expect(spkiSha256FromCertificateDer(tampered), _expectedSpkiSha256);
    });

    test('把公钥里一个字节改掉，摘要必须变（否则摘要没覆盖到公钥）', () {
      final List<int> mutated = List<int>.of(_certificateV3);
      final int index = mutated.indexOf(0xaa);
      mutated[index] = 0xab;
      expect(spkiSha256FromCertificateDer(mutated), isNot(_expectedSpkiSha256));
    });

    test('截断的 DER 报 FormatException，不返回一个"猜出来的"摘要', () {
      expect(() => spkiSha256FromCertificateDer(_certificateV3.sublist(0, 20)),
          throwsA(isA<FormatException>()));
      expect(() => spkiSha256FromCertificateDer(const <int>[]),
          throwsA(isA<FormatException>()));
    });

    test('长度字段比实际数据长 → FormatException', () {
      final List<int> broken = List<int>.of(_certificateV3);
      broken[1] = 0x7f; // 外层 SEQUENCE 声称还有 127 字节
      expect(() => spkiSha256FromCertificateDer(broken), throwsA(isA<FormatException>()));
    });
  });

  group('给人看的指纹形态', () {
    test('头 8 + 尾 4，中间省略', () {
      expect(fingerprintPrefix(_expectedSpkiSha256), 'a8fed2d7…4bfb');
    });

    test('短串原样返回（不制造一个假的省略号）', () {
      expect(fingerprintPrefix('abcdef'), 'abcdef');
    });
  });
}
