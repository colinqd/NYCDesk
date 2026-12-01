// 会话页的两块新外设（互传 / 摄像头）确实出现在控制面板里，
// 并把「控制面板 + 摄像头小窗 + 诊断」渲染成一张图，给评审看布局。
//
// 这张图是 **widget 渲染**（真实字体从 %WINDIR%\Fonts 载入），不是真机截图：
// 真机截图需要连上一台被控端，而在这台机器上驱动窗口会碰到用户正在用的桌面。

import 'dart:async';
import 'dart:io';
import 'dart:ui' as ui;

import 'package:flutter/material.dart';
import 'package:flutter/rendering.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/camera/camera_window.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_gateway.dart';
import 'package:nycdesk_desktop_ui/src/session/control_panel.dart';
import 'package:nycdesk_desktop_ui/src/session/effective_settings.dart';
import 'package:nycdesk_desktop_ui/src/shell/diagnostics_overlay.dart';
import 'package:nycdesk_desktop_ui/src/transfer/file_transfer.dart';

class _Gateway implements FileTransferGateway {
  final StreamController<TransferProgress> _progress =
      StreamController<TransferProgress>.broadcast();

  /// 模拟原生推上来的一条进度/结局事件（真实实现由 FFI 事件流喂进来）。
  void emit(TransferProgress event) => _progress.add(event);

  @override
  bool get available => true;

  @override
  Stream<IncomingFileRequest> get incomingRequests => const Stream<IncomingFileRequest>.empty();

  @override
  Stream<TransferProgress> get progress => _progress.stream;

  @override
  Future<String?> startSend(String path) async => 'send-1';

  @override
  Future<void> accept(String id, {required String directory}) async {}

  @override
  Future<void> reject(String id) async {}

  @override
  Future<void> cancel(String id) async {}
}

class _Camera implements CameraGateway {
  @override
  bool get available => true;

  @override
  Future<void> start() async {}

  @override
  Future<void> stop() async {}
}

const SessionSummary kSession = SessionSummary(
  host: '100.27.204.28',
  port: 7812,
  deviceName: 'DESKTOP-ABC',
  transport: SessionTransport.tls,
  pinSourceLabel: '内置信任值',
  nativeBacked: true,
  textureId: 7,
  textureRegistered: true,
  sessionRunning: true,
  persistent: true,
  remoteWidth: 1920,
  remoteHeight: 1080,
);

void main() {
  testWidgets('控制面板里出现「发送文件…」与摄像头开关', (WidgetTester tester) async {
    tester.view.devicePixelRatio = 1.0;
    tester.view.physicalSize = const Size(1000, 760);
    addTearDown(tester.view.reset);

    final FileTransferController transfer = FileTransferController(gateway: _Gateway());
    final CameraController camera = CameraController(gateway: _Camera())..bindPeer('DESKTOP-ABC');

    await tester.pumpWidget(MaterialApp(
      home: Scaffold(
        body: Stack(children: <Widget>[
          ControlPanel(
            layout: const ControlPanelLayout(),
            onLayoutChanged: (ControlPanelLayout _) {},
            session: kSession,
            diagnosticsVisible: false,
            onDiagnosticsChanged: (bool _) {},
            transfer: transfer,
            camera: camera,
          ),
        ]),
      ),
    ));
    await tester.pump();

    expect(find.byKey(const Key('sendFileButton')), findsOneWidget);
    expect(find.byKey(const Key('controlPanelCamera')), findsOneWidget);
    expect(find.text('打开对端摄像头'), findsOneWidget);
  });

  testWidgets('把三块界面渲染成一张图（评审用，不是真机截图）',
      timeout: const Timeout(Duration(minutes: 2)), (WidgetTester tester) async {
    final String fontPath = r'C:\Windows\Fonts\simhei.ttf';
    if (!File(fontPath).existsSync()) {
      // 没有中文字体就不出图：出一张全是方框的图比不出更误导。
      return;
    }
    final ByteData font = ByteData.sublistView(File(fontPath).readAsBytesSync());
    final FontLoader loader = FontLoader('SimHei')..addFont(Future<ByteData>.value(font));
    await loader.load();

    const double width = 980;
    const double height = 720;
    tester.view.devicePixelRatio = 1.0;
    tester.view.physicalSize = const Size(width, height);
    addTearDown(tester.view.reset);

    final _Gateway gateway = _Gateway();
    final FileTransferController transfer = FileTransferController(
      gateway: gateway,
      picker: () async => const PickedFile(
        path: r'C:\Users\DHL\Documents\合同.pdf',
        name: '合同.pdf',
        sizeBytes: 12 * 1024 * 1024,
      ),
    );
    transfer.handleIncoming(const IncomingFileRequest(
      id: 'recv-1',
      fileName: '会议纪要.pdf',
      totalBytes: 8 * 1024 * 1024,
      peerName: 'DESKTOP-ABC',
      savePath: r'C:\Users\DHL\Downloads\会议纪要.pdf',
    ));
    await transfer.accept('recv-1', directory: r'C:\Users\DHL\Downloads');
    gateway.emit(const TransferProgress(
      id: 'recv-1',
      outgoing: false,
      total: 8 * 1024 * 1024,
      transferred: 3 * 1024 * 1024,
    ));
    // 失败行必须走真实发送路径：controller 只认原生 id，凭空捏一条 id 会被当未知事件丢掉。
    await transfer.sendFile();
    gateway.emit(const TransferProgress(
      id: 'send-1',
      outgoing: true,
      total: 12 * 1024 * 1024,
      transferred: 12 * 1024 * 1024,
      outcome: TransferOutcomeKind.failed,
      detail: 'ENOSPC: 磁盘空间不足',
    ));
    await tester.pump();

    final CameraController camera = CameraController(gateway: _Camera())..bindPeer('DESKTOP-ABC');
    await camera.toggle();

    final QualityDiagnosticsData diagnostics = buildQualityDiagnostics(
      report: const EffectiveQualityReport(
        configuredWidth: 1280,
        configuredKbps: 2000,
        appliedWidth: 1280,
        appliedKbps: 2000,
        encoderWidth: 1280,
        encoderHeight: 720,
        actualKbps: 1850,
      ),
      adaptive: const SenderAdaptiveState(
        targetKbps: 200,
        targetFps: 30,
        targetWidth: 640,
        lastDowngradeReason: 'loss>5%',
      ),
    );

    final GlobalKey boundaryKey = GlobalKey();
    await tester.pumpWidget(MaterialApp(
      theme: ThemeData(fontFamily: 'SimHei', useMaterial3: true),
      home: RepaintBoundary(
        key: boundaryKey,
        child: Scaffold(
          backgroundColor: const Color(0xFF202225),
          body: Stack(children: <Widget>[
            ControlPanel(
              layout: const ControlPanelLayout(x: 0.02, y: 0.04),
              onLayoutChanged: (ControlPanelLayout _) {},
              session: kSession,
              diagnosticsVisible: true,
              onDiagnosticsChanged: (bool _) {},
              transfer: transfer,
              camera: camera,
              onDisconnect: () {},
            ),
            Positioned(
              left: 360,
              top: 24,
              child: DiagnosticsPanel(rows: diagnostics.rows, warns: diagnostics.warns),
            ),
            CameraWindow(controller: camera, initialOffset: const Offset(380, 430)),
          ]),
        ),
      ),
    ));
    await tester.pumpAndSettle();

    // 布局自检：三块面板不许互相压住（评审图上一压就等于白画）。
    final Rect panelRect = tester.getRect(find.byKey(const Key('controlPanel')));
    final Rect diagnosticsRect = tester.getRect(find.byKey(const Key('diagnosticsOverlay')));
    final Rect cameraRect = tester.getRect(find.byKey(const Key('cameraWindow')));
    expect(panelRect.overlaps(diagnosticsRect), isFalse);
    expect(panelRect.overlaps(cameraRect), isFalse);
    expect(diagnosticsRect.overlaps(cameraRect), isFalse);

    // 图片编码是真异步：必须在 runAsync 里做，否则假时钟会把它挂到测试超时。
    final int? written = await tester.runAsync<int?>(() async {
      final RenderRepaintBoundary boundary =
          boundaryKey.currentContext!.findRenderObject()! as RenderRepaintBoundary;
      final ui.Image image = await boundary.toImage(pixelRatio: 2);
      final ByteData? png = await image.toByteData(format: ui.ImageByteFormat.png);
      if (png == null) {
        return null;
      }
      final Directory out = Directory(r"C:\Users\DHL\.capy\work\NYCD-66\shots");
      out.createSync(recursive: true);
      final File file = File('${out.path}\\session-extras.png');
      file.writeAsBytesSync(png.buffer.asUint8List());
      return file.lengthSync();
    });
    expect(written, isNotNull);
    expect(written!, greaterThan(1000));
  });
}
