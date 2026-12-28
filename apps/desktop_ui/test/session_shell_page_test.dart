import 'package:flutter/gestures.dart' show PointerDeviceKind, kMiddleMouseButton, kSecondaryMouseButton;
import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/desktop_native.dart';
import 'package:nycdesk_desktop_ui/native/ffi.dart' show nycdeskErrBusy;
import 'package:nycdesk_desktop_ui/src/pairing/pairing_gateway.dart';
import 'package:nycdesk_desktop_ui/src/session/shared_modifier_state.dart'
    show inputModifierCtrl;
import 'package:nycdesk_desktop_ui/src/session/session_shell_page.dart';

import 'support/session_page.dart';
import 'support/expect_keys.dart';

/// 「真实连接中」的会话摘要：`inputEnabled` 要求 nativeBacked + sessionRunning + onInput
/// 三者同时成立，缺一个键盘转发就是关的，测不到修饰键。
SessionSummary liveSession(String deviceName, {bool running = true}) =>
    sessionSummaryForTests(deviceName: deviceName, running: running);

/// 挂载会话页（**文本通道开启**：onText 非 null 才有 IME 落点），并把 post-frame
/// 里的焦点请求跑到落地。
Future<void> pumpTextChannelPage(
  WidgetTester tester, {
  required List<DesktopInputEvent> events,
  required int Function(String text, int replaceLen, int coveredKey) onText,
  bool running = true,
}) async {
  await pumpSessionShellPage(
    tester,
    session: liveSession('设备 A', running: running),
    onInput: (DesktopInputEvent event) {
      events.add(event);
      return 0;
    },
    onText: onText,
    initialLocalImeEnabled: true,
    pumps: 2,
  );
}

TextField imeField(WidgetTester tester) =>
    tester.widget<TextField>(find.byKey(const Key('sessionImeField')));

/// 平台把一段文本交给落点：`composing` 为 true = 输入法组合中，false = 选字上屏。
///
/// 为什么走 `testTextInput` 而不是直接调 `TextField.onChanged`：真实链路是
/// IME → 平台 → `EditableText` → `onChanged`。直接调回调会把「平台文本到底会不会
/// 交给 onChanged」这个假设短路掉，而夹具与实现错在同一个假设上时单测会永远绿
/// （NYCD-18 的教训）。
Future<void> imeUpdate(
  WidgetTester tester,
  String text, {
  bool composing = false,
}) async {
  tester.testTextInput.updateEditingValue(TextEditingValue(
    text: text,
    selection: TextSelection.collapsed(offset: text.length),
    composing: composing ? TextRange(start: 0, end: text.length) : TextRange.empty,
  ));
  await tester.pump();
}

void main() {
  // R-01：修饰键状态必须有生命周期，不能每次 build 新建。
  //
  // 复现路径就是用户真实遇到的：按住 Ctrl → 页面因任何原因重建（会话摘要刷新、
  // 父级 setState、窗口变化…）→ 再点 A。旧实现在 build 里 `?? SharedModifierState()`，
  // 重建换新对象，KeyboardForwarder.didUpdateWidget 跟着替换内部状态，按住中的 Ctrl
  // 位当场丢失，A 的 down 事件声明「没按修饰键」——远端据此给真实按着的 Ctrl 补一条
  // KEYUP，Ctrl+A 变成纯 A。
  testWidgets('页面重建后按住 Ctrl 点 A：事件仍带 ctrl 位', (WidgetTester tester) async {
    tester.view.devicePixelRatio = 1.0;
    tester.view.physicalSize = const Size(1280, 1600);
    addTearDown(tester.view.reset);

    final List<DesktopInputEvent> events = <DesktopInputEvent>[];
    Widget build(String deviceName) => MaterialApp(
          home: SessionShellPage(
            session: liveSession(deviceName),
            onDisconnect: () {},
            onInput: (DesktopInputEvent event) {
              events.add(event);
              return 0;
            },
          ),
        );

    await tester.pumpWidget(build('设备 A'));
    await tester.pump();
    // 键盘只在捕获态里转发：先点一下画面（真实用户动作），再敲键。
    await enterInputCapture(tester);

    // 只发 down、不发 up：用户正按着 Ctrl。
    await tester.sendKeyDownEvent(LogicalKeyboardKey.controlLeft);
    await tester.pump();
    expect(
      events.last.modifiers & inputModifierCtrl,
      inputModifierCtrl,
      reason: '前提：Ctrl 的按下必须已记进共享修饰键状态',
    );

    // 换一份 session 内容触发重建：widget 配置变了，State 必须保留。
    await tester.pumpWidget(build('设备 B'));
    await tester.pump();

    events.clear();
    await tester.sendKeyDownEvent(LogicalKeyboardKey.keyA);
    await tester.pump();

    expect(events, isNotEmpty, reason: 'A 的按下必须转发出去');
    expect(events.first.scanCode, 0x1e, reason: 'A 键扫描码 0x1E');
    expect(
      events.first.modifiers & inputModifierCtrl,
      inputModifierCtrl,
      reason: '重建不得丢掉按住中的 Ctrl，否则远端会把用户的 Ctrl 掐掉（R-01）',
    );
  });

  // 右键必须按 event.buttons 分派成 desktopButtonRight。
  //
  // 用户路径：在远端画面里点右键 → 期望远端弹出上下文菜单。旧实现把 down/up 的
  // button 字段硬编码成 desktopButtonLeft，而「右键按下的形状」和左键一模一样
  // （都只是一条 down + 一条 up），所以测试、日志、注入统计全部正常 —— 唯一的症状是
  // 远端永远收不到右键，菜单不出来，还可能顺手在 Explorer 里选中/拖动一个文件。
  testWidgets('右键按下/抬起按 event.buttons 分派为 desktopButtonRight',
      (WidgetTester tester) async {
    final List<DesktopInputEvent> events = <DesktopInputEvent>[];
    await pumpSessionShellPage(
      tester,
      session: liveSession('设备 A'),
      onInput: (DesktopInputEvent event) {
        events.add(event);
        return 0;
      },
      enterCapture: false,
    );
    events.clear();

    final TestGesture gesture = await tester.startGesture(
      tester.getCenter(find.byKey(const Key('sessionVideoSurface'))),
      kind: PointerDeviceKind.mouse,
      buttons: kSecondaryMouseButton,
    );
    await tester.pump();
    await gesture.up();
    await tester.pump();

    final List<DesktopInputEvent> buttons = events
        .where((DesktopInputEvent event) => event.kind == desktopInputMouseButton)
        .toList();
    expect(
      buttons.map((DesktopInputEvent event) => (event.button, event.down)).toList(),
      <(int, bool)>[(desktopButtonRight, true), (desktopButtonRight, false)],
      reason: '右键的 down/up 必须带 desktopButtonRight；发成左键 = 远端菜单永远不出来',
    );
  });

  // 中键同理：画面没有溢出时（fit 模式）中键不是本地平移，必须原样发给远端。
  // 旧实现同样硬编码左键，于是「中键粘贴」在远端变成一次左键点击。
  testWidgets('中键在不可平移时按 event.buttons 分派为 desktopButtonMiddle',
      (WidgetTester tester) async {
    final List<DesktopInputEvent> events = <DesktopInputEvent>[];
    await pumpSessionShellPage(
      tester,
      session: liveSession('设备 A'),
      onInput: (DesktopInputEvent event) {
        events.add(event);
        return 0;
      },
      enterCapture: false,
    );
    events.clear();

    final TestGesture gesture = await tester.startGesture(
      tester.getCenter(find.byKey(const Key('sessionVideoSurface'))),
      kind: PointerDeviceKind.mouse,
      buttons: kMiddleMouseButton,
    );
    await tester.pump();
    await gesture.up();
    await tester.pump();

    final List<DesktopInputEvent> buttons = events
        .where((DesktopInputEvent event) => event.kind == desktopInputMouseButton)
        .toList();
    expect(
      buttons.map((DesktopInputEvent event) => (event.button, event.down)).toList(),
      <(int, bool)>[(desktopButtonMiddle, true), (desktopButtonMiddle, false)],
      reason: '中键要么走本地平移（一条事件都不发），要么原样下发中键；不能变成左键',
    );
  });

  // 远端断开后界面不许再写「会话进行中」，输入也不许再放行。
  //
  // 摘要里的 sessionRunning 是配对那一刻的快照。旧实现只读它，于是远端整个掉了以后：
  // 状态条写着「会话进行中」、画面冻在最后一帧、鼠标点击继续往一个死通道里发。
  testWidgets('live 说会话已结束：状态条改写、输入不再放行', (WidgetTester tester) async {
    final List<DesktopInputEvent> events = <DesktopInputEvent>[];
    await pumpSessionShellPage(
      tester,
      session: liveSession('设备 A', running: true),
      live: const SessionLiveState(sessionRunning: false),
      onInput: (DesktopInputEvent event) {
        events.add(event);
        return 0;
      },
      enterCapture: false,
    );
    events.clear();

    // 「会话进行中 / 已结束」那个 chip 已删（连接状态词归壳的底部状态栏）：
    // 这一条改成验「页面不再自称进行中」，以及真正的结构事实——输入层不挂载。
    expect(find.text('会话进行中'), findsNothing,
        reason: '远端已经断开，页面不许再写「会话进行中」（快照是配对那一刻的）');
    expectNoKey('sessionStatusChip');

    // 输入禁用时连可交互的画面层都不挂载：这是「不再放行」在结构上的样子。
    expect(find.byKey(const Key('sessionVideoSurface')), findsNothing,
        reason: '会话已结束，可交互的画面层不该存在（它的存在就意味着点击会被转发）');
    // 即便在画面位置按下，也不许有任何事件离开页面。
    // COL-254：会话结束后「远程桌面」lane 不可能是开的，画面根本不挂载；
    // 按在画面区（背板中心）同一个位置，验证的仍是「这一下不会变成事件发出去」。
    final TestGesture gesture = await tester.startGesture(
      tester.getCenter(find.byKey(const Key('sessionVideoBox'))),
      kind: PointerDeviceKind.mouse,
    );
    await tester.pump();
    await gesture.up();
    await tester.pump();
    expect(events, isEmpty, reason: '会话已经结束，输入必须整体禁用（画面只读）');
  });

  // 会话级失败文案必须落到界面上。
  //
  // FAILED 事件以前只进日志：用户看到的是「已结束」三个字加一张冻住的画面，
  // 看不到「配对认证失败 / 证书不匹配」这类真正能照做的话。
  // NYCD-433 批 1（D4）：失败原因改由状态胶囊持有（失败卡退役）。
  testWidgets('会话失败原因显示在状态胶囊里', (WidgetTester tester) async {
    await pumpSessionShellPage(
      tester,
      session: liveSession('设备 A', running: false),
      live: const SessionLiveState(
        sessionRunning: false,
        sessionError: '配对认证失败',
      ),
      enterCapture: false,
    );

    final Finder capsule = find.byKey(const Key('sessionStatusCapsule'));
    expect(capsule, findsOneWidget);
    expect(
      find.descendant(of: capsule, matching: find.text('配对认证失败')),
      findsOneWidget,
      reason: '失败原因必须能照做地显示（不再只进日志）',
    );
    expect(find.byKey(const Key('sessionFailureCard')), findsNothing,
        reason: '失败卡退役：同一件事不两处说');
  });

  // Q1：注入被拒/投递失败必须显示出来，并给出「可能是权限」的解释。
  // 没有这两个数，用户看到的就是「点了没反应」，而 UI 上没有任何线索。
  testWidgets('注入统计：被拒/投递失败显示数字并给出 UIPI 提示', (WidgetTester tester) async {
    await pumpSessionShellPage(
      tester,
      session: liveSession('设备 A'),
      onInput: (DesktopInputEvent _) => 0,
      live: const SessionLiveState(inputRejected: 3, inputDeliveryErrors: 1),
    );
    await openSessionMore(tester);

    expect(find.text('注入被拒：3'), findsOneWidget);
    expect(find.text('投递失败：1'), findsOneWidget);
    expectKey('sessionInputBlockedHint');
  });

  testWidgets('注入统计：全零时不显示警示', (WidgetTester tester) async {
    await pumpSessionShellPage(
      tester,
      session: liveSession('设备 A'),
      onInput: (DesktopInputEvent _) => 0,
      live: const SessionLiveState(),
    );
    await openSessionMore(tester);

    expect(find.text('注入被拒：0'), findsOneWidget);
    expectNoKey('sessionInputBlockedHint');
  });

  // ── IME 两处接线（I3）：焦点归属、物理按键透传、R-07 边界、BUSY 重试 ──
  //
  // 为什么这些只能在页面层测：缺陷的成因都在**装配**——ImeTextForwarder 自身
  // 逻辑完整，但页面上没人给它焦点、也没人驱动 retryPending()。单测那个 widget
  // 是测不出「没人调用」的。

  group('焦点归属：IME 落点必须是键盘事件的接收者', () {
    testWidgets('会话页挂载后 IME 落点拥有焦点', (WidgetTester tester) async {
      await pumpTextChannelPage(
        tester,
        events: <DesktopInputEvent>[],
        onText: (String _, int __, int ___) => 0,
      );

      final FocusNode node = imeField(tester).focusNode!;
      expect(
        node.hasFocus,
        isTrue,
        reason: '输入法落点没有焦点，IME 就不会激活——中文输入整条链路失效',
      );
      expect(
        FocusManager.instance.primaryFocus,
        same(node),
        reason: '物理按键与 IME 必须是同一个焦点节点，否则两者会互相抢焦点',
      );
    });

    testWidgets('焦点在 IME 落点时物理按键仍走远端键盘通道', (
      WidgetTester tester,
    ) async {
      final List<DesktopInputEvent> events = <DesktopInputEvent>[];
      await pumpTextChannelPage(
        tester,
        events: events,
        onText: (String _, int __, int ___) => 0,
      );

      events.clear();
      await tester.sendKeyEvent(LogicalKeyboardKey.keyA);
      await tester.pump();

      expect(
        events.map((DesktopInputEvent event) => event.scanCode).toList(),
        <int>[0x1e, 0x1e],
        reason: '合焦点之后物理按键必须照旧透传（按下+抬起），否则键盘就死了',
      );
    });

    testWidgets('断开后重连：IME 落点重新拿到焦点', (WidgetTester tester) async {
      final List<DesktopInputEvent> events = <DesktopInputEvent>[];
      await pumpTextChannelPage(
        tester,
        events: events,
        onText: (String _, int __, int ___) => 0,
      );

      // 会话结束：落点不可用，焦点被系统拿走。
      await pumpTextChannelPage(
        tester,
        events: events,
        onText: (String _, int __, int ___) => 0,
        running: false,
      );
      FocusManager.instance.primaryFocus?.unfocus();
      await tester.pump();

      // 重连：落点必须自己把焦点拿回来，否则用户得先点一下页面才能打字。
      await pumpTextChannelPage(
        tester,
        events: events,
        onText: (String _, int __, int ___) => 0,
      );
      await tester.pump();

      expect(
        imeField(tester).focusNode!.hasFocus,
        isTrue,
        reason: '重连后不重新取焦点，输入法要等用户点一下才工作（R-06 同类问题）',
      );
    });
  });

  group('R-07：本地 IME 与物理按键的边界', () {
    testWidgets('组合中不转发物理按键（拼音串不能当按键灌到远端）', (
      WidgetTester tester,
    ) async {
      final List<DesktopInputEvent> events = <DesktopInputEvent>[];
      await pumpTextChannelPage(
        tester,
        events: events,
        onText: (String _, int __, int ___) => 0,
      );

      await imeUpdate(tester, 'nihao', composing: true);
      events.clear();
      await tester.sendKeyDownEvent(LogicalKeyboardKey.keyN);
      await tester.pump();

      expect(
        events,
        isEmpty,
        reason: '组合期间键盘归输入法：转发 n/i/h/a/o 会让远端先打出一串拼音',
      );
      // 抬起故意放行（否则组合前按下的键在远端卡住），先把它消化掉。
      await tester.sendKeyUpEvent(LogicalKeyboardKey.keyN);
      await tester.pump();

      // 选字上屏后键盘恢复转发。
      await imeUpdate(tester, '你好');
      events.clear();
      await tester.sendKeyEvent(LogicalKeyboardKey.keyA);
      await tester.pump();
      expect(events, isNotEmpty, reason: '组合结束后必须恢复转发，否则键盘一直不响应');
    });

    testWidgets('物理按键产生的字符不再经文本通道重发（避免双份）', (
      WidgetTester tester,
    ) async {
      final List<String> sent = <String>[];
      await pumpTextChannelPage(
        tester,
        events: <DesktopInputEvent>[],
        onText: (String text, int _, int __) {
          sent.add(text);
          return 0;
        },
      );

      // Windows 上按一个字符键会来两条消息：WM_KEYDOWN（→ 扫描码）与 WM_CHAR
      // （→ 落点文本框里的字符 → 文本通道）。widget 测试的假平台只模拟了前者，
      // 后者用平台文本通道补上——真机上它就是这一条路径。
      await tester.sendKeyDownEvent(LogicalKeyboardKey.keyA);
      await imeUpdate(tester, 'a');

      expect(
        sent,
        isEmpty,
        reason: 'A 已经走扫描码到达远端，文本通道再发一次远端就是「aa」',
      );
      expect(
        imeField(tester).controller!.text,
        '',
        reason: '落点内容必须回到远端基准，否则下一拍差分会把这份字符又发一遍',
      );

      // 下一帧之后标记失效：真正的输入法上屏照旧走文本通道。
      await tester.sendKeyUpEvent(LogicalKeyboardKey.keyA);
      await tester.pump();
      await imeUpdate(tester, 'nihao', composing: true);
      await imeUpdate(tester, '你好');
      expect(sent, <String>['你好'], reason: '标记只该吃掉物理按键那一份，不能误伤 IME 上屏');
    });

    testWidgets('输入法上屏（没有物理按键参与）照常走文本通道', (
      WidgetTester tester,
    ) async {
      final List<String> sent = <String>[];
      await pumpTextChannelPage(
        tester,
        events: <DesktopInputEvent>[],
        onText: (String text, int _, int __) {
          sent.add(text);
          return 0;
        },
      );

      await imeUpdate(tester, 'nihao', composing: true);
      await imeUpdate(tester, '你好');

      expect(sent, <String>['你好'], reason: '组合串不上屏，选中的字必须送达');
    });

    // NYCD-437：Windows 引擎选字上屏的真实时序是两条更新——先「结果串 + composing
    // 仍覆盖它」，再「文本不变、composing 收起」。第二条 EditableText 不调 onChanged，
    // 只靠 onChanged 的转发器会漏掉整段上屏，直到切英文再打字才补发。
    testWidgets('引擎时序：结果串带 composing 到达、随后 composing 收起 → 必须外发', (
      WidgetTester tester,
    ) async {
      final List<String> sent = <String>[];
      final List<DesktopInputEvent> events = <DesktopInputEvent>[];
      await pumpTextChannelPage(
        tester,
        events: events,
        onText: (String text, int _, int __) {
          sent.add(text);
          return 0;
        },
      );

      await imeUpdate(tester, 'nihao', composing: true);
      // GCS_RESULTSTR：结果串到达，composing 仍覆盖它。
      tester.testTextInput.updateEditingValue(const TextEditingValue(
        text: '你好',
        selection: TextSelection.collapsed(offset: 2),
        composing: TextRange(start: 0, end: 2),
      ));
      await tester.pump();
      expect(sent, isEmpty, reason: '结果串仍被 composing 覆盖时不能上屏');

      // 组合中物理键仍归输入法。
      events.clear();
      await tester.sendKeyDownEvent(LogicalKeyboardKey.keyN);
      await tester.pump();
      expect(events, isEmpty, reason: 'composing 未收起前物理键不能灌到远端');
      await tester.sendKeyUpEvent(LogicalKeyboardKey.keyN);
      await tester.pump();

      // WM_IME_ENDCOMPOSITION：文本不变、composing 收起。
      tester.testTextInput.updateEditingValue(const TextEditingValue(
        text: '你好',
        selection: TextSelection.collapsed(offset: 2),
      ));
      await tester.pump();
      expect(sent, <String>['你好'], reason: '选字上屏必须立即外发，不能等切英文');

      // 组合结束后物理键恢复转发。
      events.clear();
      await tester.sendKeyEvent(LogicalKeyboardKey.keyA);
      await tester.pump();
      expect(events, isNotEmpty, reason: '上屏后键盘必须恢复转发');
    });
  });

  group('BUSY 重试：页面帧回调驱动，且有退避上限', () {
    testWidgets('session.text 返回 BUSY 时页面自己重试，重试次数有上限', (
      WidgetTester tester,
    ) async {
      int calls = 0;
      await pumpTextChannelPage(
        tester,
        events: <DesktopInputEvent>[],
        onText: (String _, int __, int ___) {
          calls++;
          return nycdeskErrBusy;
        },
      );

      await imeUpdate(tester, '你好');
      expect(calls, 1, reason: '上屏那一次是正常发送（失败）');

      // 页面自己驱动重试：不给任何新的输入，只让帧与定时器跑。
      for (int i = 0; i < 30; i++) {
        await tester.pump(const Duration(milliseconds: 50));
      }
      expect(
        calls,
        1 + kImeRetryMaxAttempts,
        reason: 'BUSY 必须重试（丢一次就是永久缺字），但次数要有上限',
      );

      // 再等更久：必须停手，不能变成每帧死循环。
      for (int i = 0; i < 40; i++) {
        await tester.pump(const Duration(milliseconds: 200));
      }
      expect(
        calls,
        1 + kImeRetryMaxAttempts,
        reason: '退避上限到了必须停手并打日志，不许无限重试',
      );
    });

    testWidgets('重试成功后停手，不再多发', (WidgetTester tester) async {
      int calls = 0;
      await pumpTextChannelPage(
        tester,
        events: <DesktopInputEvent>[],
        onText: (String _, int __, int ___) {
          calls++;
          // 头两次 BUSY，第三次成功。
          return calls <= 2 ? nycdeskErrBusy : 0;
        },
      );

      await imeUpdate(tester, '你好');
      expect(calls, 1);

      for (int i = 0; i < 20; i++) {
        await tester.pump(const Duration(milliseconds: 50));
      }
      expect(calls, 3, reason: '成功之后必须停止重试（多发的每一条都是重复字符）');

      for (int i = 0; i < 20; i++) {
        await tester.pump(const Duration(milliseconds: 200));
      }
      expect(calls, 3);
    });
  });

  // 文本下发失败必须看得见。以前 `send_text` 的返回值被整条链路丢掉：用户敲字、
  // 远端没反应、界面一片安静——Linux 宿主缺 Text() 时这层静默把缺陷瞒了一整天。
  testWidgets('文本下发失败时会话页显示错误码，恢复后自动收起', (WidgetTester tester) async {
    int rc = -3;
    final List<String> sent = <String>[];
    await pumpTextChannelPage(
      tester,
      events: <DesktopInputEvent>[],
      onText: (String text, int _, int __) {
        sent.add(text);
        return rc;
      },
    );
    expect(find.byKey(const Key('sessionTextErrorBanner')), findsNothing,
        reason: '还没发过文本就不该有错误条');

    await imeUpdate(tester, '你好');
    expect(sent, <String>['你好']);
    expect(find.byKey(const Key('sessionTextErrorBanner')), findsOneWidget,
        reason: '失败必须显示，不能静默吞掉');
    expect(find.textContaining('错误码 -3'), findsOneWidget,
        reason: '要给出具体错误码，否则排查不知道卡在哪一层');

    // 恢复：下一次成功下发就收起错误条（不让用户永远看着一条过期告警）。
    rc = 0;
    await imeUpdate(tester, '你好啊');
    await tester.pump();
    expectNoKey('sessionTextErrorBanner');
  });
}
