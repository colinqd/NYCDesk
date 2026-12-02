// 「发送文件…」流程的两张评审图（**widget 渲染，不是真机截图**）：
//
//   1. 对端发来文件时的确认框：文件名 / 大小 / 来源设备 / 落盘目录，默认拒绝；
//   2. 拒绝之后控制面板里的状态如实写「已拒绝」——不能消失，也不能还显示"传输中"。
//
// 真机截图需要连一台被控端并驱动窗口，会碰到用户正在用的桌面，所以这一版只出渲染图。

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/transfer/file_transfer.dart';
import 'package:nycdesk_desktop_ui/src/transfer/file_transfer_ui.dart';

import 'support/render_fonts.dart';
import 'support/transfer_fakes.dart';

const String kOutDir = r'C:\Users\DHL\.capy\work\NYCD-66\shots';

const IncomingFileRequest kRequest = IncomingFileRequest(
  id: 'recv-1',
  fileName: '会议纪要.pdf',
  totalBytes: 8 * 1024 * 1024,
  peerName: 'DESKTOP-ABC',
  savePath: r'C:\Users\DHL\Downloads\会议纪要.pdf',
);

void main() {
  testWidgets('接收确认框：默认拒绝，落盘目录可改', (WidgetTester tester) async {
    if (!await loadSimHeiFont()) {
      return; // 没有中文字体就不出图
    }
    tester.view.devicePixelRatio = 1.0;
    tester.view.physicalSize = const Size(640, 420);
    addTearDown(tester.view.reset);

    final GlobalKey boundaryKey = GlobalKey();
    String? answer = 'unset';
    await tester.pumpWidget(RepaintBoundary(
      key: boundaryKey,
      child: MaterialApp(
        theme: ThemeData(fontFamily: 'SimHei', useMaterial3: true),
        home: Scaffold(
          backgroundColor: const Color(0xFF202225),
          body: Builder(
            builder: (BuildContext context) => Center(
              child: ElevatedButton(
                key: const Key('open'),
                onPressed: () async {
                  answer = await showIncomingFileDialog(
                    context,
                    kRequest,
                    defaultDirectory: r'C:\Users\DHL\Downloads',
                    pickDirectory: () async => null,
                  );
                },
                child: const Text('对端发来文件'),
              ),
            ),
          ),
        ),
      ),
    ));
    await tester.tap(find.byKey(const Key('open')));
    await tester.pumpAndSettle();

    expect(find.byKey(const Key('incomingFileDialog')), findsOneWidget);
    expect(find.textContaining('会议纪要.pdf'), findsWidgets);
    // 默认拒绝：弹窗里不许有"接受"被默认高亮这件事之外的东西抢走注意力。
    expect(find.byKey(const Key('incomingFileReject')), findsOneWidget);
    expect(find.byKey(const Key('incomingFileChangeDirectory')), findsOneWidget);

    final int written = await capturePng(tester, boundaryKey, '$kOutDir\\transfer-incoming.png');
    expect(written, greaterThan(1000));

    await tester.tap(find.byKey(const Key('incomingFileReject')));
    await tester.pumpAndSettle();
    expect(answer, isNull);
  });

  testWidgets('拒绝之后状态如实写「已拒绝」', (WidgetTester tester) async {
    if (!await loadSimHeiFont()) {
      return;
    }
    tester.view.devicePixelRatio = 1.0;
    tester.view.physicalSize = const Size(560, 260);
    addTearDown(tester.view.reset);

    final FakeTransferGateway gateway = FakeTransferGateway();
    final FileTransferController controller = FileTransferController(gateway: gateway);
    controller.handleIncoming(kRequest);
    await controller.decline('recv-1');
    expect(gateway.rejected, <String>['recv-1']);

    final GlobalKey boundaryKey = GlobalKey();
    await tester.pumpWidget(RepaintBoundary(
      key: boundaryKey,
      child: MaterialApp(
        theme: ThemeData(fontFamily: 'SimHei', useMaterial3: true),
        home: Scaffold(
          backgroundColor: const Color(0xFF202225),
          body: SingleChildScrollView(
            padding: const EdgeInsets.all(16),
            child: FileTransferSection(controller: controller),
          ),
        ),
      ),
    ));
    await tester.pump();

    final String status =
        tester.widget<Text>(find.byKey(const Key('transferStatus_recv-1'))).data!;
    expect(status, contains('已拒绝'));

    final int written = await capturePng(tester, boundaryKey, '$kOutDir\\transfer-declined.png');
    expect(written, greaterThan(1000));
  });
}
