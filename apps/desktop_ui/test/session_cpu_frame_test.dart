import 'dart:ui' as ui;

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_gateway.dart';

import 'support/session_page.dart';

/// Linux 会话：没有共享纹理（textureId 恒为 null），视频只能靠 CPU 帧。
SessionSummary cpuSession({int? textureId, bool textureRegistered = false}) =>
    sessionSummaryForTests(
      host: '10.0.0.2',
      deviceName: 'Linux 被控端',
      textureId: textureId,
      textureRegistered: textureRegistered,
    );

void main() {
  testWidgets('没有纹理也没有 CPU 帧源：仍是原占位（Windows 既有行为）',
      (WidgetTester tester) async {
    await pumpSessionShellPage(tester, session: cpuSession());
    expect(find.byKey(const Key('videoPlaceholder')), findsOneWidget);
    expect(find.byKey(const Key('sessionCpuFrame')), findsNothing);
    expect(find.byKey(const Key('sessionTexture')), findsNothing);
  });

  testWidgets('传了纹理 id：仍走 Texture，不出现 CPU 帧',
      (WidgetTester tester) async {
    await pumpSessionShellPage(
      tester,
      session: cpuSession(textureId: 42, textureRegistered: true),
    );
    expect(find.byKey(const Key('sessionTexture')), findsOneWidget);
    expect(find.byKey(const Key('sessionCpuFrame')), findsNothing);
    expect(find.byKey(const Key('videoPlaceholder')), findsNothing);
  });

  testWidgets('注入了 CPU 帧源但还没有帧：显示原占位',
      (WidgetTester tester) async {
    final ValueNotifier<ui.Image?> frames = ValueNotifier<ui.Image?>(null);
    addTearDown(frames.dispose);
    await pumpSessionShellPage(tester, session: cpuSession(), cpuFrames: frames);
    expect(find.byKey(const Key('videoPlaceholder')), findsOneWidget);
    expect(find.byKey(const Key('sessionCpuFrame')), findsNothing);
  });

  testWidgets('首帧到达：出现 RawImage(contain/low)，占位消失',
      (WidgetTester tester) async {
    final ui.Image image =
        (await tester.runAsync(() => createTestImage(width: 8, height: 8, cache: false)))!;
    final ValueNotifier<ui.Image?> frames = ValueNotifier<ui.Image?>(null);
    addTearDown(frames.dispose);
    addTearDown(image.dispose);

    await pumpSessionShellPage(tester, session: cpuSession(), cpuFrames: frames);
    frames.value = image;
    await tester.pump();

    expect(find.byKey(const Key('sessionCpuFrame')), findsOneWidget);
    expect(find.byKey(const Key('videoPlaceholder')), findsNothing);
    final RawImage raw = tester.widget<RawImage>(find.byKey(const Key('sessionCpuFrame')));
    expect(raw.image, same(image));
    expect(raw.fit, BoxFit.contain);
    expect(raw.filterQuality, FilterQuality.low);
  });

  testWidgets('帧变回 null（断开/重连间隙）：回到原占位',
      (WidgetTester tester) async {
    final ui.Image image =
        (await tester.runAsync(() => createTestImage(width: 8, height: 8, cache: false)))!;
    final ValueNotifier<ui.Image?> frames = ValueNotifier<ui.Image?>(image);
    addTearDown(frames.dispose);
    addTearDown(image.dispose);

    await pumpSessionShellPage(tester, session: cpuSession(), cpuFrames: frames);
    expect(find.byKey(const Key('sessionCpuFrame')), findsOneWidget);

    frames.value = null;
    await tester.pump();
    expect(find.byKey(const Key('sessionCpuFrame')), findsNothing);
    expect(find.byKey(const Key('videoPlaceholder')), findsOneWidget);
  });
}
