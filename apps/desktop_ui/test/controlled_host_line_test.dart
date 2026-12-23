import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_host.dart';

void main() {
  group('parseControlledHostLine pair_code', () {
    test('accepts the redacted host line and reports signaling facts without a code value', () {
      final ControlledHostSignal? signal = parseControlledHostLine(
        'pair_code=<redacted> pair_code_len=6 device_id=host-1 candidate=192.168.1.2:7812 signaling=127.0.0.1:8443 tls=TLSv1.3',
      );

      expect(signal, isNotNull);
      expect(signal?.signalingRegistered, isTrue);
      // 宿主自报的注册地址就是界面显示信令状态的唯一事实来源（用户 2026-12-18）。
      expect(signal?.signalingAddress, '127.0.0.1:8443');
      // 码值不进日志（NYCD-351 N-01）：这一行不再携带任何可当凭证的字段。
    });

    test('accepts the redacted line for non-numeric code lengths too', () {
      final ControlledHostSignal? signal = parseControlledHostLine(
        'pair_code=<redacted> pair_code_len=8 device_id=host-2 candidate=192.168.1.2:7812 signaling=127.0.0.1:8443 tls=TLSv1.3',
      );

      expect(signal?.signalingRegistered, isTrue);
      expect(signal?.signalingAddress, '127.0.0.1:8443');
    });

    test('rejects plaintext, masked, or malformed pair_code values from logs', () {
      // 日志不是凭证来源：旧版本打过的真实码不再被采信，遮罩值也不能被当成码显示。
      expect(parseControlledHostLine('pair_code=246810 device_id=host-1'), isNull);
      expect(parseControlledHostLine('pair_code=SIG12345 device_id=host-2'), isNull);
      expect(parseControlledHostLine('pair_code=****** device_id=host-1'), isNull);
      expect(parseControlledHostLine('pair_code=<redacted>'), isNotNull,
          reason: '脱敏行本身合法；缺 signaling 字段时只是不算注册');
    });
  });

  group('宿主自报的信令事实', () {
    test('signaling=:0 表示这次没挂信令：不算注册，也不给地址', () {
      final ControlledHostSignal? signal = parseControlledHostLine(
        'pair_code=<redacted> pair_code_len=6 device_id=host-1 candidate=192.168.1.2:7812 signaling=:0 tls=TLSv1.3',
      );
      expect(signal?.signalingRegistered, isFalse);
      expect(signal?.signalingAddress, isNull);
    });

    test('日志里遮罩后的 pair_code=****** 不是真值：解析返回 null，绝不显示/复制它', () {
      // 人审 finding 2（NYCD-285）：stripHostLogPrefix 会把日志行拆回宿主原话，
      // 而遮罩后的行同样长得像 pair_code 行 —— 放过去就是给用户一个假凭证。
      expect(parseControlledHostLine('pair_code=****** device_id=host-1'), isNull);
      expect(parseControlledHostLine('pair_code=***'), isNull, reason: '短于 6 位的遮罩也不认');
      // 真实码值同样不再采信（NYCD-351 N-01）：日志里只该有脱敏占位。
      expect(
          parseControlledHostLine('pair_code=246810 device_id=host-1 signaling=:0 tls=TLSv1.3'),
          isNull);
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
