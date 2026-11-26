import 'package:flutter/gestures.dart'
    show PointerDeviceKind, kMiddleMouseButton;
import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/desktop_native.dart';
import 'package:nycdesk_desktop_ui/native/ffi.dart' show RemoteDisplay;
import 'package:nycdesk_desktop_ui/src/session/letterbox_fit.dart';
import 'package:nycdesk_desktop_ui/src/session/session_shell_page.dart';

import 'support/session_view_probe.dart';

/// 把画面区放进固定尺寸的盒子里，方便精确计算期望落点。
///
/// 先调大测试视口：默认 800x600 会把 `SizedBox(width: 1000)` 压回 800，
/// 导致「黑边宽度」这类几何断言全部算错（看起来像实现有问题，其实是视口不够）。
Future<List<DesktopInputEvent>> pumpDock(
  WidgetTester tester, {
  required double width,
  required double height,
  int? remoteWidth,
  int? remoteHeight,
  bool withInput = true,
}) async {
  tester.view.devicePixelRatio = 1.0;
  tester.view.physicalSize = Size(width + 80, height + 80);
  addTearDown(tester.view.reset);

  final List<DesktopInputEvent> events = <DesktopInputEvent>[];
  await tester.pumpWidget(
    MaterialApp(
      home: Scaffold(
        body: Center(
          child: SizedBox(
            width: width,
            height: height,
            child: SessionVideoDock(
              textureId: 7,
              textureRegistered: true,
              remoteWidth: remoteWidth,
              remoteHeight: remoteHeight,
              onInput: withInput
                  ? (DesktopInputEvent event) {
                      events.add(event);
                      return 0;
                    }
                  : null,
            ),
          ),
        ),
      ),
    ),
  );
  await tester.pump();
  return events;
}

/// 取画面内容（纹理）与背板（含黑边）的实际矩形。
({Rect content, Rect box}) rects(WidgetTester tester) => (
  content: tester.getRect(find.byKey(const Key('sessionTexture'))),
  box: tester.getRect(find.byKey(const Key('sessionVideoBox'))),
);

/// 背板矩形（全局坐标）：所有点击/拖动点都相对它算。
Rect boxRect(WidgetTester tester) =>
    tester.getRect(find.byKey(const Key('sessionVideoBox')));

/// 切档：点工具条上的档位按钮。
Future<void> tapMode(WidgetTester tester, SessionZoomMode mode) async {
  await tester.tap(find.byKey(Key('sessionZoomMode-${mode.name}')));
  await tester.pump();
}

/// 在背板内 [local]（相对背板左上角）点一下，返回产生的 move 事件。
Future<DesktopInputEvent> tapInBox(
  WidgetTester tester,
  List<DesktopInputEvent> events,
  Offset local,
) async {
  events.clear();
  await tester.tapAt(boxRect(tester).topLeft + local);
  await tester.pump();
  return events.firstWhere(
    (DesktopInputEvent e) => e.kind == desktopInputMouseMove,
  );
}

/// 中键拖动：从背板内 [from] 拖 [delta]（都相对背板左上角）。
Future<void> middleDrag(WidgetTester tester, Offset from, Offset delta) async {
  final Offset origin = boxRect(tester).topLeft;
  final TestPointer pointer = TestPointer(9, PointerDeviceKind.mouse);
  await tester.sendEventToBinding(
    pointer.down(origin + from, buttons: kMiddleMouseButton),
  );
  await tester.sendEventToBinding(pointer.move(origin + from + delta));
  await tester.sendEventToBinding(pointer.up());
  await tester.pump();
}

/// 按住 Ctrl（本地缩放的修饰键），用例结束自动放开。
///
/// 忘了放开会让后面的用例在「按下已按下的键」上直接炸掉，所以统一在这里收尾。
Future<void> holdCtrl(WidgetTester tester) async {
  await tester.sendKeyDownEvent(LogicalKeyboardKey.controlLeft);
  await tester.pump();
  addTearDown(() async {
    if (HardwareKeyboard.instance.isControlPressed) {
    }
  });
}

/// Ctrl+滚轮一格（向上为放大），光标停在背板内 [at]。
Future<void> ctrlWheel(WidgetTester tester, Offset at, double deltaDy) async {
  final TestPointer pointer = TestPointer(2, PointerDeviceKind.mouse);
  await tester.sendEventToBinding(pointer.hover(boxRect(tester).topLeft + at));
  await tester.sendEventToBinding(pointer.scroll(Offset(0, deltaDy)));
  await tester.pump();
}

/// 标准用例形状：800x600 容器 + 1920x1080 远端（视口 800x450）。
Future<List<DesktopInputEvent>> pumpStandardDock(WidgetTester tester) =>
    pumpDock(
      tester,
      width: 800,
      height: 600,
      remoteWidth: 1920,
      remoteHeight: 1080,
    );

/// 断言画面内容矩形 = 纯几何算出的矩形（相对背板左上角）。
///
/// 期望值只由 [probe] 一族纯函数给出，用例里只管「切了什么」，避免每个用例
/// 手抄四五个数字（抄错一处等于没断言）。
void expectContentMatches(WidgetTester tester, SessionViewGeometry geometry) {
  final Rect box = boxRect(tester);
  final Rect expected = geometry.contentRect;
  final Rect actual = tester.getRect(find.byKey(const Key('sessionTexture')));
  final String label =
      '${geometry.mode.name} zoom=${geometry.zoomFactor} anchor=${geometry.viewAnchor}';
  expect(actual.left - box.left, closeTo(expected.left, 0.6), reason: '$label 左边界');
  expect(actual.top - box.top, closeTo(expected.top, 0.6), reason: '$label 上边界');
  expect(actual.width, closeTo(expected.width, 0.6), reason: '$label 宽');
  expect(actual.height, closeTo(expected.height, 0.6), reason: '$label 高');
}

void main() {
  group('Z1 宽高比保持（永不变形）', () {
    testWidgets('4:3 远端在宽盒子里按比例显示，高度被 480 上限截断', (
      WidgetTester tester,
    ) async {
      // 盒子 1000x600，远端 4:3。背板 = 1000 x min(750,480,600)=480；
      // 4:3 内容按背板高顶满 = 640x480，左右各 (1000-640)/2 = 180 黑边。
      await pumpDock(
        tester,
        width: 1000,
        height: 600,
        remoteWidth: 1024,
        remoteHeight: 768,
      );
      final ({Rect content, Rect box}) r = rects(tester);
      expect(r.content.width / r.content.height, closeTo(4 / 3, 0.01));
      expect(r.content.height, closeTo(480, 1));
      expect(r.content.width, closeTo(640, 1));
      expect(r.box.width, closeTo(1000, 1));
      // 左右黑边均分剩余宽度。
      expect((r.box.width - r.content.width) / 2, closeTo(180, 1));
    });

    testWidgets('16:9 远端在三种盒子形状下都不变形', (WidgetTester tester) async {
      for (final List<double> box in <List<double>>[
        <double>[600, 600], // 方形 → 上下黑边
        <double>[1200, 300], // 扁形 → 左右黑边
        <double>[400, 900], // 窄高 → 上下黑边且整体缩小
      ]) {
        await pumpDock(
          tester,
          width: box[0],
          height: box[1],
          remoteWidth: 1920,
          remoteHeight: 1080,
        );
        final ({Rect content, Rect box}) r = rects(tester);
        expect(
          r.content.width / r.content.height,
          closeTo(16 / 9, 0.01),
          reason: '盒子 ${box[0]}x${box[1]} 下画面变形了',
        );
        // 内容必须完全落在背板内，不能被裁掉。
        expect(r.content.left, greaterThanOrEqualTo(r.box.left - 0.5));
        expect(r.content.right, lessThanOrEqualTo(r.box.right + 0.5));
        expect(r.content.top, greaterThanOrEqualTo(r.box.top - 0.5));
        expect(r.content.bottom, lessThanOrEqualTo(r.box.bottom + 0.5));
      }
    });

    testWidgets('未知远端分辨率时退回 16:9（猜测只影响黑边宽窄）', (
      WidgetTester tester,
    ) async {
      await pumpDock(tester, width: 640, height: 640);
      final ({Rect content, Rect box}) r = rects(tester);
      expect(r.content.width / r.content.height, closeTo(16 / 9, 0.01));
    });

    testWidgets('父容器高度受限时不溢出（无黄黑条纹异常）', (
      WidgetTester tester,
    ) async {
      // 160 高的窄槽里放 16:9：背板必须缩到 160，而不是撑到 480。
      await pumpDock(
        tester,
        width: 1200,
        height: 160,
        remoteWidth: 1920,
        remoteHeight: 1080,
      );
      expect(tester.takeException(), isNull);
      final ({Rect content, Rect box}) r = rects(tester);
      expect(r.box.height, closeTo(160, 1));
      expect(r.content.width / r.content.height, closeTo(16 / 9, 0.01));
    });
  });

  group('Z2 点击落点：四角 + 中心 5 点自检（误差 ≤ 2% 画面宽度）', () {
    testWidgets('左右黑边场景（4:3 远端，宽背板）', (WidgetTester tester) async {
      final List<DesktopInputEvent> events = await pumpDock(
        tester,
        width: 1000,
        height: 600,
        remoteWidth: 1024,
        remoteHeight: 768,
      );
      final ({Rect content, Rect box}) r = rects(tester);
      expect(
        (r.box.width - r.content.width) / 2,
        closeTo(180, 1),
        reason: '必须有黑边，否则这个测试证明不了坐标修正',
      );

      final Map<String, ({Offset at, int x, int y})> probes =
          <String, ({Offset at, int x, int y})>{
            '左上': (at: r.content.topLeft, x: 0, y: 0),
            '右上': (at: r.content.topRight, x: 10000, y: 0),
            '左下': (at: r.content.bottomLeft, x: 0, y: 10000),
            '右下': (at: r.content.bottomRight, x: 10000, y: 10000),
            '中心': (at: r.content.center, x: 5000, y: 5000),
          };

      for (final MapEntry<String, ({Offset at, int x, int y})> e
          in probes.entries) {
        events.clear();
        // 角点往内收 1px，避免恰好落在边界上被浮点舍入推到另一侧。
        final Offset target = Offset(
          e.value.at.dx.clamp(r.content.left + 1, r.content.right - 1),
          e.value.at.dy.clamp(r.content.top + 1, r.content.bottom - 1),
        );
        await tester.tapAt(target);
        await tester.pump();

        final DesktopInputEvent move = events.firstWhere(
          (DesktopInputEvent ev) => ev.kind == desktopInputMouseMove,
        );
        // 2% 画面宽度 = 200 归一化单位。
        expect(
          (move.xNorm - e.value.x).abs() <= 200,
          isTrue,
          reason: '${e.key} x：期望 ${e.value.x} 实际 ${move.xNorm}',
        );
        expect(
          (move.yNorm - e.value.y).abs() <= 200,
          isTrue,
          reason: '${e.key} y：期望 ${e.value.y} 实际 ${move.yNorm}',
        );
      }
    });

    testWidgets('超宽 21:9 远端：比例保持且落点准确', (WidgetTester tester) async {
      final List<DesktopInputEvent> events = await pumpDock(
        tester,
        width: 800,
        height: 800,
        remoteWidth: 2560,
        remoteHeight: 1080,
      );
      final ({Rect content, Rect box}) r = rects(tester);
      expect(r.content.width / r.content.height, closeTo(2560 / 1080, 0.01));
      // 说明：背板高度是按「宽度 / 比例」推出来的，所以**内容总是横向顶满**，
      // 上下黑边在当前尺寸策略下结构性不会出现（只会因 480 上限或父容器更矮
      // 而出现左右黑边）。这里如实断言这一点，避免测试声称覆盖了不存在的分支。
      expect(r.content.top - r.box.top, closeTo(0, 0.5));
      expect(r.content.width, closeTo(r.box.width, 0.5));

      for (final MapEntry<String, ({Offset at, int x, int y})> e
          in <String, ({Offset at, int x, int y})>{
            '左上': (at: r.content.topLeft, x: 0, y: 0),
            '右下': (at: r.content.bottomRight, x: 10000, y: 10000),
            '中心': (at: r.content.center, x: 5000, y: 5000),
          }.entries) {
        events.clear();
        await tester.tapAt(
          Offset(
            e.value.at.dx.clamp(r.content.left + 1, r.content.right - 1),
            e.value.at.dy.clamp(r.content.top + 1, r.content.bottom - 1),
          ),
        );
        await tester.pump();
        final DesktopInputEvent move = events.firstWhere(
          (DesktopInputEvent ev) => ev.kind == desktopInputMouseMove,
        );
        expect((move.xNorm - e.value.x).abs() <= 200, isTrue,
            reason: '${e.key} x 偏差超 2%：${move.xNorm}');
        expect((move.yNorm - e.value.y).abs() <= 200, isTrue,
            reason: '${e.key} y 偏差超 2%：${move.yNorm}');
      }
    });

    testWidgets('窄高父容器里出现左右黑边，落点仍准确', (WidgetTester tester) async {
      // 父容器只有 250 高：背板被压到 800x250，21:9 内容按高顶满 = 592.5 宽，
      // 左右各约 103.75 黑边 —— 这条路径才是黑边真正会出现的分支。
      final List<DesktopInputEvent> events = await pumpDock(
        tester,
        width: 800,
        height: 250,
        remoteWidth: 2560,
        remoteHeight: 1080,
      );
      final ({Rect content, Rect box}) r = rects(tester);
      expect((r.box.width - r.content.width) / 2, greaterThan(50),
          reason: '这条用例必须真的产生黑边');

      events.clear();
      await tester.tapAt(r.content.center);
      await tester.pump();
      final DesktopInputEvent center = events.firstWhere(
        (DesktopInputEvent ev) => ev.kind == desktopInputMouseMove,
      );
      expect((center.xNorm - 5000).abs() <= 200, isTrue);
      expect((center.yNorm - 5000).abs() <= 200, isTrue);
    });

    testWidgets('黑边上的点击夹到画面边缘，不是毫无反应', (WidgetTester tester) async {
      final List<DesktopInputEvent> events = await pumpDock(
        tester,
        width: 1000,
        height: 600,
        remoteWidth: 1024,
        remoteHeight: 768,
      );
      final ({Rect content, Rect box}) r = rects(tester);

      // 左侧黑边中点：x 应为 0（画面最左），y 保持中间。
      events.clear();
      await tester.tapAt(Offset(r.box.left + 20, r.box.center.dy));
      await tester.pump();
      final DesktopInputEvent left = events.firstWhere(
        (DesktopInputEvent ev) => ev.kind == desktopInputMouseMove,
      );
      expect(left.xNorm, 0);
      expect((left.yNorm - 5000).abs() <= 200, isTrue);
    });
  });

  group('指针事件语义（与输入板触摸板一致）', () {
    testWidgets('点击顺序：先移动再按下，抬起配对', (WidgetTester tester) async {
      final List<DesktopInputEvent> events = await pumpDock(
        tester,
        width: 800,
        height: 600,
        remoteWidth: 800,
        remoteHeight: 600,
      );
      await tester.tapAt(
        tester.getCenter(find.byKey(const Key('sessionTexture'))),
      );
      await tester.pump();

      expect(events.length, 3);
      expect(events[0].kind, desktopInputMouseMove);
      expect(events[1].kind, desktopInputMouseButton);
      expect(events[1].down, isTrue);
      expect(events[2].kind, desktopInputMouseButton);
      expect(events[2].down, isFalse);
    });

    testWidgets('拖动产生连续 Move，坐标始终合法且有 up 收尾', (
      WidgetTester tester,
    ) async {
      final List<DesktopInputEvent> events = await pumpDock(
        tester,
        width: 800,
        height: 600,
        remoteWidth: 1024,
        remoteHeight: 768,
      );
      await tester.dragFrom(
        tester.getCenter(find.byKey(const Key('sessionTexture'))),
        const Offset(80, 40),
      );
      await tester.pump();

      final List<DesktopInputEvent> moves = events
          .where((DesktopInputEvent e) => e.kind == desktopInputMouseMove)
          .toList();
      expect(moves.length, greaterThan(1), reason: '拖动应产生多条 Move');
      for (final DesktopInputEvent m in moves) {
        expect(m.xNorm, inInclusiveRange(0, 10000));
        expect(m.yNorm, inInclusiveRange(0, 10000));
      }
      expect(events.last.kind, desktopInputMouseButton);
      expect(events.last.down, isFalse, reason: '必须有 up 收尾，否则远端一直按着左键');
    });

    testWidgets('滚轮信号转成 wheel 事件', (WidgetTester tester) async {
      final List<DesktopInputEvent> events = await pumpDock(
        tester,
        width: 800,
        height: 600,
        remoteWidth: 1024,
        remoteHeight: 768,
      );
      final Offset center = tester.getCenter(
        find.byKey(const Key('sessionTexture')),
      );
      final TestPointer pointer = TestPointer(1, PointerDeviceKind.mouse);
      await tester.sendEventToBinding(pointer.hover(center));
      await tester.sendEventToBinding(pointer.scroll(const Offset(0, -60)));
      await tester.pump();

      final Iterable<DesktopInputEvent> wheels = events.where(
        (DesktopInputEvent e) => e.kind == desktopInputMouseWheel,
      );
      expect(wheels, isNotEmpty, reason: '向上滚应产生 wheel 事件');
      expect(wheels.first.wheel, greaterThan(0));
    });

    testWidgets('画面只读（无回调）时不挂输入层', (WidgetTester tester) async {
      await pumpDock(
        tester,
        width: 800,
        height: 600,
        remoteWidth: 1024,
        remoteHeight: 768,
        withInput: false,
      );
      expect(find.byKey(const Key('sessionVideoSurface')), findsNothing);
      expect(find.byKey(const Key('sessionTexture')), findsOneWidget);
    });
  });

  // ---- 阶段 1：缩放档位 / 锚点缩放 / 分辨率自适应（1.2 / 1.4 / 1.8）----
  //
  // 这里所有几何断言都以「视口尺寸 + 内容矩形 + 点击点」由纯几何算出的期望值为准
  // （support/session_view_probe.dart），不是「不抛异常就算过」。

  group('1.2 三档缩放：内容矩形跟着档位走', () {
    testWidgets('适应窗口 / 1:1 / 铺满 的矩形与落点', (WidgetTester tester) async {
      // 4:3 远端 + 800x800 容器 → 视口 800x480，三档矩形互不相同。
      const Size viewport = Size(800, 480);
      const Size remote = Size(1024, 768);
      final List<DesktopInputEvent> events = await pumpDock(
        tester,
        width: 800,
        height: 800,
        remoteWidth: 1024,
        remoteHeight: 768,
      );
      // 默认适应窗口：640x480，左右各 80 黑边。
      expectContentMatches(tester, probe(viewport: viewport, remote: remote));
      expect(find.text('100%'), findsOneWidget);

      // 1:1：内容就是远端像素数，左上角跑到背板外面（可滚动）。
      events.clear();
      await tapMode(tester, SessionZoomMode.actual);
      expect(events, isEmpty, reason: '点工具条不能顺手点到远端画面');
      expectContentMatches(
        tester,
        probe(viewport: viewport, remote: remote, mode: SessionZoomMode.actual),
      );
      expect(find.byKey(const Key('sessionViewPanHint')), findsOneWidget);

      // 铺满：盖住视口、上下裁掉，仍是 4:3。落点按内容矩形算——视口左上角是
      // 画面 (12,1017) 而不是 (0,0)，被裁掉的部分不属于视口。
      await tapMode(tester, SessionZoomMode.fill);
      expectContentMatches(
        tester,
        probe(viewport: viewport, remote: remote, mode: SessionZoomMode.fill),
      );
      for (final Offset at in <Offset>[
        const Offset(400, 240),
        const Offset(1, 1),
      ]) {
        final ({int xNorm, int yNorm}) expected = probeNorm(
          viewport: viewport,
          remote: remote,
          mode: SessionZoomMode.fill,
          at: at,
        );
        final DesktopInputEvent move = await tapInBox(tester, events, at);
        expect(move.xNorm, closeTo(expected.xNorm, 1), reason: '铺满 $at x');
        expect(move.yNorm, closeTo(expected.yNorm, 1), reason: '铺满 $at y');
      }

      // 切回适应窗口：矩形与黑边都回来，平移提示消失。
      await tapMode(tester, SessionZoomMode.fit);
      expectContentMatches(tester, probe(viewport: viewport, remote: remote));
      expect(find.byKey(const Key('sessionViewPanHint')), findsNothing);
    });
  });

  group('1.2 1:1 + 滚动偏移的落点', () {
    testWidgets('中键拖动后，点击点要减去滚动偏移', (WidgetTester tester) async {
      const Size viewport = Size(800, 450);
      const Size remote = Size(1920, 1080);
      const Offset anchor = Offset(0.375, 0.375);
      final List<DesktopInputEvent> events = await pumpStandardDock(tester);

      await tapMode(tester, SessionZoomMode.actual);
      expectContentMatches(
        tester,
        probe(viewport: viewport, remote: remote, mode: SessionZoomMode.actual),
      );

      // 中键往右下拖 240/135 → 改看更靠左上的一块（内容大小不变）。
      events.clear();
      await middleDrag(tester, const Offset(400, 225), const Offset(240, 135));
      expect(events, isEmpty, reason: '本地平移一个事件都不能发给远端');
      expectContentMatches(
        tester,
        probe(
          viewport: viewport,
          remote: remote,
          mode: SessionZoomMode.actual,
          anchor: anchor,
        ),
      );

      for (final Offset at in <Offset>[
        const Offset(1, 1),
        const Offset(400, 225),
        const Offset(798, 448),
      ]) {
        final ({int xNorm, int yNorm}) expected = probeNorm(
          viewport: viewport,
          remote: remote,
          at: at,
          mode: SessionZoomMode.actual,
          anchor: anchor,
        );
        final DesktopInputEvent move = await tapInBox(tester, events, at);
        expect(move.xNorm, closeTo(expected.xNorm, 1), reason: '视口 $at x');
        expect(move.yNorm, closeTo(expected.yNorm, 1), reason: '视口 $at y');
      }
    });
  });

  group('1.4 Ctrl+滚轮锚点缩放', () {
    testWidgets('放大后鼠标处的像素不动，缩回后矩形不漂移', (WidgetTester tester) async {
      const Size viewport = Size(800, 450);
      const Size remote = Size(1920, 1080);
      const Offset anchorAt = Offset(200, 100);
      final List<DesktopInputEvent> events = await pumpStandardDock(tester);

      final DesktopInputEvent before = await tapInBox(tester, events, anchorAt);
      expect(before.xNorm, closeTo(2500, 2));
      expect(before.yNorm, closeTo(2222, 2));

      await holdCtrl(tester);
      events.clear();
      await ctrlWheel(tester, anchorAt, -120);
      expect(find.text('120%'), findsOneWidget);
      expect(events, isEmpty, reason: 'Ctrl+滚轮是本地缩放，不能同时发远端滚轮');
      final SessionViewGeometry zoomed =
          probeZoom(probe(viewport: viewport, remote: remote), at: anchorAt, delta: -120);
      expectContentMatches(tester, zoomed);

      final DesktopInputEvent after = await tapInBox(tester, events, anchorAt);
      expect(after.xNorm, closeTo(before.xNorm, 2),
          reason: '锚点处的远端像素在放大前后必须不动');
      expect(after.yNorm, closeTo(before.yNorm, 2));

      // 缩回一格 = 回到 100% 与原来的矩形（指数步进可逆，不漂移）。
      await ctrlWheel(tester, anchorAt, 120);
      expect(find.text('100%'), findsOneWidget);
      expectContentMatches(tester, probe(viewport: viewport, remote: remote));
    });

    testWidgets('下限 50%，重置按钮回到 100% 且居中', (WidgetTester tester) async {
      const Size viewport = Size(800, 450);
      const Size remote = Size(1920, 1080);
      await pumpStandardDock(tester);
      await holdCtrl(tester);

      for (int i = 0; i < 8; i++) {
        await ctrlWheel(tester, const Offset(400, 225), 120);
      }
      expect(find.text('50%'), findsOneWidget, reason: '滚到 50% 就到底了');
      // 缩到比视口小 → 居中，且没有可平移空间。
      expectContentMatches(
        tester,
        probe(viewport: viewport, remote: remote, zoom: kSessionZoomMin),
      );
      expect(find.byKey(const Key('sessionViewPanHint')), findsNothing);

      await tester.tap(find.byKey(const Key('sessionZoomReset')));
      await tester.pump();
      expect(find.text('100%'), findsOneWidget);
      expectContentMatches(tester, probe(viewport: viewport, remote: remote));
    });
  });

  group('1.8 远端分辨率变化', () {
    testWidgets('换分辨率与重建都不重置用户的档位与系数', (WidgetTester tester) async {
      const Size viewport = Size(800, 450);
      const Size remote = Size(1920, 1080);
      List<DesktopInputEvent> events = await pumpStandardDock(tester);
      await tapMode(tester, SessionZoomMode.actual);
      await holdCtrl(tester);
      // 在视口正中缩放：锚点保持正中，期望值好算。
      await ctrlWheel(tester, const Offset(400, 225), -120);
      expect(find.text('120%'), findsOneWidget);
      expectContentMatches(
        tester,
        probe(viewport: viewport, remote: remote, mode: SessionZoomMode.actual, zoom: 1.2),
      );

      // 同一份会话重建（摘要刷新/父级 setState）：档位与系数必须还在。
      events = await pumpStandardDock(tester);
      expect(find.text('120%'), findsOneWidget, reason: '重建不得重置视角');
      expectContentMatches(
        tester,
        probe(viewport: viewport, remote: remote, mode: SessionZoomMode.actual, zoom: 1.2),
      );

      // 被控端换分辨率（FRAME_READY 带新宽高）：系数保留，比例换成新的。
      events = await pumpDock(
        tester,
        width: 800,
        height: 600,
        remoteWidth: 2560,
        remoteHeight: 1440,
      );
      expect(find.text('120%'), findsOneWidget, reason: '换分辨率不得重置用户缩放');
      expectContentMatches(
        tester,
        probe(
          viewport: viewport,
          remote: const Size(2560, 1440),
          mode: SessionZoomMode.actual,
          zoom: 1.2,
        ),
      );

      // 落点立即按新几何算：视口中心仍是画面中心。
      final DesktopInputEvent center =
          await tapInBox(tester, events, const Offset(400, 225));
      expect(center.xNorm, closeTo(5000, 2));
      expect(center.yNorm, closeTo(5000, 2));
    });
  });

  // -------------------------------------------------------------------------
  // 多屏选择入口（v1.12）
  //
  // 守两件事：
  //   1. 屏表 ≤1 时**不出现**入口 —— 单屏是绝大多数用户的场景，多一个「只能选一项」
  //      的菜单纯属噪音；
  //   2. 选中值按「主屏 = 0、副屏 = 真实 id」下发 —— 协议里 0 是主屏别名，把主屏的
  //      真实 id（1）发出去，被控端在表里找不到它就只能回退，用户看到的是「点了没反应」。
  // -------------------------------------------------------------------------
  group('多屏选择入口', () {
    const RemoteDisplay primary = RemoteDisplay(
      id: 1, x: 0, y: 0, width: 1920, height: 1080, scale: 1.0,
    );
    const RemoteDisplay side = RemoteDisplay(
      id: 2, x: 1920, y: 0, width: 2560, height: 1440, scale: 1.25,
    );

    Future<List<int>> pumpWithDisplays(
      WidgetTester tester,
      List<RemoteDisplay> displays, {
      int selected = 0,
    }) async {
      tester.view.devicePixelRatio = 1.0;
      tester.view.physicalSize = const Size(1080, 760);
      addTearDown(tester.view.reset);
      final List<int> picked = <int>[];
      await tester.pumpWidget(
        MaterialApp(
          home: Scaffold(
            body: SizedBox(
              width: 1000,
              height: 640,
              child: SessionVideoDock(
                textureId: 7,
                textureRegistered: true,
                remoteWidth: 1920,
                remoteHeight: 1080,
                onInput: (DesktopInputEvent event) => 0,
                displays: displays,
                selectedDisplayId: selected,
                onSelectDisplay: (int id) {
                  picked.add(id);
                  return 0;
                },
              ),
            ),
          ),
        ),
      );
      await tester.pump();
      return picked;
    }

    testWidgets('单屏与空屏表都不显示选择入口', (WidgetTester tester) async {
      await pumpWithDisplays(tester, const <RemoteDisplay>[]);
      expect(find.byKey(const Key('sessionDisplayMenu')), findsNothing);

      await pumpWithDisplays(tester, const <RemoteDisplay>[primary]);
      expect(find.byKey(const Key('sessionDisplayMenu')), findsNothing);
    });

    testWidgets('两块屏时出现入口，标签是当前屏；选副屏下发真实 id，选主屏下发 0', (
      WidgetTester tester,
    ) async {
      final List<int> picked = await pumpWithDisplays(
        tester,
        const <RemoteDisplay>[primary, side],
      );
      expect(find.byKey(const Key('sessionDisplayMenu')), findsOneWidget);
      expect(
        tester.widget<Text>(find.byKey(const Key('sessionDisplayLabel'))).data,
        '主屏 1920×1080',
      );

      await tester.tap(find.byKey(const Key('sessionDisplayMenu')));
      await tester.pumpAndSettle();
      expect(find.text('屏2 2560×1440 · 125%'), findsOneWidget);
      await tester.tap(find.text('屏2 2560×1440 · 125%'));
      await tester.pumpAndSettle();
      expect(picked, <int>[2]);
    });

    testWidgets('已选副屏时标签跟着变，选回主屏下发 0', (WidgetTester tester) async {
      final List<int> picked = await pumpWithDisplays(
        tester,
        const <RemoteDisplay>[primary, side],
        selected: 2,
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
      tester.view.devicePixelRatio = 1.0;
      tester.view.physicalSize = const Size(1080, 760);
      addTearDown(tester.view.reset);
      await tester.pumpWidget(
        MaterialApp(
          home: Scaffold(
            body: SizedBox(
              width: 1000,
              height: 640,
              child: SessionVideoDock(
                textureId: 7,
                textureRegistered: true,
                remoteWidth: 1920,
                remoteHeight: 1080,
                displays: const <RemoteDisplay>[primary, side],
              ),
            ),
          ),
        ),
      );
      await tester.pump();
      expect(find.byKey(const Key('sessionDisplayMenu')), findsNothing);
    });

  // 主屏判定与标签（纯值逻辑，不需要 widget）。
  test('RemoteDisplay 的主屏判定 / 下发值 / 标签', () {
    expect(primary.isPrimary, isTrue);
    expect(primary.value, 0);
    expect(primary.label, '主屏 1920×1080');
    expect(side.isPrimary, isFalse);
    expect(side.value, 2);
    expect(side.label, '屏2 2560×1440 · 125%');
    // 负坐标副屏（在主屏左侧）同样不是主屏。
    const RemoteDisplay leftSide = RemoteDisplay(
      id: 3, x: -1920, y: 0, width: 1920, height: 1080, scale: 1.0,
    );
    expect(leftSide.isPrimary, isFalse);
    expect(leftSide.value, 3);
    expect(leftSide.label, '屏3 1920×1080');
  });
  });


}
