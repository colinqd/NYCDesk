// 浮动控制面板：目标屏 / 连接详情 / 键盘输入 / 两个独立开关。
//
// 这里守四类契约：
//   1. 目标屏与 dock 时代同一套判据（单屏不出入口、主屏下发 0、副屏下发真实 id）；
//   2. 面板可拖、可收，位置以**归一化**坐标交回给页面（页面负责落盘）；
//   3. 键盘输入走 `session.text`（Unicode），不是扫描码；

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/ffi.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_gateway.dart';
import 'package:nycdesk_desktop_ui/src/session/control_panel.dart';
import 'package:nycdesk_desktop_ui/src/session/media_lanes.dart';
import 'package:nycdesk_desktop_ui/src/theme/desktop_theme.dart';
import 'support/expect_keys.dart';
import 'support/window.dart';

const RemoteDisplay kPrimary = RemoteDisplay(
  id: 1, x: 0, y: 0, width: 1920, height: 1080, scale: 1.0,
);
const RemoteDisplay kSide = RemoteDisplay(
  id: 2, x: 1920, y: 0, width: 2560, height: 1440, scale: 1.25,
);

const SessionSummary kSession = SessionSummary(
  host: '127.0.0.1',
  port: 47777,
  deviceName: '原生会话（FFI v1）',
  transport: SessionTransport.tls,
  pinSourceLabel: '开发信任值',
  nativeBacked: true,
  textureId: 7,
  textureRegistered: true,
  sessionRunning: true,
  persistent: true,
  remoteWidth: 1920,
  remoteHeight: 1080,
);

/// 把面板放进一个固定尺寸的视口里（拖动/折行都依赖真实约束）。
Future<void> pumpPanel(
  WidgetTester tester, {
  ControlPanelLayout layout = const ControlPanelLayout(),
  List<RemoteDisplay> displays = const <RemoteDisplay>[],
  int selectedDisplayId = 0,
  ValueChanged<int>? onSelectDisplay,
  ValueChanged<ControlPanelLayout>? onLayoutChanged,
  MediaLanes? media,
  Future<void> Function(MediaLane lane)? onToggleLane,
  bool mediaEnabled = false,
  VoidCallback? onOpenFileManager,
  void Function(String text, int replaceLen)? onText,
  bool textEnabled = false,
  String textDisabledHint = '文本通道不可用',
  bool localImeEnabled = false,
  ValueChanged<bool>? onLocalImeChanged,
  SessionSummary session = kSession,
  Size size = const Size(1000, 700),
}) async {
  useFixedWindow(tester, size);
  await tester.pumpWidget(
    MaterialApp(
      home: Scaffold(
        body: SizedBox(
          width: size.width,
          height: size.height,
          child: Stack(
            children: <Widget>[
              ControlPanel(
                layout: layout,
                onLayoutChanged: onLayoutChanged ?? (ControlPanelLayout _) {},
                session: session,
                displays: displays,
                selectedDisplayId: selectedDisplayId,
                onSelectDisplay: onSelectDisplay,
                onText: onText,
                textEnabled: textEnabled,
                textDisabledHint: textDisabledHint,
                localImeEnabled: localImeEnabled,
                onLocalImeChanged: onLocalImeChanged,
                media: media,
                onToggleLane: onToggleLane,
                mediaEnabled: mediaEnabled,
                onOpenFileManager: onOpenFileManager,
              ),
            ],
          ),
        ),
      ),
    ),
  );
  await tester.pump();
}

void main() {
  // -------------------------------------------------------------------------
  // 目标屏（从 dock 迁到面板，判据不变）
  // -------------------------------------------------------------------------
  group('目标屏', () {
    testWidgets('单屏与空屏表都不显示选择入口', (WidgetTester tester) async {
      await pumpPanel(tester);
      expectNoKey('sessionDisplayMenu');

      await pumpPanel(tester, displays: const <RemoteDisplay>[kPrimary]);
      expectNoKey('sessionDisplayMenu');
    });

    testWidgets('两块屏时出现入口，标签是当前屏；选副屏下发真实 id', (WidgetTester tester) async {
      final List<int> picked = <int>[];
      await pumpPanel(
        tester,
        displays: const <RemoteDisplay>[kPrimary, kSide],
        onSelectDisplay: picked.add,
      );
      expectKey('sessionDisplayMenu');
      expect(
        tester.widget<Text>(find.byKey(const Key('sessionDisplayLabel'))).data,
        '主屏 1920×1080',
      );

      await tester.tap(find.byKey(const Key('sessionDisplayMenu')));
      await tester.pumpAndSettle();
      await tester.tap(find.text('屏2 2560×1440 · 125%'));
      await tester.pumpAndSettle();
      expect(picked, <int>[2]);
    });

    testWidgets('已选副屏时标签跟着变，选回主屏下发 0', (WidgetTester tester) async {
      final List<int> picked = <int>[];
      await pumpPanel(
        tester,
        displays: const <RemoteDisplay>[kPrimary, kSide],
        selectedDisplayId: 2,
        onSelectDisplay: picked.add,
      );
      expect(
        tester.widget<Text>(find.byKey(const Key('sessionDisplayLabel'))).data,
        '屏2 2560×1440 · 125%',
      );

      await tester.tap(find.byKey(const Key('sessionDisplayMenu')));
      await tester.pumpAndSettle();
      await tester.tap(find.text('主屏 1920×1080'));
      await tester.pumpAndSettle();
      expect(picked, <int>[0]);
    });

    testWidgets('网关没有切屏通道（老 DLL）时不给入口', (WidgetTester tester) async {
      await pumpPanel(tester, displays: const <RemoteDisplay>[kPrimary, kSide]);
      expectNoKey('sessionDisplayMenu');
      // 「没有坏东西」的断言必须配「好东西存在」：面板本身必须在。
      expectKey('controlPanel');
    });
  });

  // -------------------------------------------------------------------------
  // 拖动 / 收起 / 归一化位置
  // -------------------------------------------------------------------------
  group('拖动与收起', () {
    testWidgets('拖动把手把位移折算成视口比例交回页面', (WidgetTester tester) async {
      ControlPanelLayout? latest;
      await pumpPanel(tester, onLayoutChanged: (ControlPanelLayout value) => latest = value);

      final Offset before = tester.getTopLeft(find.byKey(const Key('controlPanel')));
      // 往右下拖：面板默认在左上角，向左拖会被 0..1 的夹取吃掉（那是另一条断言）。
      await tester.drag(find.byKey(const Key('controlPanelDragHandle')), const Offset(100, 70));
      await tester.pump();

      expect(latest, isNotNull);
      // 1000×700 视口：+100px → +0.1，+70px → +0.1。
      expect(latest!.x, closeTo(0.02 + 0.1, 0.001));
      expect(latest!.y, closeTo(0.04 + 0.1, 0.001));
      expect(latest!.collapsed, isFalse);

      // 位置真的变了（不是只回调没画）：面板向左下移动。
      await pumpPanel(tester, layout: latest!);
      final Offset after = tester.getTopLeft(find.byKey(const Key('controlPanel')));
      expect(after.dx, greaterThan(before.dx));
      expect(after.dy, greaterThan(before.dy));
    });

    testWidgets('收起后只剩标题栏，且标题仍报传输与目标屏', (WidgetTester tester) async {
      ControlPanelLayout? latest;
      await pumpPanel(
        tester,
        displays: const <RemoteDisplay>[kPrimary],
        onLayoutChanged: (ControlPanelLayout value) => latest = value,
      );
      expect(find.text('连接详情'), findsOneWidget);

      await tester.tap(find.byKey(const Key('controlPanelCollapse')));
      await tester.pump();
      expect(latest!.collapsed, isTrue);

      await pumpPanel(
        tester,
        layout: latest!,
        displays: const <RemoteDisplay>[kPrimary],
      );
      expect(find.text('连接详情'), findsNothing);
      final String title =
          tester.widget<Text>(find.byKey(const Key('controlPanelTitle'))).data ?? '';
      expect(title, contains('TLS 1.3'));
      expect(title, contains('主屏 1920×1080'));
    });
  });

  // -------------------------------------------------------------------------
  // 键盘输入（session.text）
  // -------------------------------------------------------------------------
  group('键盘输入', () {
    testWidgets('点发送把整段文本交给文本通道，并清空输入框', (WidgetTester tester) async {
      final List<({String text, int replaceLen})> sent = <({String text, int replaceLen})>[];
      await pumpPanel(
        tester,
        textEnabled: true,
        onText: (String text, int replaceLen) => sent.add((text: text, replaceLen: replaceLen)),
      );

      await tester.enterText(find.byKey(const Key('controlPanelText')), '你好，远端');
      await tester.tap(find.byKey(const Key('controlPanelSend')));
      await tester.pump();

      expect(sent, <({String text, int replaceLen})>[(text: '你好，远端', replaceLen: 0)]);
      expect(find.text('你好，远端'), findsNothing, reason: '发送成功后清空，避免重复发送');
    });

    testWidgets('文本通道不可用时输入框与发送按钮都禁用', (WidgetTester tester) async {
      await pumpPanel(tester);
      final TextField field =
          tester.widget<TextField>(find.byKey(const Key('controlPanelText')));
      expect(field.enabled, isFalse);
      final IconButton send =
          tester.widget<IconButton>(find.byKey(const Key('controlPanelSend')));
      expect(send.onPressed, isNull);
    });

    testWidgets('不可用提示按成因区分：不是一律写「文本通道不可用」', (WidgetTester tester) async {
      await pumpPanel(tester, textDisabledHint: '点击画面接管键盘后可用');
      expect(find.text('点击画面接管键盘后可用'), findsOneWidget);
      expect(find.text('文本通道不可用'), findsNothing);
    });
  });

  // -------------------------------------------------------------------------
  // 断开
  // -------------------------------------------------------------------------
  testWidgets('控制面板不再有诊断叠层开关（用户 2026-12-14 明令删除）', (WidgetTester tester) async {
    await pumpPanel(tester);
    expect(find.byKey(const Key('controlPanelDiagnostics')), findsNothing);
  });

  testWidgets('断开入口只有一处：面板里没有第二枚「断开连接」',
      (WidgetTester tester) async {
    // 用户 2026-12-19 04:31 拍板：面板里那枚删掉，只留页面上常驻的红主入口。
    // 同一个动作两处入口，用户要在面板收起/拖动之后重新找一遍——而面板本来是可收起的，
    // 它不该是唯一出口，也不该是第二个出口。
    await pumpPanel(tester);
    expect(find.byKey(const Key('controlPanelDisconnect')), findsNothing);
    expect(find.text('断开连接'), findsNothing);
    // 面板里其它开关不受影响（删的是那一个按钮，不是整块设置）：
    // 带输入法回调的面板里，那枚开关照旧在。
    await pumpPanel(tester, localImeEnabled: true, onLocalImeChanged: (bool _) {});
    expectKey('controlPanelLocalIme');
    expect(find.text('断开连接'), findsNothing);
  });

  // -------------------------------------------------------------------------
  // 三态语言（用户 2026-12-19：主控端会话页参照被控端统一）
  //
  // 被控端用一套固定颜色说状态：绿 = 正在工作 / 蓝 = 可以按的动作 / 红 = 停止。
  // 面板里"通道开着"原来用主题蓝，与工具栏那枚绿图标是两套语言。
  // -------------------------------------------------------------------------

  testWidgets('通道开关打开时轨道是绿（绿=这一路正在工作）', (WidgetTester tester) async {
    final MediaLanes lanes = MediaLanes();
    lanes.begin(MediaLane.desktop);
    lanes.succeed(MediaLane.desktop);
    await pumpPanel(
      tester,
      media: lanes,
      onToggleLane: (MediaLane lane) async {},
      mediaEnabled: true,
    );
    final SwitchListTile row =
        tester.widget<SwitchListTile>(find.byKey(const Key('controlChannel_desktop')));
    expect(row.value, isTrue);
    expect(row.activeTrackColor, kSuccess);
  });

  // -------------------------------------------------------------------------
  // 布局持久化（纯值逻辑）
  // -------------------------------------------------------------------------
  group('布局解析', () {
    test('往返：encode/decode 保持归一化位置与收起态', () {
      const ControlPanelLayout layout = ControlPanelLayout(x: 0.25, y: 0.5, collapsed: true);
      final ControlPanelLayout back = ControlPanelLayout.decode(layout.encode());
      expect(back.x, 0.25);
      expect(back.y, 0.5);
      expect(back.collapsed, isTrue);
    });

    test('越界/手改值夹回 0..1，坏 JSON 回默认位置并报原因', () {
      final ControlPanelLayout clamped = ControlPanelLayout.decode(
          '{"schema":1,"left":-2,"top":9,"collapsed":false}');
      expect(clamped.x, 0.0);
      expect(clamped.y, 1.0);

      String? reason;
      final ControlPanelLayout broken = ControlPanelLayout.decode('{oops', onProblem: (String r) => reason = r);
      expect(broken.x, 0.02);
      expect(broken.y, 0.04);
      expect(reason, isNotNull);
    });

    test('更新版本的布局文件整体回默认（不猜字段含义）', () {
      String? reason;
      final ControlPanelLayout layout = ControlPanelLayout.decode(
        '{"schema":99,"left":0.1,"top":0.1,"collapsed":true}',
        onProblem: (String r) => reason = r,
      );
      expect(layout.collapsed, isFalse);
      expect(reason, contains('schema'));
    });

    test('内存 store 记住最近一次布局', () async {
      final MemoryControlPanelLayoutStore store = MemoryControlPanelLayoutStore();
      expect((await store.load()).x, 0.02);
      await store.save(const ControlPanelLayout(x: 0.3, y: 0.2, collapsed: true));
      final ControlPanelLayout loaded = await store.load();
      expect(loaded.x, 0.3);
      expect(loaded.y, 0.2);
      expect(loaded.collapsed, isTrue);
    });
  });

  // -------------------------------------------------------------------------
  // 本次通道（NYCD-189：从配对页的「详情」卡搬到会话里，因为连上之后连接页就不在了）
  // -------------------------------------------------------------------------
  testWidgets('经信令的会话：连接详情里写「通道 + 信令服务器 pin + lookup」', (WidgetTester tester) async {
    const SessionSummary signaling = SessionSummary(
      host: '10.0.0.5',
      port: 7812,
      deviceName: '被控端 A',
      transport: SessionTransport.tls,
      pinSourceLabel: '服务器下发（lookup）',
      nativeBacked: true,
      remoteWidth: 1920,
      remoteHeight: 1080,
      signaling: SignalingInfo(
        server: '100.27.204.28:8443',
        endpoint: '10.0.0.5:7812',
        serverPinVerified: true,
        lookupMs: 42,
        channel: SignalChannelCode.punch,
      ),
    );
    await pumpPanel(tester, session: signaling);

    expect(find.text('通道：打洞 · 信令服务器 pin 已校验 · lookup 42ms'), findsOneWidget);
    // 这一行只说会话自己的事实，不复述会话通道：TLS 那一行已经在上方。
    expect(find.textContaining('TLS 1.3'), findsWidgets);
  });

  testWidgets('直连的会话没有「通道」这一行（不给一个假的中继/打洞结论）',
      (WidgetTester tester) async {
    await pumpPanel(tester);
    expectNoKey('controlPanelChannel');
    expect(find.textContaining('通道：'), findsNothing);
  });

  // -------------------------------------------------------------------------
  // 「通道」卡（用户 2026-12-18：桌面主控页以 Android 会话控制页为基准）
  // -------------------------------------------------------------------------
  group('通道卡', () {
    testWidgets('只画桌面上真通的两路，文件是按钮', (WidgetTester tester) async {
      final MediaLanes lanes = MediaLanes();
      final List<MediaLane> toggled = <MediaLane>[];
      int opened = 0;
      await pumpPanel(
        tester,
        media: lanes,
        onToggleLane: (MediaLane lane) async => toggled.add(lane),
        mediaEnabled: true,
        onOpenFileManager: () => opened++,
      );

      expectKey('controlPanelChannels');
      // 远程桌面 → 摄像头：桌面上真有实现的两路，顺序与 Android 那张表一致。
      double? previousTop;
      for (final MediaLane lane in <MediaLane>[MediaLane.desktop, MediaLane.camera]) {
        final Finder tile = find.byKey(Key('controlChannel_${lane.name}'));
        expect(tile, findsOneWidget);
        expect(tester.widget<SwitchListTile>(tile).value, lanes.statusOf(lane).isOn,
            reason: '开关状态读真实 lane 状态，不自己另存一份');
        expect(find.descendant(of: tile, matching: find.byType(Switch)), findsOneWidget,
            reason: '通道行是开关，不是按钮');
        final double top = tester.getTopLeft(tile).dy;
        expect(previousTop == null || top > previousTop, isTrue,
            reason: '${lane.name} 必须排在上一行下面');
        previousTop = top;
      }
      // 声音/静音在桌面上没有 lane 实现（点了必然失败），卡里那两个真按钮才是入口：
      // 同一个能力只允许一个入口，所以这里不许再出一条开关。
      expectNoKey('controlChannel_audio');
      expectNoKey('controlChannel_mute');

      expect(
        find.ancestor(
          of: find.text('打开文件管理'),
          matching: find.byWidgetPredicate((Widget w) => w is TextButton),
        ),
        findsOneWidget,
        reason: '与 Android「打开」同一个形态：按钮，不是开关',
      );
      await tester.tap(find.byKey(const Key('controlPanelFileManager')));
      await tester.pump();
      expect(opened, 1, reason: '文件入口必须真的打开文件管理，不是只改个状态');

      await tester.tap(find.byKey(const Key('controlChannel_camera')));
      await tester.pump();
      expect(toggled, <MediaLane>[MediaLane.camera],
          reason: '通道卡与工具栏走同一个 _toggleLane：两处入口一条实现');
    });

    testWidgets('会话没连上时通道开关置灰但仍看得见', (WidgetTester tester) async {
      final MediaLanes lanes = MediaLanes();
      await pumpPanel(
        tester,
        media: lanes,
        onToggleLane: (MediaLane lane) async {},
        mediaEnabled: false,
        onOpenFileManager: () {},
      );
      final SwitchListTile row =
          tester.widget<SwitchListTile>(find.byKey(const Key('controlChannel_camera')));
      expect(row.onChanged, isNull,
          reason: '没连上就点不动的开关必须置灰，不能点了静默无反应');
    });

    testWidgets('starting 写成「正在打开…」并置灰，不冒充不可用', (WidgetTester tester) async {
      final MediaLanes lanes = MediaLanes();
      lanes.begin(MediaLane.camera);
      await pumpPanel(
        tester,
        media: lanes,
        onToggleLane: (MediaLane lane) async {},
        mediaEnabled: true,
        onOpenFileManager: () {},
      );
      expect(find.text('正在打开…'), findsOneWidget);
      expect(find.text('不可用'), findsNothing,
          reason: '进行中不是不可用：媒体状态里 reason 只对 failed 有意义');
      final SwitchListTile row =
          tester.widget<SwitchListTile>(find.byKey(const Key('controlChannel_camera')));
      expect(row.value, isFalse);
      expect(row.onChanged, isNull, reason: '正在启动时再点一次只会打架');
    });

    testWidgets('failed 显示真实原因，并且可以再点一次', (WidgetTester tester) async {
      final MediaLanes lanes = MediaLanes();
      final List<MediaLane> toggled = <MediaLane>[];
      lanes.begin(MediaLane.camera);
      lanes.fail(MediaLane.camera, '被控端没有摄像头');
      await pumpPanel(
        tester,
        media: lanes,
        onToggleLane: (MediaLane lane) async => toggled.add(lane),
        mediaEnabled: true,
        onOpenFileManager: () {},
      );
      expect(find.text('被控端没有摄像头'), findsOneWidget);
      final SwitchListTile row =
          tester.widget<SwitchListTile>(find.byKey(const Key('controlChannel_camera')));
      expect(row.value, isFalse);
      expect(row.onChanged, isNotNull, reason: '失败之后必须能再试一次');
      await tester.tap(find.byKey(const Key('controlChannel_camera')));
      await tester.pump();
      expect(toggled, <MediaLane>[MediaLane.camera]);
    });

    testWidgets('只有文件入口时只有标题和按钮，不画空开关行', (WidgetTester tester) async {
      await pumpPanel(tester, onOpenFileManager: () {});
      expectKey('controlPanelChannels');
      expectKey('controlPanelFileManager');
      expectNoKey('controlChannel_desktop');
    });

    testWidgets('视口比面板矮时面板不越出下缘（否则底部按钮点不到）', (WidgetTester tester) async {
      final MediaLanes lanes = MediaLanes();
      await pumpPanel(
        tester,
        size: const Size(1200, 300),
        media: lanes,
        onToggleLane: (MediaLane lane) async {},
        mediaEnabled: true,
        onOpenFileManager: () {},
      );
      final Rect panel = tester.getRect(find.byKey(const Key('controlPanel')));
      expect(panel.bottom, lessThanOrEqualTo(300.0),
          reason: '面板必须留在视口里：内容超了要靠面板内部滚动，不能把底部按钮挤出屏幕');
    });

    testWidgets('没有媒体通道也没有文件入口时整段不出现（不留空标题）', (WidgetTester tester) async {
      await pumpPanel(tester);
      expectNoKey('controlPanelChannels');
      expectNoKey('controlPanelFileManager');
    });
  });
}
