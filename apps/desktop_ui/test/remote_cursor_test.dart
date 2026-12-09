import 'dart:ui' show Rect, Size;

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/session/letterbox_fit.dart';
import 'package:nycdesk_desktop_ui/src/session/remote_cursor.dart';

/// 造一条光标快照：只暴露与「画在哪」有关的字段，位图按 32×32、热点 (0,0) 取，
/// 这样断言可以直接对热点坐标 —— 热点是不是左上角由 `hotspot_*` 的用例单独钉。
CursorSnapshot snapshot({
  int xNorm = 0,
  int yNorm = 0,
  int shapeId = 1,
  int transformVersion = 0,
  int width = 32,
  int height = 32,
  int hotspotX = 0,
  int hotspotY = 0,
  bool enabled = true,
  bool visible = true,
  int revision = 0,
}) {
  return CursorSnapshot(
    enabled: enabled,
    visible: visible,
    xNorm: xNorm,
    yNorm: yNorm,
    shapeId: shapeId,
    transformVersion: transformVersion,
    displayId: 0,
    width: width,
    height: height,
    hotspotX: hotspotX,
    hotspotY: hotspotY,
    revision: revision,
  );
}

/// 1920×1080 桌面装进 1000×400 的背板（letterbox 后内容 711×400，左右各带 144 黑边）。
LetterboxFit letterboxed() => LetterboxFit.contain(
      boxWidth: 1000,
      boxHeight: 400,
      aspectRatio: 1920 / 1080,
    );

const Size desktop = Size(1920, 1080);

void main() {
  group('cursorPlacement 落点', () {
    test('四角与中心落在同一套 letterbox 几何上（误差 ≤ 1px）', () {
      final LetterboxFit fit = letterboxed();
      final double scale = fit.contentWidth / desktop.width;
      // 期望值用 fit 自己算：判据只允许有一条（另写一份公式就是第二个真相）。
      final List<(int, int, double, double)> cases = <(int, int, double, double)>[
        (0, 0, fit.offsetX, fit.offsetY),
        (10000, 0, fit.offsetX + fit.contentWidth, fit.offsetY),
        (0, 10000, fit.offsetX, fit.offsetY + fit.contentHeight),
        (10000, 10000, fit.offsetX + fit.contentWidth, fit.offsetY + fit.contentHeight),
        (5000, 5000, fit.offsetX + fit.contentWidth / 2, fit.offsetY + fit.contentHeight / 2),
      ];
      for (final (int xn, int yn, double ex, double ey) in cases) {
        final Rect? rect = cursorPlacement(
          snapshot: snapshot(xNorm: xn, yNorm: yn),
          fit: fit,
          remoteSize: desktop,
        );
        expect(rect, isNotNull, reason: '($xn,$yn) 应该画');
        expect(rect!.left, closeTo(ex, 1.0), reason: '($xn,$yn) left');
        expect(rect.top, closeTo(ey, 1.0), reason: '($xn,$yn) top');
        // 位图是桌面物理像素口径：缩放必须等于内容宽 ÷ 桌面宽。
        expect(rect.width, closeTo(32 * scale, 1e-9));
        expect(rect.height, closeTo(32 * scale, 1e-9));
      }
    });

    test('热点参与换算：热点不在左上角时位图向左上让位', () {
      final LetterboxFit fit = letterboxed();
      final double scale = fit.contentWidth / desktop.width;
      final Rect? rect = cursorPlacement(
        snapshot: snapshot(xNorm: 5000, yNorm: 5000, hotspotX: 8, hotspotY: 8),
        fit: fit,
        remoteSize: desktop,
      );
      expect(rect, isNotNull);
      final Offset point = fit.denormalize(xNorm: 5000, yNorm: 5000);
      expect(rect!.left, closeTo(point.dx - 8 * scale, 1e-9));
      expect(rect.top, closeTo(point.dy - 8 * scale, 1e-9));
    });

    test('通道未启用 / 不可画 / 形状为 0 一律不画', () {
      final LetterboxFit fit = letterboxed();
      expect(cursorPlacement(snapshot: snapshot(enabled: false), fit: fit, remoteSize: desktop), isNull);
      expect(cursorPlacement(snapshot: snapshot(visible: false), fit: fit, remoteSize: desktop), isNull);
      expect(cursorPlacement(snapshot: snapshot(shapeId: 0), fit: fit, remoteSize: desktop), isNull);
      expect(cursorPlacement(snapshot: snapshot(width: 0, height: 0), fit: fit, remoteSize: desktop), isNull);
    });

    test('裁剪帧没覆盖到的桌面位置不画（归一坐标在 source 之外）', () {
      // 这一帧只覆盖桌面右半：桌面左半的光标套上去会跳到画面左边缘，宁可不画。
      final LetterboxFit fit = LetterboxFit(
        contentWidth: 711,
        contentHeight: 400,
        offsetX: 144,
        offsetY: 0,
        source: const SourceFrame(left: 0.5, top: 0, width: 0.5, height: 1),
      );
      expect(
        cursorPlacement(snapshot: snapshot(xNorm: 2500, yNorm: 5000), fit: fit, remoteSize: desktop),
        isNull,
      );
      final Rect? inside = cursorPlacement(
        snapshot: snapshot(xNorm: 7500, yNorm: 5000),
        fit: fit,
        remoteSize: desktop,
      );
      expect(inside, isNotNull);
      expect(inside!.left, closeTo(144 + 355.5, 1.0));
    });

    test('退化为零尺寸 / 零桌面宽时不画，而不是算出 NaN', () {
      expect(
        cursorPlacement(
          snapshot: snapshot(xNorm: 5000, yNorm: 5000),
          fit: const LetterboxFit(contentWidth: 0, contentHeight: 0, offsetX: 0, offsetY: 0),
          remoteSize: desktop,
        ),
        isNull,
      );
      expect(
        cursorPlacement(
          snapshot: snapshot(xNorm: 5000, yNorm: 5000),
          fit: letterboxed(),
          remoteSize: Size.zero,
        ),
        isNull,
      );
    });
  });
}
