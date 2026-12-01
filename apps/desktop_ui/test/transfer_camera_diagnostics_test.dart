// 文件互传 / 摄像头 / 诊断四联对比的界面契约（事件驱动版）。
//
// 每条都在守一个"用户会因此做错决定"的点：假进度、糊弄的失败原因、不问就收文件、
// 吞掉"对方拒绝"、以及诊断里把设置值当成实际生效值。

import 'dart:async';

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/camera/camera_window.dart';
import 'package:nycdesk_desktop_ui/src/session/effective_settings.dart';
import 'package:nycdesk_desktop_ui/src/shell/diagnostics_overlay.dart';
import 'package:nycdesk_desktop_ui/src/transfer/file_transfer.dart';
import 'package:nycdesk_desktop_ui/src/transfer/file_transfer_ui.dart';

/// 事件驱动的假网关：进度与结局都从一条流上来，与真实链路同形。
class _FakeTransfer implements FileTransferGateway {
  _FakeTransfer({this.available = true});

  @override
  bool available;

  final StreamController<TransferProgress> progressCtl =
      StreamController<TransferProgress>.broadcast();
  final StreamController<IncomingFileRequest> incomingCtl =
      StreamController<IncomingFileRequest>.broadcast();

  final List<String> accepted = <String>[];
  final List<String> rejected = <String>[];
  final List<String> cancelled = <String>[];
  final List<String> sentPaths = <String>[];

  /// 下一次 startSend 返回的 id；null = 当场失败。
  String? nextSendId = 'n-1';

  @override
  Stream<TransferProgress> get progress => progressCtl.stream;

  @override
  Stream<IncomingFileRequest> get incomingRequests => incomingCtl.stream;

  @override
  Future<String?> startSend(String path) async {
    sentPaths.add(path);
    return nextSendId;
  }

  @override
  Future<void> accept(String id, {required String directory}) async =>
      accepted.add('$id|$directory');

  @override
  Future<void> reject(String id) async => rejected.add(id);

  @override
  Future<void> cancel(String id) async => cancelled.add(id);

  void emit(TransferProgress event) => progressCtl.add(event);

  void incoming(IncomingFileRequest request) => incomingCtl.add(request);
}

class _FakeCamera implements CameraGateway {
  _FakeCamera({this.deny = false});

  @override
  bool available = true;

  final bool deny;
  int starts = 0;
  int stops = 0;

  @override
  Future<void> start() async {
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

const PickedFile kPicked = PickedFile(path: r'C:\tmp\big.bin', name: 'big.bin', sizeBytes: 1000);

void main() {
  group('文件互传', () {
    testWidgets('发送：进度来自事件里的真实字节，完成后显示已完成', (WidgetTester tester) async {
      final _FakeTransfer gateway = _FakeTransfer();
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
      final _FakeTransfer gateway = _FakeTransfer();
      final FileTransferController controller =
          FileTransferController(gateway: gateway, picker: () async => kPicked);
      await controller.sendFile();

      gateway.emit(const TransferProgress(id: 'n-1', outgoing: true, total: 1000, transferred: 800));
      gateway.emit(const TransferProgress(id: 'n-1', outgoing: true, total: 1000, transferred: 300));
      await Future<void>.delayed(Duration.zero);

      expect(controller.entries.single.transferredBytes, 800);
      expect(controller.entries.single.fraction, closeTo(0.8, 1e-9));
    });

    testWidgets('失败要给出具体原因，不是"传输失败"四个字', (WidgetTester tester) async {
      final _FakeTransfer gateway = _FakeTransfer();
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
          FileTransferController(gateway: _FakeTransfer(available: false));
      await _pump(tester, SingleChildScrollView(child: FileTransferSection(controller: controller)));

      expect(find.byKey(const Key('sendFileButton')), findsNothing);
      expect(find.byKey(const Key('transferUnavailable')), findsOneWidget);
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

      expect(find.byKey(const Key('incomingFileDialog')), findsOneWidget);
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
      final _FakeTransfer gateway = _FakeTransfer();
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
      final _FakeTransfer gateway = _FakeTransfer();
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
  });

  group('摄像头', () {
    testWidgets('开关打开后小窗出现，标题写明是谁的摄像头；关闭即 stop', (WidgetTester tester) async {
      final _FakeCamera gateway = _FakeCamera();
      final CameraController controller = CameraController(gateway: gateway)..bindPeer('DESKTOP-ABC');
      await _pump(tester, Stack(children: <Widget>[CameraWindow(controller: controller)]));

      expect(find.byKey(const Key('cameraWindow')), findsNothing);
      await controller.toggle();
      await tester.pumpAndSettle();

      expect(find.byKey(const Key('cameraWindow')), findsOneWidget);
      expect(
        tester.widget<Text>(find.byKey(const Key('cameraWindowTitle'))).data,
        'DESKTOP-ABC 的摄像头',
      );
      expect(gateway.starts, 1);

      await tester.tap(find.byKey(const Key('cameraWindowClose')));
      await tester.pumpAndSettle();
      expect(gateway.stops, 1, reason: '关窗口＝camera_stop，否则用户以为关了其实还开着');
      expect(find.byKey(const Key('cameraWindow')), findsNothing);
    });

    testWidgets('对方拒绝时明确显示"对方未允许打开摄像头"，不许吞掉', (WidgetTester tester) async {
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
        '对方未允许打开摄像头',
      );
    });
  });

  group('诊断：四联对比与自适应', () {
    testWidgets('设置与生效不一致时标黄，并写明来源', (WidgetTester tester) async {
      final QualityDiagnosticsData data = buildQualityDiagnostics(
        report: const EffectiveQualityReport(
          configuredWidth: 1280,
          configuredKbps: 2000,
          appliedWidth: 640,
          appliedKbps: 300,
          appliedSource: '宿主命令行',
          encoderWidth: 640,
          encoderHeight: 360,
          actualKbps: 280,
        ),
      );
      expect(data.warns, contains('实际生效'));

      await _pump(tester, DiagnosticsPanel(rows: data.rows, warns: data.warns));
      expect(find.byKey(const Key('diagnosticsWarn_实际生效')), findsOneWidget);
      expect(find.textContaining('来源：宿主命令行'), findsOneWidget);
    });

    testWidgets('自适应目标与最近降档原因要显眼（用户靠它发现被降到 200 kbps）', (WidgetTester tester) async {
      final QualityDiagnosticsData data = buildQualityDiagnostics(
        report: const EffectiveQualityReport(
          configuredWidth: 1280,
          configuredKbps: 2000,
          appliedWidth: 1280,
          appliedKbps: 2000,
          encoderWidth: 1280,
          encoderHeight: 720,
          actualKbps: 1900,
        ),
        adaptive: const SenderAdaptiveState(
          targetKbps: 200,
          targetFps: 30,
          targetWidth: 640,
          lastDowngradeReason: 'loss>5%',
        ),
      );
      expect(data.warns, isEmpty, reason: '设置与生效一致时不该标黄，否则黄标会变噪音');

      await _pump(tester, DiagnosticsPanel(rows: data.rows, warns: data.warns));
      expect(find.textContaining('200 kbps · 30 fps · 宽 640'), findsOneWidget);
      expect(find.text('loss>5%'), findsOneWidget);
    });

    test('从宿主命令行读生效值', () {
      final ({int? width, int? kbps})? applied = parseAppliedQuality(<String>[
        '--serve',
        '--max-width',
        '640',
        '--bitrate',
        '300',
      ]);
      expect(applied?.width, 640);
      expect(applied?.kbps, 300);
      expect(parseAppliedQuality(<String>['--serve']), isNull);
    });
  });
}
