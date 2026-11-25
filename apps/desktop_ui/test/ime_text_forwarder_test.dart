import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/session/ime_text_forwarder.dart';

/// 记录每次发送的 (text, replaceLen)。
class Sent {
  final List<({String text, int replaceLen})> items =
      <({String text, int replaceLen})>[];

  /// 前 N 次调用返回 BUSY，模拟队列满。0 表示总是成功。
  int busyTimes = 0;

  int call(String text, int replaceLen) {
    if (busyTimes > 0) {
      busyTimes--;
      return nycdeskErrBusyStub;
    }
    items.add((text: text, replaceLen: replaceLen));
    return 0;
  }

  String get joined => items.map((({String text, int replaceLen}) e) => e.text).join();
}

/// FFI 的 BUSY 错误码（与 nycdesk_ffi.h `NYCDESK_ERR_BUSY` 一致）。
const int nycdeskErrBusyStub = -7;

Future<TextEditingController> pumpForwarder(
  WidgetTester tester, {
  required Sent sent,
  bool enabled = true,
}) async {
  await tester.pumpWidget(
    MaterialApp(
      home: Scaffold(
        body: ImeTextForwarder(
          enabled: enabled,
          onText: sent.call,
          child: const SizedBox.expand(),
        ),
      ),
    ),
  );
  await tester.pump();
  final TextField field = tester.widget<TextField>(
    find.byKey(const Key('sessionImeField')),
  );
  return field.controller!;
}

/// 模拟 IME「选字上屏」：直接设置文本并清空 composing。
Future<void> commit(WidgetTester tester, String text) async {
  final TextField field = tester.widget<TextField>(
    find.byKey(const Key('sessionImeField')),
  );
  field.controller!.value = TextEditingValue(
    text: text,
    selection: TextSelection.collapsed(offset: text.length),
  );
  // 触发 onChanged（controller 变更不会自动调它）。
  field.onChanged!(text);
  await tester.pump();
}

/// 模拟 IME 组合中（拼音串未选字）。
Future<void> composing(WidgetTester tester, String text) async {
  final TextField field = tester.widget<TextField>(
    find.byKey(const Key('sessionImeField')),
  );
  field.controller!.value = TextEditingValue(
    text: text,
    selection: TextSelection.collapsed(offset: text.length),
    composing: TextRange(start: 0, end: text.length),
  );
  field.onChanged!(text);
  await tester.pump();
}

void main() {
  group('正常上屏：只发增量，不重发整段', () {
    testWidgets('一次上屏「你好」只发一次', (WidgetTester tester) async {
      final Sent sent = Sent();
      await pumpForwarder(tester, sent: sent);

      await commit(tester, '你好');

      expect(sent.items.length, 1);
      expect(sent.items.single.text, '你好');
      expect(sent.items.single.replaceLen, 0);
    });

    testWidgets('连续两次上屏只发新增部分', (WidgetTester tester) async {
      final Sent sent = Sent();
      await pumpForwarder(tester, sent: sent);

      await commit(tester, '你好');
      await commit(tester, '你好世界');

      expect(sent.items.length, 2);
      expect(sent.items[0].text, '你好');
      // 关键：第二次只发「世界」而不是整段「你好世界」，否则远端会变成
      // 「你好你好世界」这种叠加错乱。
      expect(sent.items[1].text, '世界');
      expect(sent.items[1].replaceLen, 0);
      expect(sent.joined, '你好世界');
    });

    testWidgets('内容没变化时不重复发送', (WidgetTester tester) async {
      final Sent sent = Sent();
      await pumpForwarder(tester, sent: sent);

      await commit(tester, 'abc');
      await commit(tester, 'abc');

      expect(sent.items.length, 1, reason: '相同内容不应重发');
    });
  });

  group('组合中不发送（拼音串不能上屏）', () {
    testWidgets('composing 非空时一个字符都不发', (WidgetTester tester) async {
      final Sent sent = Sent();
      await pumpForwarder(tester, sent: sent);

      await composing(tester, 'n');
      await composing(tester, 'ni');
      await composing(tester, 'nih');
      await composing(tester, 'nihao');

      expect(sent.items, isEmpty, reason: '拼音串在选字前绝不能上屏');
    });

    testWidgets('组合结束后只发选中的字，不含拼音串', (WidgetTester tester) async {
      final Sent sent = Sent();
      await pumpForwarder(tester, sent: sent);

      await composing(tester, 'nihao');
      // IME 选字：文本变成「你好」，composing 收起。
      await commit(tester, '你好');

      expect(sent.items.length, 1);
      expect(sent.items.single.text, '你好');
      expect(sent.joined.contains('nihao'), isFalse, reason: '拼音串不能出现在发送内容里');
    });
  });

  group('回改：用 replace_len 删掉已上屏部分', () {
    testWidgets('把「你好」改成「你们」：删 1 码元 + 追加「们」', (
      WidgetTester tester,
    ) async {
      final Sent sent = Sent();
      await pumpForwarder(tester, sent: sent);

      await commit(tester, '你好');
      // 回改：第二个字被替换。
      await commit(tester, '你们');

      expect(sent.items.length, 2);
      expect(sent.items[1].replaceLen, 1, reason: '要把「好」删掉');
      expect(sent.items[1].text, '们');
    });

    testWidgets('整段被替换时删全部再追加', (WidgetTester tester) async {
      final Sent sent = Sent();
      await pumpForwarder(tester, sent: sent);

      await commit(tester, 'abc');
      await commit(tester, 'XYZ');

      expect(sent.items.length, 2);
      expect(sent.items[1].replaceLen, 3, reason: '整段 3 个字符都要删');
      expect(sent.items[1].text, 'XYZ');
    });

    testWidgets('删掉后缀不追加（只回改删除）', (WidgetTester tester) async {
      final Sent sent = Sent();
      await pumpForwarder(tester, sent: sent);

      await commit(tester, '你好世界');
      await commit(tester, '你好');

      expect(sent.items.length, 2);
      expect(sent.items[1].replaceLen, 2, reason: '从末尾删「世界」2 个码元');
      expect(sent.items[1].text, '');
    });
  });

  group('发送失败必须重试，不能静默丢字', () {
    testWidgets('BUSY 时不推进基准，下一拍重试成功', (WidgetTester tester) async {
      final Sent sent = Sent()..busyTimes = 1;
      await pumpForwarder(tester, sent: sent);

      // 第一次发送返回 BUSY，items 里不会记录。
      await commit(tester, '你好');
      expect(sent.items, isEmpty, reason: 'BUSY 时不该被记为已发送');

      // 页面驱动重试（真实实现里由帧回调调用 retryPending）。
      final State<ImeTextForwarder> state = tester.state(
        find.byType(ImeTextForwarder),
      );
      (state as dynamic).retryPending();
      await tester.pump();

      expect(sent.items.length, 1);
      expect(sent.items.single.text, '你好', reason: '重试必须发出完整内容，不能丢');
    });

    testWidgets('BUSY 后继续输入不会因基准错位而漏字', (WidgetTester tester) async {
      // 场景：第一条发送失败，用户又打了一个字。若基准被错误推进，
      // 第二个字会被当成「已经发过」而漏掉。
      final Sent sent = Sent()..busyTimes = 1;
      await pumpForwarder(tester, sent: sent);

      await commit(tester, '你'); // BUSY，未发出
      await commit(tester, '你好'); // 基准仍是空，应发「你好」

      expect(sent.items.length, 1);
      expect(sent.items.single.text, '你好', reason: '失败后基准不能推进，否则漏字');
    });
  });

  group('会话断开与禁用', () {
    testWidgets('禁用时不发送任何文本', (WidgetTester tester) async {
      final Sent sent = Sent();
      await pumpForwarder(tester, sent: sent, enabled: false);

      await commit(tester, '你好');

      expect(sent.items, isEmpty);
    });

    testWidgets('由启用变禁用时清空基准，重连后不误判为已发', (
      WidgetTester tester,
    ) async {
      final Sent sent = Sent();
      // 先启用并发送一段。
      await pumpForwarder(tester, sent: sent);
      await commit(tester, '旧内容');
      expect(sent.items.length, 1);

      // 断开。
      await tester.pumpWidget(
        MaterialApp(
          home: Scaffold(
            body: ImeTextForwarder(
              enabled: false,
              onText: sent.call,
              child: const SizedBox.expand(),
            ),
          ),
        ),
      );
      await tester.pump();

      // 重连后打新内容：必须能发出去（基准已清空）。
      await tester.pumpWidget(
        MaterialApp(
          home: Scaffold(
            body: ImeTextForwarder(
              enabled: true,
              onText: sent.call,
              child: const SizedBox.expand(),
            ),
          ),
        ),
      );
      await tester.pump();
      await commit(tester, '新内容');

      expect(sent.items.length, 2);
      expect(sent.items[1].text, '新内容');
    });
  });
}
