import 'dart:math' as math;
import 'dart:ui' show Offset, Rect, Size;

import 'package:flutter/foundation.dart' show visibleForTesting;

/// 远端画面在可视区域里的**实际内容矩形**（letterbox 之后，不含黑边）。
///
/// 为什么需要单独一个类：坐标归一化必须相对「画面内容」而不是「控件盒」。
/// 拉伸填满时两者恰好重合，一旦保持宽高比就会出现黑边——此时按控件盒归一化，
/// 点击落点会整体偏移一段黑边的宽度，离中心越远误差越大（四角最明显）。
/// 把这段换算隔离出来，才能用纯 Dart 单测把边界（0/中心/1、极端窄、零尺寸）
/// 全部钉死，而不是靠「跑起来看着差不多」。
/// 当前帧覆盖桌面上的哪一块（归一化 0..1，相对被控端的采集帧）。
///
/// 为什么主控端需要它：被控端按可视区裁剪之后（schema_rev 22），手里的帧只代表桌面
/// 的一小块。触摸点先落到帧上、再落到桌面 —— 少了这一层，放大后的点击会整体偏一段
/// 裁剪偏移，而偏多少取决于裁在哪儿，看起来毫无规律。
class SourceFrame {
  const SourceFrame({
    required this.left,
    required this.top,
    required this.width,
    required this.height,
  });

  /// 整帧（没有裁剪）：改之前的唯一形态。
  static const SourceFrame full = SourceFrame(left: 0, top: 0, width: 1, height: 1);

  final double left;
  final double top;
  final double width;
  final double height;

  bool get isFull => left == 0 && top == 0 && width == 1 && height == 1;

  /// 帧内比例 u/v（0..1）→ 桌面归一比例（夹到 0..1）。
  (double, double) toDesktop(double u, double v) {
    final double du = u.isNaN ? 0 : u.clamp(0.0, 1.0);
    final double dv = v.isNaN ? 0 : v.clamp(0.0, 1.0);
    return (
      (left + du * width).clamp(0.0, 1.0),
      (top + dv * height).clamp(0.0, 1.0),
    );
  }

  /// 桌面归一比例 → 帧内比例（[toDesktop] 的反解，画光标叠加层要用）。
  (double, double) toFrame(double xRatio, double yRatio) {
    final double u = width > 0 ? (xRatio - left) / width : 0;
    final double v = height > 0 ? (yRatio - top) / height : 0;
    return (
      u.isNaN ? 0.0 : u.clamp(0.0, 1.0),
      v.isNaN ? 0.0 : v.clamp(0.0, 1.0),
    );
  }

  /// 由被控端回报的裁剪窗口还原（crop / source，像素）；退化输入回整帧。
  factory SourceFrame.fromCrop({
    required int sourceWidth,
    required int sourceHeight,
    required int cropX,
    required int cropY,
    required int cropWidth,
    required int cropHeight,
  }) {
    if (sourceWidth <= 0 || sourceHeight <= 0 || cropWidth <= 0 || cropHeight <= 0) {
      return full;
    }
    final double left = cropX / sourceWidth;
    final double top = cropY / sourceHeight;
    final double width = cropWidth / sourceWidth;
    final double height = cropHeight / sourceHeight;
    if (left < 0 || top < 0 || left + width > 1.0001 || top + height > 1.0001) {
      return full;
    }
    return SourceFrame(left: left, top: top, width: width, height: height);
  }
}

class LetterboxFit {
  const LetterboxFit({
    required this.contentWidth,
    required this.contentHeight,
    required this.offsetX,
    required this.offsetY,
    this.source = SourceFrame.full,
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

  /// 这一帧覆盖桌面上的哪一块（schema_rev 22 裁剪之后不再是整屏）。
  ///
  /// 归一化出口只有 [normalize] 一个，把它拆成"先算帧内比例、再套 source"两步，就一定会有
  /// 调用点漏掉第二步 —— 漏掉的表现是"裁剪后点击偏到左上角"，而本端自测看不出来。
  final SourceFrame source;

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
    // 先落到**帧内** 0..1，再经 source 换成桌面 0..1。夹紧在 SourceFrame.toDesktop 里做：
    // 黑边里的点击要落到桌面边缘，不能因为 source 有偏移就落到别处去。
    final (double desktopU, double desktopV) = source.toDesktop(u, v);
    return (
      xNorm: _toNorm(desktopU),
      yNorm: _toNorm(desktopV),
    );
  }

  /// 归一化坐标反算回控件盒内的本地坐标（画准星、光标叠加层要用）。
  Offset denormalize({required int xNorm, required int yNorm}) {
    final double desktopU = xNorm.clamp(0, 10000) / 10000.0;
    final double desktopV = yNorm.clamp(0, 10000) / 10000.0;
    final (double u, double v) = source.toFrame(desktopU, desktopV);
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

/// 远端像素尺寸：帧尺寸还没到（或非法）时按 720p 估。
///
/// 只影响「1:1 时内容多大」和黑边宽窄：坐标始终相对内容矩形换算，
/// 所以猜错分辨率不会让落点偏（只是画面可能被缩放到另一个大小）。
const Size kDefaultRemoteSize = Size(1280, 720);

Size effectiveRemoteSize({int? width, int? height}) {
  final int? w = width;
  final int? h = height;
  if (w == null || h == null || w <= 0 || h <= 0) {
    return kDefaultRemoteSize;
  }
  return Size(w.toDouble(), h.toDouble());
}

/// 缩放档位：只决定**基准比例**，用户的缩放系数叠加在它上面（见 [SessionViewGeometry]）。
///
/// 三档都保持宽高比。铺满用 cover（裁切）而不是拉伸：变形会让同一归一化值对应
/// 两个方向不同的像素距离，落点数学当场失效，画面也没法看。
enum SessionZoomMode {
  /// 适应窗口：整幅画面放进视口（contain），比例不符时留黑边。
  fit,

  /// 1:1 原始像素：远端一个像素落在屏幕一个物理像素上，超出视口时可平移。
  actual,

  /// 铺满：等比放大到盖住视口（cover），超出部分裁掉，不留黑边。
  fill,
}

/// 用户缩放系数的范围。上限 4 是肉眼还认得出内容的极限；下限 0.5 留给
/// 「想在视口里同时看两块屏」这类场景，再小就只是缩略图。
const double kSessionZoomMin = 0.5;
const double kSessionZoomMax = 4.0;
const double kSessionZoomDefault = 1.0;

/// 一个标准滚轮刻度（Flutter 在 Windows 上一格 100–120；触控板更小且连续）。
const double kSessionZoomNotch = 120.0;

/// 一格滚轮 = 1.2 倍。
const double kSessionZoomStepPerNotch = 1.2;

/// 默认视口锚点：画面正中（与「内容能整幅放下时居中」一致）。
const Offset kSessionDefaultViewAnchor = Offset(0.5, 0.5);

/// Ctrl+滚轮：把一次滚动增量换成下一个缩放系数。
///
/// 用指数而不是加法，是因为 0.5–4 是个宽区间：加法在 4.0 附近一格就顶到上限、
/// 在 0.5 附近一格等于翻倍，手感完全不对称；指数让每一格的**倍数**一致，
/// 放大五格再缩小五格能精确回到原值。
double nextZoomFactor(double current, double scrollDelta) {
  final double base = current.isFinite && current > 0 ? current : kSessionZoomDefault;
  if (!scrollDelta.isFinite || scrollDelta == 0) {
    return base.clamp(kSessionZoomMin, kSessionZoomMax).toDouble();
  }
  final double steps = -scrollDelta / kSessionZoomNotch;
  return (base * math.pow(kSessionZoomStepPerNotch, steps))
      .toDouble()
      .clamp(kSessionZoomMin, kSessionZoomMax)
      .toDouble();
}

/// 视口里「画面内容矩形」的唯一换算处：档位给基准比例、系数给用户倍数、
/// 溢出后的平移给锚点，三者合成一个 [LetterboxFit] 交给渲染与落点共用。
///
/// 为什么要有这一层而不是在 widget 里就地算：
///   * 渲染、落点、缩放锚点必须用**同一份**几何。三处各算一次，任何一处规则不同
///     （夹边界、居中、除以 DPR）就会出现「看着对、点偏一格」，而且只有真机才看得出来；
///   * 它是纯值对象，单测可以用「视口 + 内容矩形 + 点击点」直接算期望值，
///     不必从 widget 树里量浮点数。
///
/// 单轴规则只有两条，其余都是它的推论：
///   1. 内容能整幅放进视口 → 恒居中（此时「滚动位置」没有意义）；
///   2. 内容溢出 → 位置由 [viewAnchor]（视口中心对应的内容比例）决定，
///      再夹到「内容恰好盖住视口」的范围内，绝不露出缝隙。
class SessionViewGeometry {
  const SessionViewGeometry._({
    required this.viewport,
    required this.remoteSize,
    required this.mode,
    required this.zoomFactor,
    required this.devicePixelRatio,
    required this.viewAnchor,
    required this.contentSize,
    required this.contentOrigin,
    this.source = SourceFrame.full,
  });

  /// 按当前视口、远端分辨率、档位、系数与锚点算出内容矩形。
  ///
  /// [devicePixelRatio] 只影响「1:1」：远端一个像素要落到屏幕一个**物理**像素，
  /// 而 Flutter 的尺寸是逻辑像素，2x 屏上不除 DPR 就等于把 1:1 做成了 2 倍放大。
  factory SessionViewGeometry.compute({
    required Size viewport,
    required Size remoteSize,
    SessionZoomMode mode = SessionZoomMode.fit,
    double zoomFactor = kSessionZoomDefault,
    Offset viewAnchor = kSessionDefaultViewAnchor,
    double devicePixelRatio = 1.0,
    // 这一帧覆盖桌面上的哪一块（schema_rev 22 裁剪之后不再是整屏）。缺省整帧 =
    // 改之前的行为，既有调用点一个都不用改。
    SourceFrame source = SourceFrame.full,
  }) {
    final Size remote =
        remoteSize.width > 0 && remoteSize.height > 0 && remoteSize.width.isFinite && remoteSize.height.isFinite
            ? remoteSize
            : kDefaultRemoteSize;
    final double vw = viewport.width.isFinite && viewport.width > 0 ? viewport.width : 0;
    final double vh = viewport.height.isFinite && viewport.height > 0 ? viewport.height : 0;
    final double dpr = devicePixelRatio.isFinite && devicePixelRatio > 0 ? devicePixelRatio : 1.0;
    final double zoom = zoomFactor.isFinite && zoomFactor > 0
        ? zoomFactor.clamp(kSessionZoomMin, kSessionZoomMax).toDouble()
        : kSessionZoomDefault;
    final double baseScale = switch (mode) {
      SessionZoomMode.fit => math.min(vw / remote.width, vh / remote.height),
      SessionZoomMode.fill => math.max(vw / remote.width, vh / remote.height),
      SessionZoomMode.actual => 1 / dpr,
    };
    final Size content = Size(
      remote.width * baseScale * zoom,
      remote.height * baseScale * zoom,
    );
    return SessionViewGeometry._(
      viewport: Size(vw, vh),
      remoteSize: remote,
      mode: mode,
      zoomFactor: zoom,
      devicePixelRatio: dpr,
      viewAnchor: viewAnchor,
      contentSize: content,
      contentOrigin: Offset(
        _axisOrigin(viewport: vw, content: content.width, anchor: viewAnchor.dx),
        _axisOrigin(viewport: vh, content: content.height, anchor: viewAnchor.dy),
      ),
      source: source,
    );
  }

  final Size viewport;
  final Size remoteSize;
  final SessionZoomMode mode;
  final double zoomFactor;
  final double devicePixelRatio;

  /// 视口中心对应的内容比例（0..1）。只在有溢出时起作用，见类注释。
  final Offset viewAnchor;

  final Size contentSize;

  /// 内容左上角在**视口坐标**里的位置；溢出或裁切时为负（内容被推到视口外）。
  final Offset contentOrigin;

  /// 内容矩形（视口坐标）：渲染位置与落点换算都以它为准。
  Rect get contentRect => contentOrigin & contentSize;

  /// 这一帧覆盖桌面上的哪一块（归一化）。裁剪模式之外恒为整帧。
  final SourceFrame source;

  LetterboxFit get fit => LetterboxFit(
        contentWidth: contentSize.width,
        contentHeight: contentSize.height,
        offsetX: contentOrigin.dx,
        offsetY: contentOrigin.dy,
        source: source,
      );

  /// 沿用本对象的其余输入，只换系数与锚点重算一份。
  ///
  /// 手势回调（滚轮/中键拖动）在一个帧周期里可能连着触发多次，闭包手里的几何
  /// 是上一帧的；每步都用「State 里的系数 + 锚点」重建，位移和锚点才不会丢。
  SessionViewGeometry withView({
    required double zoomFactor,
    required Offset viewAnchor,
  }) =>
      SessionViewGeometry.compute(
        viewport: viewport,
        remoteSize: remoteSize,
        mode: mode,
        zoomFactor: zoomFactor,
        viewAnchor: viewAnchor,
        devicePixelRatio: devicePixelRatio,
        // source 必须跟着走：换缩放系数不该把"这一帧是桌面哪一块"丢掉，
        // 丢掉了裁剪模式下每一次滚轮缩放都会让落点整体偏一段裁剪偏移。
        source: source,
      );

  bool get overflowsX => contentSize.width > viewport.width + _kOverflowEpsilon;

  bool get overflowsY => contentSize.height > viewport.height + _kOverflowEpsilon;

  bool get overflows => overflowsX || overflowsY;

  /// 已滚动的距离：内容左上角越过视口左上角的像素数（居中时为 0）。
  ///
  /// 落点换算里「减去滚动偏移」就是这一步——内容矩形本身已经带着它，
  /// 所以不要在外面再减一次（那会重复扣除，点得越远偏得越多）。
  Offset get scrollOffset => Offset(
        math.max(0, -contentOrigin.dx),
        math.max(0, -contentOrigin.dy),
      );

  /// 以视口内 [at] 为锚点换到 [nextZoomFactor] 后应有的 [viewAnchor]。
  ///
  /// 目标：缩放前后 [at] 处的远端像素不动。新内容左上角 = at - 比例*新内容尺寸，
  /// 于是锚点 = 比例 + (视口中心 - at) / 新内容尺寸。
  /// 内容缩到能整幅放下时位置恒居中，锚点归正 0.5（否则会在下次放大时把
  /// 「其实居中」的画面按一个偏掉的比例摆位，看到的就是跳一下）。
  Offset anchorForZoom({required Offset at, required double nextZoomFactor}) {
    final SessionViewGeometry next = SessionViewGeometry.compute(
      viewport: viewport,
      remoteSize: remoteSize,
      mode: mode,
      zoomFactor: nextZoomFactor,
      viewAnchor: viewAnchor,
      devicePixelRatio: devicePixelRatio,
    );
    return Offset(
      _anchorToward(
        viewportExtent: viewport.width,
        nextContentExtent: next.contentSize.width,
        contentRatio: contentSize.width > 0 ? (at.dx - contentOrigin.dx) / contentSize.width : null,
        at: at.dx,
      ),
      _anchorToward(
        viewportExtent: viewport.height,
        nextContentExtent: next.contentSize.height,
        contentRatio: contentSize.height > 0 ? (at.dy - contentOrigin.dy) / contentSize.height : null,
        at: at.dy,
      ),
    );
  }

  /// 中键拖动 [delta] 后应有的 [viewAnchor]：内容跟着光标走。
  ///
  /// 拖到边就停在可达范围的边界上，不继续累积越界的比例——否则回拖时
  /// 前一段距离全在「还债」，画面像粘住了。
  Offset anchorAfterPan(Offset delta) => Offset(
        _anchorAfterDrag(
          viewportExtent: viewport.width,
          contentExtent: contentSize.width,
          anchor: viewAnchor.dx,
          delta: delta.dx,
        ),
        _anchorAfterDrag(
          viewportExtent: viewport.height,
          contentExtent: contentSize.height,
          anchor: viewAnchor.dy,
          delta: delta.dy,
        ),
      );

  static const double _kOverflowEpsilon = 0.5;

  static double _axisOrigin({
    required double viewport,
    required double content,
    required double anchor,
  }) {
    if (content <= viewport) {
      return content > 0 ? (viewport - content) / 2 : 0;
    }
    final double a = anchor.isFinite ? anchor.clamp(0.0, 1.0).toDouble() : 0.5;
    return (viewport / 2 - a * content).clamp(viewport - content, 0.0).toDouble();
  }

  /// 单轴可达区间：溢出时只有 [v/2c, 1-v/2c] 能让内容恰好盖住视口。
  static ({double min, double max}) _anchorRange({
    required double viewport,
    required double content,
  }) {
    if (content <= 0 || content <= viewport) {
      return (min: 0.0, max: 1.0);
    }
    final double edge = (viewport / 2 / content).clamp(0.0, 0.5).toDouble();
    return (min: edge, max: 1 - edge);
  }

  static double _anchorToward({
    required double viewportExtent,
    required double nextContentExtent,
    required double? contentRatio,
    required double at,
  }) {
    if (nextContentExtent <= 0 || contentRatio == null || !contentRatio.isFinite) {
      return 0.5;
    }
    if (nextContentExtent <= viewportExtent) {
      return 0.5;
    }
    final ({double min, double max}) range = _anchorRange(
      viewport: viewportExtent,
      content: nextContentExtent,
    );
    final double anchor = contentRatio + (viewportExtent / 2 - at) / nextContentExtent;
    return anchor.clamp(range.min, range.max).toDouble();
  }

  static double _anchorAfterDrag({
    required double viewportExtent,
    required double contentExtent,
    required double anchor,
    required double delta,
  }) {
    if (contentExtent <= 0 || contentExtent <= viewportExtent) {
      return 0.5;
    }
    if (!delta.isFinite) {
      return anchor;
    }
    final ({double min, double max}) range = _anchorRange(
      viewport: viewportExtent,
      content: contentExtent,
    );
    return (anchor - delta / contentExtent).clamp(range.min, range.max).toDouble();
  }
}
