import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/desktop_native.dart';

import 'support/session_page.dart';

/// 会话页舞台化（NYCD-433 批 1 · D1）：画面占满客户区，滚动卡片列退役。
///
/// 提案 P1：视频装在 `Center > SingleChildScrollView > ConstrainedBox(max 960)`
/// 的滚动卡片列里，1080p 被缩到 ≤960 宽、页面可滚动——远控的本体是画面，
/// 它应该是页面本身，而不是卡片列里的一张卡。
void main() {
  testWidgets('画面背板占满整个客户区（宽度不再被 960 卡片列截住）', (WidgetTester tester) async {
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(deviceName: '设备 A'),
      onInput: (DesktopInputEvent event) => 0,
      pumps: 2,
    );
    final Size page = tester.getSize(find.byKey(const Key('sessionShellPage')));
    final Rect box = tester.getRect(find.byKey(const Key('sessionVideoBox')));
    expect(
      box.width,
      closeTo(page.width, 0.5),
      reason: '舞台化：背板宽度 = 客户区宽度，不再被 960 卡片列截住',
    );
    expect(
      box.height,
      greaterThan(1200),
      reason: '舞台化：背板高度吃满视口（1280x2000 视口减 AppBar 后远大于 480 上限）',
    );
  });

  testWidgets('卡片列退役：meta 卡不再出现在页面上（地址并入面板「连接详情」）', (
    WidgetTester tester,
  ) async {
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(deviceName: '设备 A'),
      onInput: (DesktopInputEvent event) => 0,
      pumps: 2,
    );
    expect(
      find.byKey(const Key('sessionMetaCard')),
      findsNothing,
      reason: 'meta 卡退役：host:port / 设备名 / 纹理读数并入控制面板「连接详情」',
    );
    expect(
      find.byKey(const Key('controlPanelAddress')),
      findsOneWidget,
      reason: 'meta 信息搬家但不消失：连接详情的地址行必须存在',
    );
    expect(
      find.textContaining('127.0.0.1:3389'),
      findsOneWidget,
      reason: '地址文本在连接详情里能找到（设备名同行展示）',
    );
  });
}
