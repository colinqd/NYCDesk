import 'dart:math' as math;
import 'dart:ui' show Offset;

import 'package:flutter/foundation.dart' show visibleForTesting;

/// 远端画面在可视区域里的**实际内容矩形**（letterbox 之后，不含黑边）。
///
/// 为什么需要单独一个类：坐标归一化必须相对「画面内容」而不是「控件盒」。
/// 拉伸填满时两者恰好重合，一旦保持宽高比就会出现黑边——此时按控件盒归一化，
/// 点击落点会整体偏移一段黑边的宽度，离中心越远误差越大（四角最明显）。
/// 把这段换算隔离出来，才能用纯 Dart 单测把边界（0/中心/1、极端窄、零尺寸）
/// 全部钉死，而不是靠「跑起来看着差不多」。
class LetterboxFit {
  const LetterboxFit({
    required this.contentWidth,
    required this.contentHeight,
    required this.offsetX,
    required this.offsetY,
  });

  /// 在 [boxWidth] × [boxHeight] 的可视区内，按远端画面的 [aspectRatio]
  /// （宽 / 高，例如 16:9 ≈ 1.7778）做 `BoxFit.contain` 适配。
  ///
  /// 比例非法（NaN / 0 / 负数）时退化为「填满可视区」：宁可轻微变形，
  /// 也不能因为一个坏参数让画面塌成 0 尺寸（那种界面看起来像崩了）。
  factory LetterboxFit.contain({
    required double boxWidth,
    required double boxHeight,
    required double aspectRatio,
  }) {
    final double w = boxWidth.isFinite && boxWidth > 0 ? boxWidth : 0;
    final double h = boxHeight.isFinite && boxHeight > 0 ? boxHeight : 0;
    if (w <= 0 || h <= 0) {
      return const LetterboxFit(
        contentWidth: 0,
        contentHeight: 0,
        offsetX: 0,
        offsetY: 0,
      );
    }
    if (!aspectRatio.isFinite || aspectRatio <= 0) {
      return LetterboxFit(
        contentWidth: w,
        contentHeight: h,
        offsetX: 0,
        offsetY: 0,
      );
    }
    final double boxAspect = w / h;
    if (boxAspect > aspectRatio) {
      // 可视区更宽 → 高度顶满，左右留黑边。
      final double contentWidth = h * aspectRatio;
      return LetterboxFit(
        contentWidth: contentWidth,
        contentHeight: h,
        offsetX: (w - contentWidth) / 2,
        offsetY: 0,
      );
    }
    // 可视区更高（或相等）→ 宽度顶满，上下留黑边。
    final double contentHeight = w / aspectRatio;
    return LetterboxFit(
      contentWidth: w,
      contentHeight: contentHeight,
      offsetX: 0,
      offsetY: (h - contentHeight) / 2,
    );
  }

  final double contentWidth;
  final double contentHeight;
  final double offsetX;
  final double offsetY;

  bool get isEmpty => contentWidth <= 0 || contentHeight <= 0;

  /// 把控件盒内的本地坐标换算成 0..10000 的归一化坐标。
  ///
  /// 落在黑边里的点击**夹到边界**而不是丢弃：用户在黑边上点击通常是想点
  /// 「画面最边上那个东西」，夹到边缘比毫无反应更符合预期（也避免出现
  /// 「点了没反应」的负面体验）。超出 0..10000 会被夹住，不会传出非法值。
  ({int xNorm, int yNorm}) normalize(Offset local) {
    if (isEmpty) {
      return (xNorm: 0, yNorm: 0);
    }
    final double u = (local.dx - offsetX) / contentWidth;
    final double v = (local.dy - offsetY) / contentHeight;
    return (
      xNorm: _toNorm(u),
      yNorm: _toNorm(v),
    );
  }

  /// 归一化坐标反算回控件盒内的本地坐标（画准星、光标叠加层要用）。
  Offset denormalize({required int xNorm, required int yNorm}) {
    final double u = xNorm.clamp(0, 10000) / 10000.0;
    final double v = yNorm.clamp(0, 10000) / 10000.0;
    return Offset(
      offsetX + u * contentWidth,
      offsetY + v * contentHeight,
    );
  }

  static int _toNorm(double ratio) {
    // NaN 会穿过 clamp（NaN 的比较全是 false），先拦掉再夹。
    if (ratio.isNaN) {
      return 0;
    }
    return (ratio.clamp(0.0, 1.0) * 10000).round().clamp(0, 10000);
  }
}

/// 远端画面宽高比：优先用真实分辨率，缺失或非法时退回 16:9。
///
/// 退回到「猜」是刻意的：没有分辨率时只能猜，但猜错只影响黑边宽窄（画面
/// 依旧等比、依旧不变形），不影响点击落点的正确性——坐标是相对内容矩形算的。
const double kDefaultRemoteAspect = 16 / 9;

double remoteAspectRatio({int? width, int? height}) {
  final int? w = width;
  final int? h = height;
  if (w == null || h == null || w <= 0 || h <= 0) {
    return kDefaultRemoteAspect;
  }
  return w / h;
}

/// 把「期望的远端宽高」夹到协议允许的 u16 范围，顺带校验是否可信。
///
/// 用于构造 `session.start`：太大（> 65535）在协议里根本放不下，太小（< 1）
/// 没有意义。返回 null 表示「不该声明」，由调用方走省略分支。
@visibleForTesting
({int width, int height})? clampRemoteSize(int width, int height) {
  if (width < 1 || height < 1) {
    return null;
  }
  return (
    width: math.min(width, 65535),
    height: math.min(height, 65535),
  );
}
