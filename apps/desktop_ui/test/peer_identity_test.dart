// 指纹的展示口径。
//
// 这里原来还测"从证书 DER 里定位 SPKI 再算 SHA-256"——那段代码已经删掉了：
// 取对端指纹改由 v1.19 的 `nycdesk_peer_pin` 在会话握手里给出（见 peer_identity.dart 的头注释），
// 本端不再自己解析证书。留在这里的只有界面要用的短形态。

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/trust/peer_identity.dart';

void main() {
  test('短形态：头 8 + 尾 4，中间省略', () {
    expect(fingerprintPrefix('a8fed2d7ffffffffffffffffffffffffffffffffffffffffffffffffffff4bfb'),
        'a8fed2d7…4bfb');
  });

  test('太短就原样返回，不硬塞省略号', () {
    expect(fingerprintPrefix('abcdef'), 'abcdef');
  });
}
