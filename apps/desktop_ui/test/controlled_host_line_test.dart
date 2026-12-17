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
}
