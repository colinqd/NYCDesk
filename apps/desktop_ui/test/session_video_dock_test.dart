import 'package:flutter/gestures.dart' show PointerDeviceKind;
import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/desktop_native.dart';
import 'package:nycdesk_desktop_ui/src/session/session_shell_page.dart';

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
}
