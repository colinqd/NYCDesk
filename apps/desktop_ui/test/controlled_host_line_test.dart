import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_host.dart';

void main() {
  group('parseControlledHostLine pair_code', () {
    test('accepts the numeric six-character compatibility code', () {
      final ControlledHostSignal? signal = parseControlledHostLine(
        'pair_code=246810 device_id=host-1 candidate=192.168.1.2:7812 signaling=127.0.0.1:8443 tls=TLSv1.3',
      );

      expect(signal?.pairCode, '246810');
      expect(signal?.signalingRegistered, isTrue);
      // 宿主自报的注册地址就是界面显示信令状态的唯一事实来源（用户 2026-12-18）。
      expect(signal?.signalingAddress, '127.0.0.1:8443');
    });

    test('accepts canonical alphanumeric codes supported by the shared validator', () {
      final ControlledHostSignal? signal = parseControlledHostLine(
        'pair_code=SIG12345 device_id=host-2 candidate=192.168.1.2:7812 signaling=127.0.0.1:8443 tls=TLSv1.3',
      );

      expect(signal?.pairCode, 'SIG12345');
      expect(signal?.signalingRegistered, isTrue);
    });

    test('rejects short, malformed, or non-canonical host output', () {
      expect(parseControlledHostLine('pair_code=ABCDE device_id=host'), isNull);
      expect(parseControlledHostLine('pair_code=SIG@123 device_id=host'), isNull);
      expect(parseControlledHostLine('pair_code=sig12345 device_id=host'), isNull);
    });
  });

  group('宿主自报的信令事实', () {
    test('signaling=:0 表示这次没挂信令：不算注册，也不给地址', () {
      final ControlledHostSignal? signal = parseControlledHostLine(
        'pair_code=246810 device_id=host-1 candidate=192.168.1.2:7812 signaling=:0 tls=TLSv1.3',
      );
      expect(signal?.signalingRegistered, isFalse);
      expect(signal?.signalingAddress, isNull);
    });

    test('日志里遮罩后的 pair_code=****** 不是真值：解析返回 null，绝不显示/复制它', () {
      // 人审 finding 2（NYCD-285）：stripHostLogPrefix 会把日志行拆回宿主原话，
      // 而遮罩后的行同样长得像 pair_code 行 —— 放过去就是给用户一个假凭证。
      expect(parseControlledHostLine('pair_code=****** device_id=host-1'), isNull);
      expect(parseControlledHostLine('pair_code=***'), isNull, reason: '短于 6 位的遮罩也不认');
      final ControlledHostSignal? real =
          parseControlledHostLine('pair_code=246810 device_id=host-1 signaling=:0 tls=TLSv1.3');
      expect(real?.pairCode, '246810');
    });

    test('signaling_state 行只认宿主说过的词，拼错就不猜', () {
      final ControlledHostSignal? online =
          parseControlledHostLine('signaling_state state=online attempt=0');
      expect(online?.linkState?.name, 'online');
      expect(parseControlledHostLine('signaling_state state=confused'), isNull);
    });

    test('日志文件行拆回宿主原话之后才解析得出来（接管路径）', () {
      // 接管来的宿主没有 stdout：它的一切都来自 host-*.log，那些行带「时间戳 通道」前缀。
      const String fileLine =
          '2026-12-18T14:40:54.867616 out signaling_state state=online attempt=0';
      expect(parseControlledHostLine(fileLine), isNull, reason: '不拆前缀就一个字都对不上');
      final ControlledHostSignal? parsed =
          parseControlledHostLine(stripHostLogPrefix(fileLine));
      expect(parsed?.linkState?.name, 'online');
      // 认不出前缀的行原样返回，不截正文。
      expect(stripHostLogPrefix('port=7812'), 'port=7812');
    });
  });
}
