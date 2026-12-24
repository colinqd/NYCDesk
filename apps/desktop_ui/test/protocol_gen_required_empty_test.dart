// schema_rev 35：required 只要求键存在；allow_empty 的列表允许空表。
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/protocol/gen/messages_gen.dart';

void main() {
  test('required 列表按 allow_empty 区分空表是否合法', () {
    final Clipboard clipboard = Clipboard.fromJson(<String, dynamic>{
      'seq': 1,
      'formats': <dynamic>[],
    });
    expect(clipboard.validate(), isNull);
    expect(clipboard.toJson()['formats'] as List<dynamic>, isEmpty);

    final FileCopyDone done = FileCopyDone.fromJson(<String, dynamic>{
      'copy_id': 'c1',
      'ok': true,
      'partial': false,
      'entries_done': 0,
      'entries_total': 0,
      'bytes_done': 0,
      'bytes_total': 0,
      'failures': <dynamic>[],
    });
    expect(done.validate(), isNull);
    expect(done.toJson().containsKey('failures'), isTrue);
    expect(done.toJson()['failures'] as List<dynamic>, isEmpty);

    final FileCopyStart start = FileCopyStart.fromJson(<String, dynamic>{
      'copy_id': 'c1',
      'sources': <dynamic>[],
      'dest_dir': 'd',
      'recursive': true,
      'conflict': 'Fail',
    });
    expect(start.validate(), isNotNull);
  });

  test('file_move 缺省 mode 回落到 Rename', () {
    final FileMove move = FileMove.fromJson(<String, dynamic>{
      'from': 'a',
      'to': 'b',
      'reply': false,
      'ok': false,
    });
    expect(move.mode, FileMoveMode.rename);
  });

  test('lookup_reply 缺 device 必须被 validate 拒（S-13）', () {
    final SignalingLookupReply missing =
        SignalingLookupReply.fromJson(<String, dynamic>{'candidates': <dynamic>[]});
    expect(missing.validate(), isNotNull);

    final SignalingLookupReply valid = SignalingLookupReply.fromJson(<String, dynamic>{
      'device': <String, dynamic>{'device_id': 'dev-1'},
    });
    expect(valid.validate(), isNull);
  });
}
