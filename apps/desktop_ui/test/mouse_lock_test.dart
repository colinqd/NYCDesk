import 'dart:async';

import 'package:flutter/gestures.dart';
import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/cursor_clip.dart';
import 'package:nycdesk_desktop_ui/native/desktop_native.dart';
import 'package:nycdesk_desktop_ui/native/relative_pointer.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_gateway.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_page.dart';
import 'package:nycdesk_desktop_ui/src/session/media_lanes.dart';
import 'package:nycdesk_desktop_ui/src/session/mouse_lock.dart';
import 'package:nycdesk_desktop_ui/src/session/session_shell_page.dart';
import 'support/expect_keys.dart';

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

/// 可挂起的假夹取：`set` 的完成时机由测试控制，用来复现 await 交错（D-06）。
class GatedCursorClip implements CursorClip {
  final List<Completer<bool>> sets = <Completer<bool>>[];
  int clears = 0;

  @override
  Future<bool> set(Rect physicalClientRect) {
    final Completer<bool> pending = Completer<bool>();
    sets.add(pending);
    return pending.future;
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
      transport: SessionTransport.tls,
      pinSourceLabel: '本地配置',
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

    test('lock 在途时 unlock：后到的夹取必须撤销，不留「夹着但未锁定」', () async {
      final GatedCursorClip clip = GatedCursorClip();
      final FakeTransport transport = FakeTransport();
      final MouseLock lock = MouseLock(clip: clip, transport: transport);

      final Future<bool> locking = lock.lock(rect);
      expect(clip.sets.length, 1);
      await lock.unlock();
      expect(lock.locked, isFalse);

      clip.sets.single.complete(true);
      expect(await locking, isFalse, reason: '已被 unlock 作废的 lock 不许报告成功');
      expect(lock.locked, isFalse);
      expect(clip.clears, 2, reason: 'unlock 清一次 + 后到的 set 再清一次');
    });

    test('updateRect 在途时 unlock：后到的夹取必须撤销', () async {
      final GatedCursorClip clip = GatedCursorClip();
      final FakeTransport transport = FakeTransport();
      final MouseLock lock = MouseLock(clip: clip, transport: transport);
      final Future<bool> locking = lock.lock(rect);
      clip.sets.last.complete(true);
      expect(await locking, isTrue);

      final Future<void> updating = lock.updateRect(moved);
      expect(clip.sets.length, 2);
      await lock.unlock();
      expect(lock.locked, isFalse);

      clip.sets.last.complete(true);
      await updating;
      expect(lock.locked, isFalse);
      expect(clip.clears, 2, reason: 'unlock 清一次 + 后到的 updateRect 再清一次');
    });

    test('lock 在途时 dispose：后到的夹取必须撤销', () async {
      final GatedCursorClip clip = GatedCursorClip();
      final FakeTransport transport = FakeTransport();
      final MouseLock lock = MouseLock(clip: clip, transport: transport);

      final Future<bool> locking = lock.lock(rect);
      lock.dispose();
      await Future<void>.delayed(Duration.zero);
      clip.sets.single.complete(true);

      expect(await locking, isFalse);
      expect(lock.locked, isFalse);
      expect(clip.clears, 2);
    });

    test('lock 在途时失焦：取消这次锁定', () async {
      final GatedCursorClip clip = GatedCursorClip();
      final FakeTransport transport = FakeTransport();
      final MouseLock lock = MouseLock(clip: clip, transport: transport);

      final Future<bool> locking = lock.lock(rect);
      await lock.checkForeground(isForeground: false);
      clip.sets.single.complete(true);

      expect(await locking, isFalse);
      expect(lock.locked, isFalse);
      expect(clip.clears, 2);
    });
  });

  group('会话页锁定交互', () {
    testWidgets('点锁定：夹取矩形按 devicePixelRatio 转成物理像素',
        (WidgetTester tester) async {
      final PageFixture page =
          await pumpSessionPage(tester, dpr: 2.0, remoteCursorBaked: true);

      await tester.tap(find.byKey(const Key('sessionMouseLock')));
      await tester.pump();

      expect(page.transport.starts, 1, reason: '锁定必须同时打开相对位移通道');
      final Rect? applied = page.clip.lastRect;
      expect(applied, isNotNull);
      final Rect box = tester.getRect(find.byKey(const Key('sessionVideoBox')));
      // 逻辑坐标 → 物理坐标：原点乘 dpr，宽高不超过背板。
      expect(applied!.left, closeTo(box.left * 2, 2),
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
      page.events.clear();
      final TestGesture gesture =
          await tester.createGesture(kind: PointerDeviceKind.mouse);
      await gesture.addPointer(location: box.center);
      await gesture.moveTo(box.center + const Offset(20, 10));
      await tester.pump();
      expect(
        page.events.where((DesktopInputEvent e) => e.kind == desktopInputMouseMove),
        isEmpty,
        reason: '锁定态发绝对位移会和相对增量互相拉扯',
      );
      await gesture.removePointer();

      await tester.pumpWidget(const SizedBox());
    });

    testWidgets('被控端没把光标画进画面时不隐藏本地光标（否则用户一个光标都看不见）',
        (WidgetTester tester) async {
      final PageFixture page = await pumpSessionPage(tester);
      await tester.tap(find.byKey(const Key('sessionMouseLock')));
      await tester.pump();
      expect(page.clip.lastRect, isNotNull, reason: '锁定本身仍然生效（夹取 + 相对位移）');

      final MouseRegion region = tester.widget<MouseRegion>(
        find.descendant(
          of: find.byKey(const Key('sessionVideoSurface')),
          matching: find.byType(MouseRegion),
        ),
      );
      expect(region.cursor, SystemMouseCursors.precise,
          reason: '画面里没有光标时藏掉本地的等于盲操作');
      expect(find.byKey(const Key('sessionMouseLockNoCursor')), findsOneWidget,
          reason: '界面要说清为什么本地光标还在');

      await tester.pumpWidget(const SizedBox());
    });

    testWidgets('Esc 退出锁定并清夹取，且不再转发给远端', (WidgetTester tester) async {
      final PageFixture page = await pumpSessionPage(tester);
      await tester.tap(find.byKey(const Key('sessionMouseLock')));
      await tester.pump();
      expect(page.clip.lastRect, isNotNull);

      page.events.clear();
      await tester.sendKeyDownEvent(LogicalKeyboardKey.escape);
      await tester.pump();

      expect(page.clip.clears, 1, reason: 'Esc 必须清夹取');
      expect(page.transport.stops, 1);
      expect(
        page.events.where((DesktopInputEvent e) => e.scanCode == 0x01),
        isEmpty,
        reason: 'Esc 被本地消费：远端不该收到一个它没被要求处理的 Esc',
      );

      await tester.pumpWidget(const SizedBox());
    });

    testWidgets('应用失焦（生命周期离开 resumed）自动解锁', (WidgetTester tester) async {
      final PageFixture page = await pumpSessionPage(tester);
      await tester.tap(find.byKey(const Key('sessionMouseLock')));
      await tester.pump();

      tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.inactive);
      await tester.pump();

      expect(page.clip.clears, 1, reason: 'Win32 不会替我们解除夹取，失焦必须自己清');
      expect(page.transport.stops, 1);

      tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
      await tester.pumpWidget(const SizedBox());
    });

    testWidgets('会话结束（输入通道消失）自动解锁', (WidgetTester tester) async {
      final PageFixture page = await pumpSessionPage(tester);
      await tester.tap(find.byKey(const Key('sessionMouseLock')));
      await tester.pump();
      expect(page.clip.lastRect, isNotNull);

      // 输入通道消失 = 会话结束：锁定态必须解除。
      await tester.pumpWidget(page.build(enableInput: false));
      await tester.pump();
      expect(page.clip.clears, greaterThanOrEqualTo(1));
      expect(page.transport.stops, greaterThanOrEqualTo(1));

      await tester.pumpWidget(const SizedBox());
    });

    testWidgets('没有原生通道时不显示锁定入口（预览/老 DLL）',
        (WidgetTester tester) async {
      await pumpSessionPage(tester, withNative: false);
      expectNoKey('sessionMouseLock');
    });

    testWidgets('关画面（lane off）后锁定入口仍在，矩形照常上报（443 medium 5）',
        (WidgetTester tester) async {
      final MediaLanes lanes = MediaLanes();
      final PageFixture page = await pumpSessionPage(tester, media: lanes);
      // 不点「远程桌面」：lane 停在默认 off（黑背板盲控面）。
      expect(find.byKey(const Key('sessionMouseLock')), findsOneWidget,
          reason: '锁定是输入侧能力：关画面后唯一解锁入口不能跟着画面一起消失');
      await tester.tap(find.byKey(const Key('sessionMouseLock')));
      await tester.pump();
      expect(page.clip.lastRect, isNotNull,
          reason: '没有画面也要上报表面矩形（几何缺省回退），否则窗口挪动后夹在旧矩形');
      await tester.pumpWidget(const SizedBox());
    });

    testWidgets('关画面 + 锁定 + 远端已烘光标：本地光标仍可见（443 R3 medium 2）',
        (WidgetTester tester) async {
      // remoteCursorBaked=true 是「画面里有光标所以藏本地」的前提；画面一关这个
      // 前提就不成立——再藏本地光标，盲控时屏幕上一个光标都没有。
      final MediaLanes lanes = MediaLanes();
      final PageFixture page =
          await pumpSessionPage(tester, media: lanes, remoteCursorBaked: true);
      await tester.tap(find.byKey(const Key('sessionMouseLock')));
      await tester.pump();
      final MouseRegion region = tester.widget<MouseRegion>(
        find.descendant(
          of: find.byKey(const Key('sessionVideoSurface')),
          matching: find.byType(MouseRegion),
        ),
      );
      expect(region.cursor, SystemMouseCursors.precise,
          reason: '关画面后本地光标保持可见：盲控面不能一个光标都没有');
      await tester.pumpWidget(const SizedBox());
    });

    testWidgets('切走页签（visible=false）：退出捕获补 ReleaseAll 并解除鼠标锁定',
        (WidgetTester tester) async {
      final PageFixture page = await pumpSessionPage(tester);
      await tester.tap(find.byKey(const Key('sessionMouseLock')));
      await tester.pump();
      expect(page.clip.lastRect, isNotNull);
      expectKey('sessionCaptureBadge');

      page.events.clear();
      await tester.pumpWidget(page.build(visible: false));
      await tester.pump();

      expect(page.clip.clears, greaterThanOrEqualTo(1),
          reason: '切页签必须清 ClipCursor：光标不能继续被夹在离屏页面上');
      expect(page.transport.stops, greaterThanOrEqualTo(1));
      expect(
        page.events.where((DesktopInputEvent e) => e.kind == desktopInputReleaseAll),
        hasLength(1),
        reason: '捕获态切走必须补 ReleaseAll，远端不能留着按下的键',
      );
      expectNoKey('sessionCaptureBadge');

      await tester.pumpWidget(const SizedBox());
    });

    testWidgets('连接页把 visible 传给会话页：壳切页签时同样解锁并退出捕获',
        (WidgetTester tester) async {
      tester.view.devicePixelRatio = 1.0;
      tester.view.physicalSize = const Size(1280, 2000);
      addTearDown(tester.view.reset);
      final FakeCursorClip clip = FakeCursorClip();
      final FakeTransport transport = FakeTransport();
      final _RelativeGateway gateway = _RelativeGateway(transport);

      Widget build({required bool visible}) => MaterialApp(
            home: PairingPage(
              gateway: gateway,
              cursorClip: clip,
              visible: visible,
            ),
          );

      await tester.pumpWidget(build(visible: true));
      await tester.pump();
      await tester.enterText(
          find.byKey(const Key('pairingConnectField')), '123456@127.0.0.1:3389');
      await tester.pump();
      await tester.tap(find.byKey(const Key('pairingSubmitButton')));
      await tester.pump();
      await tester.pump();
      expectKey('sessionShellPage');

      await tester.tap(find.byKey(const Key('sessionLaneDesktop')));
      await tester.pump();
      await tester.tap(find.byKey(const Key('sessionVideoSurface')));
      await tester.pump();
      await tester.pump();
      await tester.tap(find.byKey(const Key('sessionMouseLock')));
      await tester.pump();
      expect(clip.lastRect, isNotNull);
      expectKey('sessionCaptureBadge');

      gateway.events.clear();
      await tester.pumpWidget(build(visible: false));
      await tester.pump();

      expect(clip.clears, greaterThanOrEqualTo(1));
      expect(transport.stops, greaterThanOrEqualTo(1));
      expect(
        gateway.events.where((DesktopInputEvent e) => e.kind == desktopInputReleaseAll),
        hasLength(1),
      );
      await tester.pumpWidget(const SizedBox());
    });
  });
}

/// 带相对位移通道的假网关：连接页的 visible 接线用例需要它把锁定入口画出来。
class _RelativeGateway extends PairingGateway {
  _RelativeGateway(this.transport);

  final RelativePointerTransport transport;
  final List<DesktopInputEvent> events = <DesktopInputEvent>[];

  @override
  Future<PairingResult> pair(PairingRequest request) async => PairingSuccess(liveSession());

  @override
  RelativePointerTransport get relativePointer => transport;

  @override
  int sendInput(DesktopInputEvent event) {
    events.add(event);
    return 0;
  }
}

/// 会话页 fixture：五条交互用例共用一套搭建，避免每处复制 25 行。
class PageFixture {
  PageFixture(this.clip, this.transport, this.events, {this.remoteCursorBaked = false});

  /// 被控端是否把光标画进了画面（schema_rev 7）：决定锁定态藏不藏本地光标。
  final bool remoteCursorBaked;

  final FakeCursorClip clip;
  final FakeTransport transport;
  final List<DesktopInputEvent> events;

  /// 重建成「会话已结束」（enableInput: false）或「预览」（withNative: false）。
  Widget build({
    bool enableInput = true,
    bool withNative = true,
    bool visible = true,
    MediaLanes? media,
  }) =>
      MaterialApp(
        home: SessionShellPage(
          session: liveSession(),
          onDisconnect: () {},
          onInput: enableInput
              ? (DesktopInputEvent event) {
                  events.add(event);
                  return 0;
                }
              : null,
          cursorClip: withNative ? clip : null,
          relativePointer: withNative ? transport : null,
          live: remoteCursorBaked
              ? const SessionLiveState(remoteCursorBaked: true)
              : null,
          visible: visible,
          media: media,
        ),
      );
}

Future<PageFixture> pumpSessionPage(
  WidgetTester tester, {
  bool withNative = true,
  double dpr = 1.0,
  bool remoteCursorBaked = false,
  MediaLanes? media,
}) async {
  tester.view.devicePixelRatio = dpr;
  tester.view.physicalSize = const Size(1280, 1600);
  addTearDown(tester.view.reset);
  final PageFixture page = PageFixture(FakeCursorClip(), FakeTransport(),
      <DesktopInputEvent>[], remoteCursorBaked: remoteCursorBaked);
  await tester.pumpWidget(page.build(withNative: withNative, media: media));
  await tester.pump();
  // 键盘只在捕获态里进画面（点一下画面 = 用户把键盘交给远端）。锁定入口的 Esc
  // 走的是同一条键盘通道，所以夹具必须先建出捕获态，否则测的是「没有焦点的页面
  // 收不到 Esc」而不是锁定逻辑。
  if (withNative) {
    await tester.tap(find.byKey(const Key('sessionVideoSurface')));
    await tester.pump();
    await tester.pump();
    page.events.clear();
  }
  return page;
}
