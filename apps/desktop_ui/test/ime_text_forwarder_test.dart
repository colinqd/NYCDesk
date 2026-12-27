import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/session/ime_text_forwarder.dart';

/// 记录每次发送的 (text, replaceLen)。
class Sent {
  final List<({String text, int replaceLen, int coveredKey})> items =
      <({String text, int replaceLen, int coveredKey})>[];

  /// 前 N 次调用返回 BUSY，模拟队列满。0 表示总是成功。
  int busyTimes = 0;

  int call(String text, int replaceLen, [int coveredKey = 0]) {
    if (busyTimes > 0) {
      busyTimes--;
      return nycdeskErrBusyStub;
    }
    items.add((text: text, replaceLen: replaceLen, coveredKey: coveredKey));
    return 0;
  }

  String get joined =>
      items.map((({String text, int replaceLen, int coveredKey}) e) => e.text).join();

  /// 最近一条的 coveredKey（0 = 没带凭据）。
  int get lastCoveredKey => items.isEmpty ? 0 : items.last.coveredKey;
}

/// FFI 的 BUSY 错误码（与 nycdesk_ffi.h `NYCDESK_ERR_BUSY` 一致）。
const int nycdeskErrBusyStub = -7;

Future<TextEditingController> pumpForwarder(
  WidgetTester tester, {
  required Sent sent,
  bool enabled = true,
  int? Function()? takePhysicalKeyMark,
  bool dedupKeyEchoOnHost = false,
}) async {
  await tester.pumpWidget(
    MaterialApp(
      home: Scaffold(
        body: ImeTextForwarder(
          enabled: enabled,
          onText: sent.call,
          takePhysicalKeyMark: takePhysicalKeyMark,
          dedupKeyEchoOnHost: dedupKeyEchoOnHost,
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
  await tester.pump();
}

/// 走真实平台文本通道（`testTextInput` → `EditableText.updateEditingValue`）
/// 投递一次 IME 状态更新。
///
/// 为什么不直接改 controller：Windows 引擎在选字上屏时先发一条「结果串 + 仍带
/// composing」的更新，再发一条「composing 收起、文本不变」的结束更新；后者
/// `EditableText` 不会调 `onChanged`（只有文本变了才调）。直接改 controller 会
/// 绕过这条真实链路，把「onChanged 到底会不会被调」这个假设短路掉。
Future<void> imeUpdate(
  WidgetTester tester,
  String text, {
  TextRange composing = TextRange.empty,
}) async {
  tester.testTextInput.updateEditingValue(TextEditingValue(
    text: text,
    selection: TextSelection.collapsed(offset: text.length),
    composing: composing,
  ));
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

  // ---- 同一物理键：副本带凭据交给被控端去重（schema_rev 18）----
  //
  // Windows 上一次按键既有 WM_KEYDOWN（→ 扫描码）也有 WM_CHAR（→ 落点里的字符）。
  // 过去这里由客户端把副本丢掉，判据只有「两帧之间」这一条时间线；现在改成照发并带上
  // 扫描码，由被控端按「这条键真的注入过」去重——即使那条 Key 帧丢了，这一份也补得上。
  group('同一物理键：副本带 coveredKey 照发，由被控端去重', () {
    testWidgets('标记命中且正好多一个字符：带凭据发出，不在客户端丢', (
      WidgetTester tester,
    ) async {
      final Sent sent = Sent();
      await pumpForwarder(
        tester,
        sent: sent,
        takePhysicalKeyMark: () => 0x1E, // A
        dedupKeyEchoOnHost: true,
      );

      await commit(tester, 'a');

      expect(sent.items.length, 1, reason: '副本要发出去，去重是被控端的事');
      expect(sent.items.single.text, 'a');
      expect(sent.items.single.coveredKey, 0x1E);
    });

    testWidgets('老 DLL（不支持凭据）时仍由客户端丢副本，不发第二份', (
      WidgetTester tester,
    ) async {
      final Sent sent = Sent();
      await pumpForwarder(
        tester,
        sent: sent,
        takePhysicalKeyMark: () => 0x1E,
        // dedupKeyEchoOnHost 默认 false：DLL ABI < v1.15，被控端不认识 covered_key。
      );

      await commit(tester, 'a');

      expect(sent.items, isEmpty, reason: '扫描码已经把 a 送到了，文本再发一遍就是 aa');
      final TextField field = tester.widget<TextField>(
        find.byKey(const Key('sessionImeField')),
      );
      expect(
        field.controller!.text,
        isEmpty,
        reason: '副本要从落点里回退掉，否则下一拍差分会补发',
      );
    });

    testWidgets('没有标记的上屏不带凭据', (WidgetTester tester) async {
      final Sent sent = Sent();
      await pumpForwarder(tester, sent: sent);

      await commit(tester, '你好');

      expect(sent.items.single.coveredKey, 0);
    });

    testWidgets('标记命中但多出不止一个字符：形态无法归因，退回自己丢', (
      WidgetTester tester,
    ) async {
      final Sent sent = Sent();
      await pumpForwarder(
        tester,
        sent: sent,
        takePhysicalKeyMark: () => 0x1E,
        dedupKeyEchoOnHost: true,
      );

      await commit(tester, 'ab'); // 标记只对应一个键，不能拿它解释两个字符

      expect(sent.items, isEmpty, reason: '归因不了就不发，避免把副本留在远端');
    });

    testWidgets('BUSY 重试仍带同一个 coveredKey（凭据不丢）', (WidgetTester tester) async {
      final Sent sent = Sent()..busyTimes = 1;
      await pumpForwarder(
        tester,
        sent: sent,
        takePhysicalKeyMark: () => 0x1E,
        dedupKeyEchoOnHost: true,
      );

      await commit(tester, 'a');
      expect(sent.items, isEmpty, reason: '第一次 BUSY，未发出');

      final State<ImeTextForwarder> state = tester.state(
        find.byType(ImeTextForwarder),
      );
      expect((state as dynamic).retryPending(), isFalse);
      await tester.pump();

      expect(sent.items.length, 1);
      expect(sent.items.single.text, 'a');
      expect(
        sent.items.single.coveredKey,
        0x1E,
        reason: '重试丢了 coveredKey 会让被控端再插一遍，远端出现「aa」',
      );
    });
  });

  // ---- IME 选字上屏：composing 收起但文本不变（NYCD-437）----
  //
  // Windows 引擎的时序（flutter_window.cc OnImeComposition + text_input_plugin.cc）：
  //   1. GCS_RESULTSTR → ComposeChangeHook(结果串) → 发一条「结果串 + composing 仍覆盖它」；
  //   2. ComposeCommitHook 不发状态更新；
  //   3. WM_IME_ENDCOMPOSITION → ComposeEndHook → 发一条「文本不变、composing 收起」。
  // 第 3 条里文本没变，EditableText 不会调 onChanged；只靠 onChanged 的转发器
  // 永远收不到这次上屏，直到用户切英文再打字、文本再次变化时把整段补发出去。
  group('IME 上屏：composing 收起但文本不变也必须外发', () {
    testWidgets('结果串先带 composing 到达、随后 composing 收起：必须外发「你好」', (
      WidgetTester tester,
    ) async {
      final Sent sent = Sent();
      await pumpForwarder(tester, sent: sent);

      await imeUpdate(tester, 'nihao', composing: const TextRange(start: 0, end: 5));
      await imeUpdate(tester, '你好', composing: const TextRange(start: 0, end: 2));
      expect(sent.items, isEmpty, reason: '组合态（含结果串仍被 composing 覆盖）不能上屏');

      // 引擎的结束更新：文本仍是「你好」，composing 收起。
      await imeUpdate(tester, '你好');

      expect(sent.items.length, 1);
      expect(sent.items.single.text, '你好');
      expect(sent.items.single.replaceLen, 0);
    });

    testWidgets('上屏后切英文再打字：只补发英文，不把已上屏的中文整段重发', (
      WidgetTester tester,
    ) async {
      final Sent sent = Sent();
      await pumpForwarder(tester, sent: sent);

      await imeUpdate(tester, 'nihao', composing: const TextRange(start: 0, end: 5));
      await imeUpdate(tester, '你好', composing: const TextRange(start: 0, end: 2));
      await imeUpdate(tester, '你好');
      // 切英文后打一个 a：文本变成「你好a」。
      await imeUpdate(tester, '你好a');

      expect(sent.items.map((e) => e.text).toList(), <String>['你好', 'a']);
      expect(sent.joined, '你好a');
    });

    testWidgets('连续输入：下一段拼音开始时，已上屏前缀立即外发', (
      WidgetTester tester,
    ) async {
      final Sent sent = Sent();
      await pumpForwarder(tester, sent: sent);

      await imeUpdate(tester, 'nihao', composing: const TextRange(start: 0, end: 5));
      await imeUpdate(tester, '你好', composing: const TextRange(start: 0, end: 2));
      // 第二段拼音开始：composing 只覆盖新拼音，前缀「你好」已经上屏。
      await imeUpdate(tester, '你好s', composing: const TextRange(start: 2, end: 3));

      expect(sent.items.map((e) => e.text).toList(), <String>['你好']);

      await imeUpdate(tester, '你好是', composing: const TextRange(start: 2, end: 3));
      await imeUpdate(tester, '你好是');

      expect(sent.items.map((e) => e.text).toList(), <String>['你好', '是']);
      expect(sent.joined, '你好是');
    });
  });
}
