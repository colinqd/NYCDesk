import 'dart:math' as math;
import 'dart:ui' show Offset, Size;

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/session/letterbox_fit.dart';

import 'support/session_view_probe.dart';

/// 断言归一化坐标在容差内（协议精度 1/10000，允许 1 个单位舍入）。
void expectNorm(
  ({int xNorm, int yNorm}) actual,
  int expectedX,
  int expectedY, {
  String? reason,
}) {
  expect(actual.xNorm, closeTo(expectedX, 1), reason: '${reason ?? ''} x');
  expect(actual.yNorm, closeTo(expectedY, 1), reason: '${reason ?? ''} y');
}

void main() {
  const Size remote = Size(1920, 1080);

  group('1.2 三档各自的内容矩形（同视口同远端）', () {
    const Size viewport = Size(800, 800);

    test('适应窗口 = contain：整幅放进视口，上下留黑边', () {
      final SessionViewGeometry g = SessionViewGeometry.compute(
        viewport: viewport,
        remoteSize: remote,
      );
      expect(g.mode, SessionZoomMode.fit);
      expect(g.contentSize.width, closeTo(800, 1e-9));
      expect(g.contentSize.height, closeTo(450, 1e-9));
      expect(g.contentOrigin, const Offset(0, 175));
      expect(g.overflows, isFalse);
      expect(g.scrollOffset, Offset.zero);
    });

    test('1:1 = 一物理像素：内容就是远端像素数，溢出且可滚动', () {
      final SessionViewGeometry g = SessionViewGeometry.compute(
        viewport: viewport,
        remoteSize: remote,
        mode: SessionZoomMode.actual,
      );
      expect(g.contentSize, remote);
      expect(g.contentOrigin.dx, closeTo(-560, 1e-9));
      expect(g.contentOrigin.dy, closeTo(-140, 1e-9));
      expect(g.overflowsX, isTrue);
      expect(g.overflowsY, isTrue);
      expect(g.scrollOffset.dx, closeTo(560, 1e-9));
    });

    test('铺满 = cover：盖住视口、裁掉溢出，仍是等比', () {
      final SessionViewGeometry g = SessionViewGeometry.compute(
        viewport: viewport,
        remoteSize: remote,
        mode: SessionZoomMode.fill,
      );
      expect(g.contentSize.height, closeTo(800, 1e-9));
      expect(g.contentSize.width, closeTo(800 * 1920 / 1080, 1e-6));
      expect(g.contentSize.width / g.contentSize.height, closeTo(16 / 9, 1e-9));
      expect(g.contentOrigin.dx, closeTo((800 - 800 * 1920 / 1080) / 2, 1e-6));
      expect(g.contentOrigin.dy, closeTo(0, 1e-9));
      // 盖满视口：中心点的落点仍是正中，而不是被裁掉的那部分。
      expectNorm(g.fit.normalize(const Offset(400, 400)), 5000, 5000);
    });

    test('1:1 在 2x 屏上按物理像素算（逻辑尺寸除以 DPR）', () {
      final SessionViewGeometry g = SessionViewGeometry.compute(
        viewport: viewport,
        remoteSize: remote,
        mode: SessionZoomMode.actual,
        devicePixelRatio: 2,
      );
      expect(g.contentSize, const Size(960, 540));
    });

    test('未知分辨率退回 720p；零尺寸视口不除零、不塌成 NaN', () {
      expect(effectiveRemoteSize(), kDefaultRemoteSize);
      expect(effectiveRemoteSize(width: 0, height: 1080), kDefaultRemoteSize);
      expect(effectiveRemoteSize(width: 2560, height: 1440), const Size(2560, 1440));
      final SessionViewGeometry g = SessionViewGeometry.compute(
        viewport: Size.zero,
        remoteSize: effectiveRemoteSize(),
      );
      expect(g.contentSize, Size.zero);
      expect(g.fit.isEmpty, isTrue);
      expectNorm(g.fit.normalize(const Offset(10, 10)), 0, 0);
    });

    test('系数超出 0.5–4 时被夹住，坏值退回 1.0', () {
      expect(
        SessionViewGeometry.compute(viewport: viewport, remoteSize: remote, zoomFactor: 99)
            .zoomFactor,
        4.0,
      );
      expect(
        SessionViewGeometry.compute(viewport: viewport, remoteSize: remote, zoomFactor: 0.01)
            .zoomFactor,
        kSessionZoomMin,
      );
      expect(
        SessionViewGeometry.compute(viewport: viewport, remoteSize: remote, zoomFactor: double.nan)
            .zoomFactor,
        kSessionZoomDefault,
      );
    });
  });

  group('1.2 1:1 + 滚动偏移的落点', () {
    test('视口点必须减去内容矩形（含滚动偏移）才是归一化值', () {
      final SessionViewGeometry g = SessionViewGeometry.compute(
        viewport: const Size(800, 600),
        remoteSize: remote,
        mode: SessionZoomMode.actual,
        viewAnchor: const Offset(0.375, 0.375),
      );
      // 内容 1920x1080、锚点 0.375 → 左上角在 (-320, -105)，已滚动 (320, 105)。
      expect(g.contentOrigin.dx, closeTo(-320, 1e-9));
      expect(g.contentOrigin.dy, closeTo(-105, 1e-9));
      expect(g.scrollOffset.dx, closeTo(320, 1e-9));
      expect(g.scrollOffset.dy, closeTo(105, 1e-9));
      // 视口左上角看到的是画面 (320/1920, 105/1080) 处；不减滚动偏移会算成 (0,0)。
      expectNorm(g.fit.normalize(Offset.zero), 1667, 972);
      // 视口中心是锚点本身。
      expectNorm(g.fit.normalize(const Offset(400, 300)), 3750, 3750);
    });

    test('中键拖动 240/135 像素 → 锚点 0.375，与上面的几何一致', () {
      final SessionViewGeometry start = SessionViewGeometry.compute(
        viewport: const Size(800, 600),
        remoteSize: remote,
        mode: SessionZoomMode.actual,
      );
      final Offset anchor = start.anchorAfterPan(const Offset(240, 135));
      expect(anchor.dx, closeTo(0.375, 1e-9));
      expect(anchor.dy, closeTo(0.375, 1e-9));
      final SessionViewGeometry dragged = start.withView(zoomFactor: 1, viewAnchor: anchor);
      expect(dragged.contentOrigin.dx, closeTo(-320, 1e-9));
      expect(dragged.contentOrigin.dy, closeTo(-105, 1e-9));
    });

    test('拖到边停在可达边界，回拖立刻生效（没有越界死区）', () {
      final SessionViewGeometry g = SessionViewGeometry.compute(
        viewport: const Size(800, 600),
        remoteSize: remote,
        mode: SessionZoomMode.actual,
      );
      final Offset edge = g.anchorAfterPan(const Offset(5000, 5000));
      // 内容 1920 宽、视口 800 → 锚点下界 400/1920；高同理。
      expect(edge.dx, closeTo(400 / 1920, 1e-9));
      expect(edge.dy, closeTo(300 / 1080, 1e-9));
      final Offset back =
          g.withView(zoomFactor: 1, viewAnchor: edge).anchorAfterPan(const Offset(-10, -10));
      expect(back.dx, closeTo(400 / 1920 + 10 / 1920, 1e-9));
      expect(back.dy, closeTo(300 / 1080 + 10 / 1080, 1e-9));
    });

    test('内容能整幅放下时没有滚动空间，锚点归正 0.5', () {
      final SessionViewGeometry g = SessionViewGeometry.compute(
        viewport: const Size(800, 450),
        remoteSize: remote,
      );
      final Offset anchor = g.withView(zoomFactor: 1, viewAnchor: const Offset(0.9, 0.9))
          .anchorAfterPan(const Offset(-50, -50));
      expect(anchor, kSessionDefaultViewAnchor);
    });
  });

  group('1.4 Ctrl+滚轮：步进与锚点', () {
    test('一格 1.2 倍，方向相反则回退', () {
      expect(nextZoomFactor(1.0, -120), closeTo(1.2, 1e-9));
      expect(nextZoomFactor(1.2, 120), closeTo(1.0, 1e-9));
    });

    test('指数步进：五格放大再五格缩回精确回原值', () {
      double zoom = kSessionZoomDefault;
      for (int i = 0; i < 5; i++) {
        zoom = nextZoomFactor(zoom, -120);
      }
      expect(zoom, closeTo(math.pow(1.2, 5).toDouble(), 1e-9));
      for (int i = 0; i < 5; i++) {
        zoom = nextZoomFactor(zoom, 120);
      }
      expect(zoom, closeTo(kSessionZoomDefault, 1e-9));
    });

    test('夹在 0.5–4，坏增量不改变系数', () {
      expect(nextZoomFactor(4.0, -120), 4.0);
      expect(nextZoomFactor(3.9, -600), 4.0);
      expect(nextZoomFactor(0.5, 120), 0.5);
      expect(nextZoomFactor(0.6, 600), 0.5);
      expect(nextZoomFactor(2.0, 0), 2.0);
      expect(nextZoomFactor(2.0, double.nan), 2.0);
      expect(nextZoomFactor(double.nan, -120), closeTo(1.2, 1e-9));
    });

    test('放大后光标处的远端像素不动', () {
      const Size viewport = Size(800, 450);
      const Offset at = Offset(200, 100);
      final SessionViewGeometry before = SessionViewGeometry.compute(
        viewport: viewport,
        remoteSize: remote,
      );
      final ({int xNorm, int yNorm}) normBefore = before.fit.normalize(at);
      final SessionViewGeometry after = probeZoom(before, at: at, delta: -120);
      expect(after.zoomFactor, closeTo(1.2, 1e-9));
      // 画面确实变大了，否则「锚点不动」是句废话。
      expect(after.contentSize.width, closeTo(960, 1e-6));
      expectNorm(after.fit.normalize(at), normBefore.xNorm, normBefore.yNorm);
    });

    test('同一锚点放大再缩小回到原位（适应窗口，5 格往返）', () {
      const Size viewport = Size(800, 450);
      const Offset at = Offset(620, 380);
      final SessionViewGeometry start = SessionViewGeometry.compute(
        viewport: viewport,
        remoteSize: remote,
      );
      SessionViewGeometry g = start;
      for (int i = 0; i < 5; i++) {
        g = probeZoom(g, at: at, delta: -120);
      }
      // 放大到 1.2^5 时锚点仍在同一个屏幕点。
      expectNorm(
        g.fit.normalize(at),
        start.fit.normalize(at).xNorm,
        start.fit.normalize(at).yNorm,
      );
      for (int i = 0; i < 5; i++) {
        g = probeZoom(g, at: at, delta: 120);
      }
      expect(g.zoomFactor, closeTo(kSessionZoomDefault, 1e-9));
      expect(g.contentRect.left, closeTo(start.contentRect.left, 1e-6));
      expect(g.contentRect.top, closeTo(start.contentRect.top, 1e-6));
      expect(g.viewAnchor.dx, closeTo(0.5, 1e-6));
      expect(g.viewAnchor.dy, closeTo(0.5, 1e-6));
    });

    test('1:1 下放大再缩小同一点也精确回原锚点', () {
      const Size viewport = Size(800, 600);
      const Offset at = Offset(300, 250);
      final SessionViewGeometry start = SessionViewGeometry.compute(
        viewport: viewport,
        remoteSize: remote,
        mode: SessionZoomMode.actual,
      );
      final SessionViewGeometry zoomed = probeZoom(start, at: at, delta: -120);
      final SessionViewGeometry back = probeZoom(zoomed, at: at, delta: 120);
      expect(back.zoomFactor, closeTo(1, 1e-9));
      expect(back.viewAnchor.dx, closeTo(start.viewAnchor.dx, 1e-9));
      expect(back.viewAnchor.dy, closeTo(start.viewAnchor.dy, 1e-9));
      expect(back.contentRect.left, closeTo(start.contentRect.left, 1e-9));
      expect(back.contentRect.top, closeTo(start.contentRect.top, 1e-9));
    });
  });

  group('1.8 远端分辨率变化', () {
    test('只重算基准比例，用户系数与锚点原样保留', () {
      const Size viewport = Size(800, 600);
      const Offset anchor = Offset(0.375, 0.375);
      final SessionViewGeometry before = SessionViewGeometry.compute(
        viewport: viewport,
        remoteSize: remote,
        mode: SessionZoomMode.actual,
        zoomFactor: 2,
        viewAnchor: anchor,
      );
      expect(before.contentSize, const Size(3840, 2160));
      final SessionViewGeometry after = SessionViewGeometry.compute(
        viewport: viewport,
        remoteSize: const Size(2560, 1440),
        mode: SessionZoomMode.actual,
        zoomFactor: 2,
        viewAnchor: anchor,
      );
      expect(after.zoomFactor, 2);
      expect(after.contentSize, const Size(5120, 2880));
      expect(
        after.contentSize.width / after.contentSize.height,
        closeTo(2560 / 1440, 1e-9),
        reason: '换分辨率后比例必须来自新分辨率，不能残留旧值',
      );
      // 视口中心看到的仍是画面 37.5% 处：用户视角不跳。
      expect((400 - after.contentOrigin.dx) / after.contentSize.width, closeTo(0.375, 1e-9));
      expect((300 - after.contentOrigin.dy) / after.contentSize.height, closeTo(0.375, 1e-9));
      // 落点跟着新几何走：视口中心仍是锚点处（37.5%），不是旧几何算出的位置。
      expectNorm(after.fit.normalize(const Offset(400, 300)), 3750, 3750);
    });

    test('适应窗口下换分辨率：黑边按新比例重算，落点立即正确', () {
      const Size viewport = Size(800, 480);
      // 1024x768（4:3）→ 内容 640x480，左右各 80 黑边。
      final SessionViewGeometry before = SessionViewGeometry.compute(
        viewport: viewport,
        remoteSize: const Size(1024, 768),
      );
      expect(before.contentSize, const Size(640, 480));
      expect(before.contentOrigin.dx, closeTo(80, 1e-9));
      // 换成 16:9 → 内容 800x450，上下各 15 黑边，旧的黑边宽度必须消失。
      final SessionViewGeometry after = SessionViewGeometry.compute(
        viewport: viewport,
        remoteSize: remote,
      );
      expect(after.contentSize, const Size(800, 450));
      expect(after.contentOrigin.dx, closeTo(0, 1e-9));
      expect(after.contentOrigin.dy, closeTo(15, 1e-9));
      expectNorm(after.fit.normalize(Offset(after.contentOrigin.dx, after.contentOrigin.dy)), 0, 0);
    });
  });
}
