import 'dart:ui' show Offset, Size;

import 'package:nycdesk_desktop_ui/src/session/letterbox_fit.dart';

/// 测试共用的几何探针：期望值一律由**纯函数**算出来（同一个实现，两条路径
/// 互相印证），而不是「跑一遍看着差不多」。两个测试文件共用这一份口径，
/// 免得各写一套换算、改了一处忘了另一处。
SessionViewGeometry probe({
  required Size viewport,
  required Size remote,
  SessionZoomMode mode = SessionZoomMode.fit,
  double zoom = kSessionZoomDefault,
  Offset anchor = kSessionDefaultViewAnchor,
}) =>
    SessionViewGeometry.compute(
      viewport: viewport,
      remoteSize: remote,
      mode: mode,
      zoomFactor: zoom,
      viewAnchor: anchor,
    );

/// 给定「视口尺寸 + 远端尺寸 + 档位/系数/锚点 + 视口内点击点」，算出归一化落点。
({int xNorm, int yNorm}) probeNorm({
  required Size viewport,
  required Size remote,
  required Offset at,
  SessionZoomMode mode = SessionZoomMode.fit,
  double zoom = kSessionZoomDefault,
  Offset anchor = kSessionDefaultViewAnchor,
}) =>
    probe(
      viewport: viewport,
      remote: remote,
      mode: mode,
      zoom: zoom,
      anchor: anchor,
    ).fit.normalize(at);

/// 纯函数版的「Ctrl+滚轮一格」：返回滚动后的几何（锚点按 [at] 保持）。
///
/// widget 测试用它算期望矩形，纯几何测试用它做往返验证，两条路径同一个换算。
SessionViewGeometry probeZoom(
  SessionViewGeometry from, {
  required Offset at,
  required double delta,
}) {
  final double next = nextZoomFactor(from.zoomFactor, delta);
  return from.withView(
    zoomFactor: next,
    viewAnchor: from.anchorForZoom(at: at, nextZoomFactor: next),
  );
}
