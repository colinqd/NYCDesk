// 文件管理 FFI 绑定的纯 Dart 部分（schema_rev 31，NYCD-264）。
//
// 这里**不加载 DLL**：验的是"事件类型 → 生成 codec"的映射与字段落点。真正的网络行为在
// 原生 ctest 里验；widget 测试不该依赖运行时库存在。

import 'dart:convert';

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/protocol/gen/messages_gen.dart';
import 'package:nycdesk_desktop_ui/src/transfer/file_manager_ffi.dart';

void main() {
  test('fileOpKindOf 覆盖全部事件且越界返回 null', () {
    expect(fileOpKindOf(0), FileOpKind.list);
    expect(fileOpKindOf(8), FileOpKind.copyDone);
    expect(fileOpKindOf(-1), isNull);
    expect(fileOpKindOf(9), isNull);
  });

  test('decodeFileOpMessage 把 list 应答解到生成物', () {
    final Object message = decodeFileOpMessage(FileOpKind.list,
        jsonDecode('{"path":"docs","reply":true,"root":"C:/Users/u","entries":[{"name":"a","size":3,"is_dir":false}]}')
            as Map<String, dynamic>);
    expect(message, isA<FileList>());
    final FileList list = message as FileList;
    expect(list.path, 'docs');
    expect(list.reply, isTrue);
    expect(list.entries.single.name, 'a');
    expect(list.entries.single.size, 3);
  });

  test('decodeFileOpMessage 保留逐条失败与 partial', () {
    final Object message = decodeFileOpMessage(
        FileOpKind.copyDone,
        jsonDecode('{"copy_id":"c1","ok":false,"partial":true,"entries_done":10,'
                '"entries_total":10,"bytes_done":5,"bytes_total":9,'
                '"failures":[{"path":"a","error_code":"FILE_EXISTS","message":"m"}]}')
            as Map<String, dynamic>);
    final FileCopyDone done = message as FileCopyDone;
    expect(done.ok, isFalse);
    expect(done.partial, isTrue);
    expect(done.failures.single.errorCode, 'FILE_EXISTS');
    expect(done.entriesDone, 10);
  });

  test('decodeFileOpMessage 接受空 failures 且保持空表', () {
    final Object message = decodeFileOpMessage(
        FileOpKind.copyDone,
        jsonDecode('{"copy_id":"c1","ok":true,"partial":false,"entries_done":0,'
                '"entries_total":0,"bytes_done":0,"bytes_total":0,"failures":[]}')
            as Map<String, dynamic>);
    final FileCopyDone done = message as FileCopyDone;
    expect(done.ok, isTrue);
    expect(done.failures, isEmpty);
    expect(done.validate(), isNull);
    expect(done.toJson().containsKey('failures'), isTrue);
    expect(done.toJson()['failures'] as List<dynamic>, isEmpty);
  });

  test('decodeFileOpMessage 的每个事件类型都有目标类', () {
    final Map<FileOpKind, Map<String, dynamic>> samples = {
      FileOpKind.mkdir: {'path': 'd', 'parents': true, 'reply': true, 'ok': true},
      FileOpKind.delete: {'path': 'd', 'recursive': true, 'permanent': true, 'reply': true, 'ok': true},
      FileOpKind.move: {'from': 'a', 'to': 'b', 'reply': true, 'ok': true, 'mode': 'Rename'},
      FileOpKind.rename: {'path': 'a', 'name': 'b', 'reply': true, 'ok': true, 'new_path': 'b'},
      FileOpKind.stat: {'reply': true, 'ok': true, 'stats': []},
      FileOpKind.copyStart: {
        'copy_id': 'c',
        'sources': ['a'],
        'dest_dir': 'd',
        'recursive': true,
        'conflict': 'Fail',
        'reply': true,
        'ok': true,
      },
      FileOpKind.copyProgress: {
        'copy_id': 'c',
        'entries_done': 1,
        'entries_total': 2,
        'bytes_done': 1,
        'bytes_total': 2,
        'current': 'a',
        'failed': 0,
      },
    };
    samples.forEach((FileOpKind kind, Map<String, dynamic> json) {
      expect(decodeFileOpMessage(kind, json), isNotNull, reason: kind.name);
    });
  });
}
