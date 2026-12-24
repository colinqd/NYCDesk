// 文件互传 / 摄像头的界面契约（事件驱动版）。
//
// 每条都在守一个"用户会因此做错决定"的点：假进度、糊弄的失败原因、不问就收文件、
// 吞掉"对方拒绝"。

import 'dart:async';

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/camera/camera_window.dart';
import 'package:nycdesk_desktop_ui/src/session/media_lanes.dart' show CameraStreamParams;
import 'package:nycdesk_desktop_ui/src/transfer/file_transfer.dart';
import 'package:nycdesk_desktop_ui/src/transfer/file_transfer_ui.dart';

import 'support/transfer_fakes.dart';
import 'support/expect_keys.dart';

class _FakeCamera implements CameraGateway {
  _FakeCamera({this.deny = false});

  @override
  bool available = true;

  final bool deny;
  int starts = 0;
  int stops = 0;

  @override
  Future<void> start({CameraStreamParams params = const CameraStreamParams()}) async {
    starts++;
    if (deny) {
      throw const CameraDeniedException();
    }
  }

  @override
  Future<void> stop() async => stops++;
}

Future<void> _pump(WidgetTester tester, Widget child) async {
  await tester.pumpWidget(MaterialApp(home: Scaffold(body: child)));
  await tester.pump();
}

/// accept 挂起直到测试放行：模拟「确认框还在等网关时会话被销毁」。
class _HoldAcceptGateway extends FakeTransferGateway {
  final Completer<void> gate = Completer<void>();

  @override
  Future<void> accept(String id, {required String directory}) async {
    await gate.future;
    accepted.add('$id|$directory');
  }
}

const PickedFile kPicked = PickedFile(path: r'C:\tmp\big.bin', name: 'big.bin', sizeBytes: 1000);

void main() {
  group('文件互传', () {
    testWidgets('发送：进度来自事件里的真实字节，完成后显示已完成', (WidgetTester tester) async {
      final FakeTransferGateway gateway = FakeTransferGateway();
      final FileTransferController controller =
          FileTransferController(gateway: gateway, picker: () async => kPicked);
      await _pump(tester, SingleChildScrollView(child: FileTransferSection(controller: controller)));

      await tester.tap(find.byKey(const Key('sendFileButton')));
      await tester.pump();
      expect(gateway.sentPaths, <String>[kPicked.path]);

      gateway.emit(const TransferProgress(id: 'n-1', outgoing: true, total: 1000, transferred: 0));
      gateway.emit(const TransferProgress(id: 'n-1', outgoing: true, total: 1000, transferred: 620));
      gateway.emit(const TransferProgress(id: 'n-1', outgoing: true, total: 1000, transferred: 1000));
      await tester.pump();
      expect(controller.entries.single.transferredBytes, 1000);
      expect(
        tester.widget<Text>(find.byKey(const Key('transferStatus_n-1'))).data,
        contains('1000 B'),
      );

      gateway.emit(const TransferProgress(
        id: 'n-1',
        outgoing: true,
        total: 1000,
        transferred: 1000,
        outcome: TransferOutcomeKind.sent,
      ));
      await tester.pump();

      expect(controller.entries.single.state, TransferState.done);
      expect(
        tester.widget<Text>(find.byKey(const Key('transferStatus_n-1'))).data,
        '已完成 1000 B',
      );
    });

    testWidgets('进度不许回退：旧事件把进度条拖回去就是骗人', (WidgetTester tester) async {
      final FakeTransferGateway gateway = FakeTransferGateway();
      final FileTransferController controller =
          FileTransferController(gateway: gateway, picker: () async => kPicked);
      await controller.sendFile();

      gateway.emit(const TransferProgress(id: 'n-1', outgoing: true, total: 1000, transferred: 800));
      gateway.emit(const TransferProgress(id: 'n-1', outgoing: true, total: 1000, transferred: 300));
      await tester.pump();

      expect(controller.entries.single.transferredBytes, 800);
      expect(controller.entries.single.fraction, closeTo(0.8, 1e-9));
    });

    testWidgets('失败要给出具体原因，不是"传输失败"四个字', (WidgetTester tester) async {
      final FakeTransferGateway gateway = FakeTransferGateway();
      final FileTransferController controller =
          FileTransferController(gateway: gateway, picker: () async => kPicked);
      await _pump(tester, SingleChildScrollView(child: FileTransferSection(controller: controller)));
      await tester.tap(find.byKey(const Key('sendFileButton')));
      await tester.pump();

      gateway.emit(const TransferProgress(
        id: 'n-1',
        outgoing: true,
        total: 1000,
        transferred: 500,
        outcome: TransferOutcomeKind.failed,
        detail: 'write failed: ENOSPC',
      ));
      await tester.pump();

      final String status =
          tester.widget<Text>(find.byKey(const Key('transferStatus_n-1'))).data!;
      expect(status, contains('对方磁盘空间不足'));
      expect(status, contains('ENOSPC'), reason: '原始错误要留着，否则支持人员无从下手');
    });

    testWidgets('后端未接入时不显示一个按下去必失败的按钮', (WidgetTester tester) async {
      final FileTransferController controller =
          FileTransferController(gateway: FakeTransferGateway(available: false));
      await _pump(tester, SingleChildScrollView(child: FileTransferSection(controller: controller)));

      expectNoKey('sendFileButton');
      expectKey('transferUnavailable');
    });

    testWidgets('接收确认框给出落盘目录；拒绝返回 null（默认就是拒绝）', (WidgetTester tester) async {
      String? answer;
      const IncomingFileRequest request = IncomingFileRequest(
        id: 'recv-1',
        fileName: '报告.pdf',
        totalBytes: 2048,
        peerName: 'DESKTOP-ABC',
      );
      await tester.pumpWidget(MaterialApp(
        home: Scaffold(
          body: Builder(
            builder: (BuildContext context) => Column(children: <Widget>[
              TextButton(
                key: const Key('open'),
                onPressed: () async {
                  answer = await showIncomingFileDialog(
                    context,
                    request,
                    defaultDirectory: r'C:\Users\DHL\Downloads',
                    pickDirectory: () async => r'D:\收件',
                  );
                },
                child: const Text('open'),
              ),
            ]),
          ),
        ),
      ));

      await tester.tap(find.byKey(const Key('open')));
      await tester.pumpAndSettle();

      expectKey('incomingFileDialog');
      expect(find.text('报告.pdf'), findsOneWidget);
      expect(find.text('2.0 KB'), findsOneWidget);
      expect(find.text('DESKTOP-ABC'), findsOneWidget);
      expect(find.text(r'C:\Users\DHL\Downloads'), findsOneWidget);

      // 换目录 → 接收，返回的是用户选定的那个目录。
      await tester.tap(find.byKey(const Key('incomingFileChangeDirectory')));
      await tester.pumpAndSettle();
      expect(find.text(r'D:\收件'), findsOneWidget);
      await tester.tap(find.byKey(const Key('incomingFileAccept')));
      await tester.pumpAndSettle();
      expect(answer, r'D:\收件');

      // 再开一次，点拒绝 → null（调用方按默认拒绝处理）。
      answer = 'sentinel';
      await tester.tap(find.byKey(const Key('open')));
      await tester.pumpAndSettle();
      await tester.tap(find.byKey(const Key('incomingFileReject')));
      await tester.pumpAndSettle();
      expect(answer, isNull);
    });

    test('接收请求挂成"等待你确认"；拒绝回网关，状态如实', () async {
      final FakeTransferGateway gateway = FakeTransferGateway();
      final FileTransferController controller = FileTransferController(gateway: gateway);
      gateway.incoming(const IncomingFileRequest(
        id: 'recv-2',
        fileName: 'x.zip',
        totalBytes: 10,
        peerName: 'PEER',
      ));
      controller.handleIncoming(const IncomingFileRequest(
        id: 'recv-2',
        fileName: 'x.zip',
        totalBytes: 10,
        peerName: 'PEER',
      ));
      await Future<void>.delayed(Duration.zero);
      expect(controller.entries.single.statusLabel, '等待你确认');

      await controller.decline('recv-2');
      expect(controller.entries.single.state, TransferState.declined);
      expect(gateway.rejected, <String>['recv-2']);
    });

    test('接受时把用户选的目录交给网关', () async {
      final FakeTransferGateway gateway = FakeTransferGateway();
      final FileTransferController controller = FileTransferController(gateway: gateway);
      controller.handleIncoming(const IncomingFileRequest(
        id: 'recv-3',
        fileName: 'y.bin',
        totalBytes: 5,
        peerName: 'PEER',
      ));

      await controller.accept('recv-3', directory: r'D:\收件');
      expect(gateway.accepted, <String>[r'recv-3|D:\收件']);
    });

    test('dispose 后才完成 accept：不抛 used-after-disposed', () async {
      final _HoldAcceptGateway gateway = _HoldAcceptGateway();
      final FileTransferController controller = FileTransferController(gateway: gateway);
      controller.handleIncoming(const IncomingFileRequest(
        id: 'recv-4',
        fileName: 'z.bin',
        totalBytes: 5,
        peerName: 'PEER',
      ));

      final Future<void> pending = controller.accept('recv-4', directory: r'D:\收件');
      await Future<void>.delayed(Duration.zero);
      controller.dispose();
      gateway.gate.complete();
      await expectLater(pending, completes);
    });
  });

  group('摄像头', () {
    testWidgets('开关打开后小窗出现，标题写明是谁的摄像头；关闭即 stop', (WidgetTester tester) async {
      final _FakeCamera gateway = _FakeCamera();
      final CameraController controller = CameraController(gateway: gateway)..bindPeer('DESKTOP-ABC');
      await _pump(tester, Stack(children: <Widget>[CameraWindow(controller: controller)]));

      expectNoKey('cameraWindow');
      await controller.toggle();
      await tester.pumpAndSettle();

      expectKey('cameraWindow');
      expect(
        tester.widget<Text>(find.byKey(const Key('cameraWindowTitle'))).data,
        'DESKTOP-ABC 的摄像头',
      );
      expect(gateway.starts, 1);

      await tester.tap(find.byKey(const Key('cameraWindowClose')));
      await tester.pumpAndSettle();
      expect(gateway.stops, 1, reason: '关窗口＝camera_stop，否则用户以为关了其实还开着');
      expectNoKey('cameraWindow');
    });

    testWidgets('对方拒绝时明确显示"摄像头被拒绝"，不许吞掉', (WidgetTester tester) async {
      final _FakeCamera gateway = _FakeCamera(deny: true);
      final CameraController controller = CameraController(gateway: gateway);
      await _pump(tester, Stack(children: <Widget>[CameraWindow(controller: controller)]));

      await controller.toggle();
      await tester.pumpAndSettle();

      expect(controller.state, CameraState.denied);
      expect(
        tester.widget<Text>(find.descendant(
          of: find.byKey(const Key('cameraWindowBanner')),
          matching: find.byType(Text),
        )).data,
        '摄像头被拒绝',
      );
    });
  });

}
