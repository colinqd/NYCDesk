import 'dart:async';
import 'dart:typed_data';
import 'dart:ui' as ui;

import 'package:flutter/material.dart';

import 'letterbox_fit.dart';

/// 一条光标快照（来自 FFI 的 `nycdesk_cursor_state`）。
///
/// 为什么是快照而不是事件：光标是 60 Hz 的连续状态，「最新一条覆盖上一条」本来就是它的
/// 语义（docs/session-channels.md §2.1 的单槽）。事件回调会把 Dart 侧的异步派发压垮，
/// 而快照只要在重绘前读一次就够。
@immutable
class CursorSnapshot {
  const CursorSnapshot({
    required this.enabled,
    required this.visible,
    required this.xNorm,
    required this.yNorm,
    required this.shapeId,
    required this.transformVersion,
    required this.displayId,
    required this.width,
    required this.height,
    required this.hotspotX,
    required this.hotspotY,
    required this.revision,
  });

  /// 本地合成是否生效（被控端 `cursor_baked=false`）。false 时一个像素都不许画。
  final bool enabled;

  /// 这一条要不要画（隐藏 / 形状没到 / 烘焙着 都是 false）。
  final bool visible;
  final int xNorm;
  final int yNorm;
  final int shapeId;
  final int transformVersion;
  final int displayId;

  /// 位图尺寸（桌面物理像素）。
  final int width;
  final int height;

  /// 热点（桌面物理像素，左上为原点）：位图的 (0,0) 不是点击点，别拿左上角对准坐标。
  final int hotspotX;
  final int hotspotY;

  /// 单调计数：变了就重绘（不必逐字段比较浮点）。
  final int revision;

  /// 不画的方式只有一种：整块层不显示。
  bool get drawable => enabled && visible && shapeId != 0 && width > 0 && height > 0;
}

/// 光标位图（BGRA → `ui.Image` 一次）。按 shape_id 复用，形状真的变了才重建。
class CursorSprite {
  CursorSprite(this.shapeId, this.image, this.hotspotX, this.hotspotY, this.pixelWidth,
      this.pixelHeight);

  final int shapeId;
  final ui.Image image;
  final int hotspotX;
  final int hotspotY;
  final int pixelWidth;
  final int pixelHeight;

  void dispose() => image.dispose();

  /// BGRA（行优先，width*height*4）→ 位图。长度不符直接回 null（坏包不许拿来画）。
  static Future<CursorSprite?> decode({
    required int shapeId,
    required int width,
    required int height,
    required int hotspotX,
    required int hotspotY,
    required Uint8List bgra,
  }) async {
    if (width <= 0 || height <= 0 || bgra.length != width * height * 4) {
      return null;
    }
    final rgba = Uint8List(width * height * 4);
    for (var i = 0; i < width * height; i++) {
      final b = i * 4;
      rgba[b] = bgra[b + 2]; // R
      rgba[b + 1] = bgra[b + 1]; // G
      rgba[b + 2] = bgra[b]; // B
      rgba[b + 3] = bgra[b + 3]; // A
    }
    final completer = Completer<ui.Image>();
    ui.decodeImageFromPixels(rgba, width, height, ui.PixelFormat.rgba8888, completer.complete);
    return CursorSprite(shapeId, await completer.future, hotspotX, hotspotY, width, height);
  }
}

/// 光标该画在哪儿：`null` = 这一帧不画。
///
/// 判据与主控端 Android 的 `CursorChannel.placement()` 逐条对应（两端的 UI 实现不同，
/// 但"画不画、画在哪"必须一样）：
///   1. 通道没启用 / 这一条不可画 → 不画；
///   2. 归一坐标落在这一帧覆盖的桌面范围之外（letterbox / 裁剪帧没覆盖到的那块）→ 不画；
///   3. 落点必须仍在内容矩形内（画面被缩放/平移推到视口外时，指针也跟着不画）。
///
/// 注意此处**不**比较 `transform_version`：桌面壳没有旋转/坐标系切换，`geometry.fit`
/// 每次 build 都跟着当前帧重建，旧几何的坐标一进到这里就已经按新几何换算了
/// （桌子端与 Android 的差别就在这里，那边的档位由 `placement()` 的入参显式挡）。
Rect? cursorPlacement({
  required CursorSnapshot snapshot,
  required LetterboxFit fit,
  required Size remoteSize,
}) {
  if (!snapshot.drawable || fit.isEmpty) {
    return null;
  }
  // 位图是**桌面物理像素**口径：缩放 = 控件里内容的宽 ÷ 桌面的宽。
  final double desktopWidth = remoteSize.width > 0 ? remoteSize.width : 0;
  if (desktopWidth <= 0) {
    return null;
  }
  final double scale = fit.contentWidth / desktopWidth;

  final double u = snapshot.xNorm.clamp(0, 10000) / 10000.0;
  final double v = snapshot.yNorm.clamp(0, 10000) / 10000.0;
  final double s1 = fit.source.left + fit.source.width;
  final double t1 = fit.source.top + fit.source.height;
  if (u < fit.source.left || u > s1 || v < fit.source.top || v > t1) {
    return null;
  }
  final Offset point = fit.denormalize(xNorm: snapshot.xNorm, yNorm: snapshot.yNorm);
  // 内容矩形在这里现算：LetterboxFit 只有四个尺寸字段（它的 Rect 在 SessionViewGeometry 上）。
  // 用 0.5 px 外扩判断「在内容区里」：Rect.contains 不含右/下边界，画面的两个角
  // （xNorm/yNorm = 10000）正好落在边界上，不扩就永远画不出来。
  final Rect content =
      Rect.fromLTWH(fit.offsetX, fit.offsetY, fit.contentWidth, fit.contentHeight);
  if (!content.inflate(0.5).contains(point)) {
    // 内容被推出视口时，指针已经在内容区之外——那说明这一拍的几何与它不对应。
    return null;
  }
  final double left = point.dx - snapshot.hotspotX * scale;
  final double top = point.dy - snapshot.hotspotY * scale;
  return Rect.fromLTWH(
    left,
    top,
    snapshot.width * scale,
    snapshot.height * scale,
  );
}

/// 叠在画面上的本地合成光标（桌面壳）。
///
/// 为什么用 `CustomPaint` 而不是 `Image` 组件：这一层每 16 ms 换一次位置，
/// 走 `Image` 会在 widget 树里制造每帧一次的重建；一个 painter 只重绘一次 canvas。
class RemoteCursorLayer extends StatelessWidget {
  const RemoteCursorLayer({super.key, required this.sprite, required this.rect});

  final CursorSprite? sprite;
  final Rect rect;

  @override
  Widget build(BuildContext context) {
    final CursorSprite? current = sprite;
    if (current == null) {
      return const SizedBox.shrink();
    }
    return IgnorePointer(
      child: CustomPaint(
        painter: _CursorPainter(sprite: current, rect: rect),
        size: Size.infinite,
      ),
    );
  }
}

class _CursorPainter extends CustomPainter {
  _CursorPainter({required this.sprite, required this.rect});

  final CursorSprite sprite;
  final Rect rect;

  @override
  void paint(Canvas canvas, Size size) {
    canvas.drawImageRect(
      sprite.image,
      Rect.fromLTWH(0, 0, sprite.pixelWidth.toDouble(),
          sprite.pixelHeight.toDouble()),
      rect,
      Paint()..filterQuality = FilterQuality.low,
    );
  }

  @override
  bool shouldRepaint(_CursorPainter oldDelegate) =>
      oldDelegate.rect != rect || oldDelegate.sprite.shapeId != sprite.shapeId;
}
