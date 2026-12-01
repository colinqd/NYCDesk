import 'dart:convert';
import 'dart:io';
import 'dart:ui' show Offset, Size;

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/session/letterbox_fit.dart';

/// 三端坐标一致性的 Dart 一端。
///
/// 期望值只来自 `tests/fixtures/geometry/coordinate_cases.json`：这里不重算任何
/// 几何，只把用例喂给 [SessionViewGeometry] 再与文件里的数字比对。若某个期望值
/// 需要在测试里「先换算一下」才对得上，就说明 Dart 端已经与单一事实源分叉——应当
/// 改实现或改文件，而不是在测试里补一个转换。
///
/// 内容矩形与原点也一并断言：只比归一值的话，原点偏了、归一值凑巧对上的情况会被
/// 漏掉，而原点正是 letterbox 最容易错的地方。
///
/// 归一值按整数精确比对（容差 0）：放宽到 ±1 会把「三端口径差一格」这种错位吸收掉，
/// 而那正是本文件要防的事。
void main() {
  final List<Map<String, dynamic>> cases = _loadCases();

  test('用例文件覆盖三档缩放与两种帧比例', () {
    final Set<String> modes = cases.map((Map<String, dynamic> c) => c['mode'] as String).toSet();
    expect(modes, containsAll(<String>['fit', 'fill', 'actual']));

    final Set<String> frames = cases
        .map((Map<String, dynamic> c) => '${_i(c['frame'], 'w')}x${_i(c['frame'], 'h')}')
        .toSet();
    expect(frames, containsAll(<String>['1920x1080', '1920x1200']));
  });

  for (final Map<String, dynamic> item in cases) {
    test('${item['id']}：${item['note']}', () {
      final Map<String, dynamic> expected = item['expect'] as Map<String, dynamic>;
      final Map<String, dynamic> content = expected['content'] as Map<String, dynamic>;
      final Map<String, dynamic> origin = expected['origin'] as Map<String, dynamic>;

      final Size viewport = Size(_d(item['viewport'], 'w'), _d(item['viewport'], 'h'));
      final double contentW = _d(content, 'w');
      final double contentH = _d(content, 'h');

      // 裁剪模式（schema_rev 22）：用例带 source 时，这一帧只覆盖桌面的一部分。
      // 传的是**像素**（source / desktop），与生产路径一致（生产里两个数来自 viewport_ack）。
      final Map<String, dynamic>? source = item['source'] as Map<String, dynamic>?;
      final Map<String, dynamic>? desktop = item['desktop'] as Map<String, dynamic>?;
      final SourceFrame sourceFrame = source == null
          ? SourceFrame.full
          : SourceFrame.fromCrop(
              sourceWidth: _i(desktop!, 'w'),
              sourceHeight: _i(desktop, 'h'),
              cropX: _i(source, 'left'),
              cropY: _i(source, 'top'),
              cropWidth: _i(source, 'w'),
              cropHeight: _i(source, 'h'),
            );

      final SessionViewGeometry geometry = SessionViewGeometry.compute(
        viewport: viewport,
        remoteSize: Size(_d(item['frame'], 'w'), _d(item['frame'], 'h')),
        mode: _mode(item['mode'] as String),
        zoomFactor: _d(item, 'zoom'),
        devicePixelRatio: _d(item, 'dpr'),
        source: sourceFrame,
        // Dart 的 anchor 是「视口中心对应的内容比例」，scroll 是相对居中的偏移，
        // 所以这里把 scroll 换成 anchor；两端语义不同但指向同一个内容矩形。
        viewAnchor: Offset(
          _anchorFor(_d(item['scroll'], 'x'), contentW, viewport.width),
          _anchorFor(_d(item['scroll'], 'y'), contentH, viewport.height),
        ),
      );

      expect(geometry.contentSize.width, closeTo(contentW, 1e-3), reason: '内容宽');
      expect(geometry.contentSize.height, closeTo(contentH, 1e-3), reason: '内容高');
      expect(geometry.contentOrigin.dx, closeTo(_d(origin, 'x'), 1e-3), reason: '内容原点 X');
      expect(geometry.contentOrigin.dy, closeTo(_d(origin, 'y'), 1e-3), reason: '内容原点 Y');

      final ({int xNorm, int yNorm}) norm = geometry.fit.normalize(
        Offset(_d(item['point'], 'x'), _d(item['point'], 'y')),
      );
      expect(norm.xNorm, _i(expected, 'normX'), reason: '归一 X');
      expect(norm.yNorm, _i(expected, 'normY'), reason: '归一 Y');
    });
  }
}

/// scroll 相对「居中」的偏移；内容不溢出时居中，anchor 不参与计算。
double _anchorFor(double scroll, double content, double viewport) {
  if (content <= viewport || content <= 0) {
    return 0.5;
  }
  return 0.5 + scroll / content;
}

SessionZoomMode _mode(String name) {
  switch (name) {
    case 'fit':
      return SessionZoomMode.fit;
    case 'fill':
      return SessionZoomMode.fill;
    case 'actual':
      return SessionZoomMode.actual;
    default:
      throw StateError('未知 mode：$name');
  }
}

double _d(Map<String, dynamic> map, String key) => (map[key] as num).toDouble();

int _i(Map<String, dynamic> map, String key) => (map[key] as num).round();

/// 从当前目录向上找仓库根下的用例文件：`flutter test` 的工作目录是包根，
/// 但直接跑单个文件时可能不是，向上找比写死层级稳。
List<Map<String, dynamic>> _loadCases() {
  Directory dir = Directory.current;
  for (int depth = 0; depth < 8; depth++) {
    final File file = File('${dir.path}/tests/fixtures/geometry/coordinate_cases.json');
    if (file.existsSync()) {
      final Map<String, dynamic> document =
          jsonDecode(file.readAsStringSync()) as Map<String, dynamic>;
      return (document['cases'] as List<dynamic>).cast<Map<String, dynamic>>();
    }
    if (dir.parent.path == dir.path) {
      break;
    }
    dir = dir.parent;
  }
  throw StateError('找不到 tests/fixtures/geometry/coordinate_cases.json（cwd=${Directory.current.path}）');
}
