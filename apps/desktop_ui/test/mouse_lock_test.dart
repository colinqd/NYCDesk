import 'package:flutter/gestures.dart';
import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/cursor_clip.dart';
import 'package:nycdesk_desktop_ui/native/desktop_native.dart';
import 'package:nycdesk_desktop_ui/native/relative_pointer.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_gateway.dart';
import 'package:nycdesk_desktop_ui/src/session/mouse_lock.dart';
import 'package:nycdesk_desktop_ui/src/session/session_shell_page.dart';

/// 记录调用顺序的假夹取：顺序本身就是被测对象（先起通道再夹取、失败要撤）。
class FakeCursorClip implements CursorClip {
  FakeCursorClip({this.applyResult = true});

  bool applyResult;
  final List<Rect> sets = <Rect>[];
  int clears = 0;

  Rect? get lastRect => sets.isEmpty ? null : sets.last;

  @override
  Future<bool> set(Rect physicalClientRect) async {
    sets.add(physicalClientRect);
    return applyResult;
  }

  @override
  Future<void> clear() async {
    clears++;
  }
}

class FakeTransport implements RelativePointerTransport {
  FakeTransport({this.startResult = true});

  bool startResult;
  final List<String> calls = <String>[];

  int get starts => calls.where((String c) => c == 'start').length;
  int get stops => calls.where((String c) => c == 'stop').length;

  @override
  bool start() {
    calls.add('start');
    return startResult;
  }

  @override
  void stop() => calls.add('stop');
}

/// 「真实连接中」的会话摘要（`inputEnabled` 要求 nativeBacked + sessionRunning + onInput）。
SessionSummary liveSession() => const SessionSummary(
      host: '127.0.0.1',
      port: 3389,
      deviceName: '设备',
      tlsVersion: '已协商',
      pinStatus: '已校验',
      nativeBacked: true,
      textureId: 42,
      textureRegistered: true,
      sessionRunning: true,
    );

void main() {
  const Rect rect = Rect.fromLTRB(10, 20, 410, 320);
  const Rect moved = Rect.fromLTRB(30, 40, 430, 340);

  group('MouseLock 状态机', () {
    test('锁定顺序：先起位移通道，再上夹取', () async {
      final FakeCursorClip clip = FakeCursorClip();
      final FakeTransport transport = FakeTransport();
      final MouseLock lock = MouseLock(clip: clip, transport: transport);

      expect(await lock.lock(rect), isTrue);
      expect(transport.starts, 1, reason: '夹取前必须已有位移通道，否则光标被关住而远端不动');
      expect(clip.sets.single, rect);
      expect(lock.locked, isTrue);
    });

    test('位移通道起不来 → 不夹取、不锁定（失败即关闭，不留半个状态）', () async {
      final FakeCursorClip clip = FakeCursorClip();
      final FakeTransport transport = FakeTransport(startResult: false);
      final MouseLock lock = MouseLock(clip: clip, transport: transport);

      expect(await lock.lock(rect), isFalse);
      expect(clip.sets, isEmpty, reason: '通道没起来就夹取，等于把鼠标关进窗口里');
      expect(lock.locked, isFalse);
    });

    test('夹取被系统拒绝 → 停掉通道、不锁定', () async {
      final FakeCursorClip clip = FakeCursorClip(applyResult: false);
      final FakeTransport transport = FakeTransport();
      final MouseLock lock = MouseLock(clip: clip, transport: transport);

      expect(await lock.lock(rect), isFalse);
      expect(transport.stops, 1, reason: '夹取失败必须把已起的通道停掉');
      expect(lock.locked, isFalse);
    });

    test('退化矩形不锁（窗口最小化时的 0 宽高）', () async {
      final FakeCursorClip clip = FakeCursorClip();
      final FakeTransport transport = FakeTransport();
      final MouseLock lock = MouseLock(clip: clip, transport: transport);

      expect(await lock.lock(const Rect.fromLTWH(5, 5, 0, 0)), isFalse);
      expect(transport.starts, 0);
      expect(clip.sets, isEmpty);
    });

    test('解锁停通道并清夹取，且幂等', () async {
      final FakeCursorClip clip = FakeCursorClip();
      final FakeTransport transport = FakeTransport();
      final MouseLock lock = MouseLock(clip: clip, transport: transport);
      await lock.lock(rect);

      await lock.unlock();
      expect(lock.locked, isFalse);
      expect(transport.stops, 1);
      expect(clip.clears, 1);

      // 第二次解锁仍然清一次：残留夹取只有 clear 能救，重复调用必须无害。
      await lock.unlock();
      expect(clip.clears, 2);
      expect(transport.stops, 2);
    });

    test('布局变化：只在矩形真的变了才重新夹取', () async {
      final FakeCursorClip clip = FakeCursorClip();
      final FakeTransport transport = FakeTransport();
      final MouseLock lock = MouseLock(clip: clip, transport: transport);
      await lock.lock(rect);

      await lock.updateRect(rect);
      expect(clip.sets.length, 1, reason: '同一矩形重复夹取没有意义');

      await lock.updateRect(moved);
      expect(clip.sets.length, 2);
      expect(clip.lastRect, moved);
    });

    test('重新夹取失败 → 整体退出锁定', () async {
      final FakeCursorClip clip = FakeCursorClip();
      final FakeTransport transport = FakeTransport();
      final MouseLock lock = MouseLock(clip: clip, transport: transport);
      await lock.lock(rect);

      clip.applyResult = false;
      await lock.updateRect(moved);
      expect(lock.locked, isFalse);
      expect(clip.clears, 1);
    });

    test('前台探针：不在前台就解锁', () async {
      final FakeCursorClip clip = FakeCursorClip();
      final FakeTransport transport = FakeTransport();
      final MouseLock lock = MouseLock(clip: clip, transport: transport);
      await lock.lock(rect);

      await lock.checkForeground(isForeground: true);
      expect(lock.locked, isTrue);

      await lock.checkForeground(isForeground: false);
      expect(lock.locked, isFalse);
      expect(clip.clears, 1);
    });

    test('锁定态变化会通知 UI', () async {
      final FakeCursorClip clip = FakeCursorClip();
      final FakeTransport transport = FakeTransport();
      final List<bool> changes = <bool>[];
      final MouseLock lock = MouseLock(
        clip: clip,
        transport: transport,
        onChanged: changes.add,
      );

      await lock.lock(rect);
      await lock.unlock();
      expect(changes, <bool>[true, false]);
    });

    test('dispose 也清夹取（销毁路径不能留残留）', () async {
      final FakeCursorClip clip = FakeCursorClip();
      final FakeTransport transport = FakeTransport();
      final MouseLock lock = MouseLock(clip: clip, transport: transport);
      await lock.lock(rect);

      lock.dispose();
      await Future<void>.delayed(Duration.zero);
      expect(clip.clears, 1);
      expect(transport.stops, 1);
    });
  });

  group('会话页锁定交互', () {
    testWidgets('点锁定：夹取矩形按 devicePixelRatio 转成物理像素',
        (WidgetTester tester) async {
      tester.view.devicePixelRatio = 2.0;
      tester.view.physicalSize = const Size(1280, 1600);
      addTearDown(tester.view.reset);

      final FakeCursorClip clip = FakeCursorClip();
      final FakeTransport transport = FakeTransport();
      final List<DesktopInputEvent> events = <DesktopInputEvent>[];

      await tester.pumpWidget(MaterialApp(
        home: SessionShellPage(
          session: liveSession(),
          onDisconnect: () {},
          onInput: (DesktopInputEvent event) {
            events.add(event);
            return 0;
          },
          cursorClip: clip,
          relativePointer: transport,
        ),
      ));
      await tester.pump();

      await tester.tap(find.byKey(const Key('sessionMouseLock')));
      await tester.pump();

      expect(transport.starts, 1, reason: '锁定必须同时打开相对位移通道');
      expect(clip.lastRect, isNotNull);
      final Rect applied = clip.lastRect!;
      final Rect box = tester.getRect(find.byKey(const Key('sessionVideoBox')));
      // 逻辑坐标 → 物理坐标：原点乘 dpr，宽高不超过背板。
      expect(applied.left, closeTo(box.left * 2, 2),
          reason: '矩形必须是物理像素（runner 只做 ClientToScreen）');
      expect(applied.width, lessThanOrEqualTo(box.width * 2 + 2));
      expect(applied.width, greaterThan(0));

      // 锁定态：本地光标隐藏（否则用户以为那个指针就是远端光标）。
      final MouseRegion region = tester.widget<MouseRegion>(
        find.descendant(
          of: find.byKey(const Key('sessionVideoSurface')),
          matching: find.byType(MouseRegion),
        ),
      );
      expect(region.cursor, SystemMouseCursors.none);

      // 锁定态：绝对位移不再发（位移由 native 的 Raw Input 直送）。
      events.clear();
      final TestGesture gesture =
          await tester.createGesture(kind: PointerDeviceKind.mouse);
      await gesture.addPointer(location: box.center);
      await gesture.moveTo(box.center + const Offset(20, 10));
      await tester.pump();
      expect(
        events.where((DesktopInputEvent e) => e.kind == desktopInputMouseMove),
        isEmpty,
        reason: '锁定态发绝对位移会和相对增量互相拉扯',
      );
      await gesture.removePointer();

      await tester.pumpWidget(const SizedBox());
    });

    testWidgets('Esc 退出锁定并清夹取，且不再转发给远端', (WidgetTester tester) async {
      tester.view.devicePixelRatio = 1.0;
      tester.view.physicalSize = const Size(1280, 1600);
      addTearDown(tester.view.reset);

      final FakeCursorClip clip = FakeCursorClip();
      final FakeTransport transport = FakeTransport();
      final List<DesktopInputEvent> events = <DesktopInputEvent>[];

      await tester.pumpWidget(MaterialApp(
        home: SessionShellPage(
          session: liveSession(),
          onDisconnect: () {},
          onInput: (DesktopInputEvent event) {
            events.add(event);
            return 0;
          },
          cursorClip: clip,
          relativePointer: transport,
        ),
      ));
      await tester.pump();
      await tester.tap(find.byKey(const Key('sessionMouseLock')));
      await tester.pump();
      expect(clip.lastRect, isNotNull);

      events.clear();
      await tester.sendKeyDownEvent(LogicalKeyboardKey.escape);
      await tester.pump();

      expect(clip.clears, 1, reason: 'Esc 必须清夹取');
      expect(transport.stops, 1);
      expect(
        events.where((DesktopInputEvent e) => e.scanCode == 0x01),
        isEmpty,
        reason: 'Esc 被本地消费：远端不该收到一个它没被要求处理的 Esc',
      );

      await tester.pumpWidget(const SizedBox());
    });

    testWidgets('应用失焦（生命周期离开 resumed）自动解锁', (WidgetTester tester) async {
      tester.view.devicePixelRatio = 1.0;
      tester.view.physicalSize = const Size(1280, 1600);
      addTearDown(tester.view.reset);

      final FakeCursorClip clip = FakeCursorClip();
      final FakeTransport transport = FakeTransport();

      await tester.pumpWidget(MaterialApp(
        home: SessionShellPage(
          session: liveSession(),
          onDisconnect: () {},
          onInput: (DesktopInputEvent _) => 0,
          cursorClip: clip,
          relativePointer: transport,
        ),
      ));
      await tester.pump();
      await tester.tap(find.byKey(const Key('sessionMouseLock')));
      await tester.pump();

      tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.inactive);
      await tester.pump();

      expect(clip.clears, 1, reason: 'Win32 不会替我们解除夹取，失焦必须自己清');
      expect(transport.stops, 1);

      tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
      await tester.pumpWidget(const SizedBox());
    });

    testWidgets('会话结束（输入通道消失）自动解锁', (WidgetTester tester) async {
      tester.view.devicePixelRatio = 1.0;
      tester.view.physicalSize = const Size(1280, 1600);
      addTearDown(tester.view.reset);

      final FakeCursorClip clip = FakeCursorClip();
      final FakeTransport transport = FakeTransport();

      Widget build(int Function(DesktopInputEvent)? onInput) => MaterialApp(
            home: SessionShellPage(
              session: liveSession(),
              onDisconnect: () {},
              onInput: onInput,
              cursorClip: clip,
              relativePointer: transport,
            ),
          );

      await tester.pumpWidget(build((DesktopInputEvent _) => 0));
      await tester.pump();
      await tester.tap(find.byKey(const Key('sessionMouseLock')));
      await tester.pump();
      expect(clip.lastRect, isNotNull);

      // 输入通道消失 = 会话结束：锁定态必须解除。
      await tester.pumpWidget(build(null));
      await tester.pump();
      expect(clip.clears, greaterThanOrEqualTo(1));
      expect(transport.stops, greaterThanOrEqualTo(1));

      await tester.pumpWidget(const SizedBox());
    });

    testWidgets('没有原生通道时不显示锁定入口（预览/老 DLL）',
        (WidgetTester tester) async {
      tester.view.devicePixelRatio = 1.0;
      tester.view.physicalSize = const Size(1280, 1600);
      addTearDown(tester.view.reset);

      await tester.pumpWidget(MaterialApp(
        home: SessionShellPage(
          session: liveSession(),
          onDisconnect: () {},
          onInput: (DesktopInputEvent _) => 0,
        ),
      ));
      await tester.pump();

      expect(find.byKey(const Key('sessionMouseLock')), findsNothing);
    });
  });
}
