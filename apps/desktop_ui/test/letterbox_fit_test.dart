import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/session/letterbox_fit.dart';

/// 断言归一化坐标在容差内（协议精度是 1/10000，允许 1 个单位舍入误差）。
void expectNorm(
  ({int xNorm, int yNorm}) actual,
  int expectedX,
  int expectedY, {
  int tol = 1,
  String? reason,
}) {
  expect(
    (actual.xNorm - expectedX).abs() <= tol,
    isTrue,
    reason: '${reason ?? ''} x: 期望 $expectedX，实际 ${actual.xNorm}',
  );
  expect(
    (actual.yNorm - expectedY).abs() <= tol,
    isTrue,
    reason: '${reason ?? ''} y: 期望 $expectedY，实际 ${actual.yNorm}',
  );
}

void main() {
  group('LetterboxFit.contain 几何', () {
    test('可视区比画面更宽时左右留黑边，高度顶满', () {
      // 1000x400 的盒子放 16:9 画面：4:1 比 16:9 宽，所以左右带黑边。
      final LetterboxFit fit = LetterboxFit.contain(
        boxWidth: 1000,
        boxHeight: 400,
        aspectRatio: 16 / 9,
      );
      expect(fit.contentHeight, 400);
      expect(fit.contentWidth, closeTo(400 * 16 / 9, 1e-9));
      expect(fit.offsetY, 0);
      expect(fit.offsetX, closeTo((1000 - 400 * 16 / 9) / 2, 1e-9));
    });

    test('可视区比画面更高时上下留黑边，宽度顶满', () {
      final LetterboxFit fit = LetterboxFit.contain(
        boxWidth: 800,
        boxHeight: 800,
        aspectRatio: 16 / 9,
      );
      expect(fit.contentWidth, 800);
      expect(fit.contentHeight, closeTo(800 * 9 / 16, 1e-9));
      expect(fit.offsetX, 0);
      expect(fit.offsetY, closeTo((800 - 800 * 9 / 16) / 2, 1e-9));
    });

    test('比例恰好相等时无黑边', () {
      final LetterboxFit fit = LetterboxFit.contain(
        boxWidth: 1600,
        boxHeight: 900,
        aspectRatio: 16 / 9,
      );
      expect(fit.offsetX, closeTo(0, 1e-9));
      expect(fit.offsetY, closeTo(0, 1e-9));
      expect(fit.contentWidth, closeTo(1600, 1e-9));
      expect(fit.contentHeight, closeTo(900, 1e-9));
    });

    test('非法比例退化为填满，不让画面塌成 0', () {
      for (final double bad in <double>[0, double.nan, -1.5, double.infinity]) {
        final LetterboxFit fit = LetterboxFit.contain(
          boxWidth: 640,
          boxHeight: 480,
          aspectRatio: bad,
        );
        expect(fit.contentWidth, 640, reason: '比例 $bad 时仍应填满');
        expect(fit.contentHeight, 480);
        expect(fit.isEmpty, isFalse);
      }
    });

    test('零尺寸可视区标为空，不产生除零', () {
      final LetterboxFit fit = LetterboxFit.contain(
        boxWidth: 0,
        boxHeight: 0,
        aspectRatio: 16 / 9,
      );
      expect(fit.isEmpty, isTrue);
      expectNorm(fit.normalize(Offset.zero), 0, 0);
    });
  });

  group('归一化：必须相对内容区，不是控件盒', () {
    test('画面居中时内容区中心点归一化为 (5000, 5000)', () {
      final LetterboxFit fit = LetterboxFit.contain(
        boxWidth: 1000,
        boxHeight: 400,
        aspectRatio: 16 / 9,
      );
      final Offset center = Offset(
        fit.offsetX + fit.contentWidth / 2,
        fit.offsetY + fit.contentHeight / 2,
      );
      expectNorm(fit.normalize(center), 5000, 5000);
    });

    test('内容区左上角是 (0,0) 而不是控件盒左上角', () {
      final LetterboxFit fit = LetterboxFit.contain(
        boxWidth: 1000,
        boxHeight: 400,
        aspectRatio: 16 / 9,
      );
      // 关键：控件盒的 (0,0) 落在黑边里，不能直接当画面左上角。
      expectNorm(
        fit.normalize(Offset(fit.offsetX, fit.offsetY)),
        0,
        0,
        reason: '内容区左上角才是 (0,0)',
      );
      // 若按控件盒归一化，这一点会被算成 0，但实际它在黑边上，应夹到 0。
      expectNorm(fit.normalize(Offset.zero), 0, 0, reason: '黑边内夹到边界');
    });

    test('内容区右下角是 (10000,10000)', () {
      final LetterboxFit fit = LetterboxFit.contain(
        boxWidth: 1000,
        boxHeight: 400,
        aspectRatio: 16 / 9,
      );
      expectNorm(
        fit.normalize(
          Offset(
            fit.offsetX + fit.contentWidth,
            fit.offsetY + fit.contentHeight,
          ),
        ),
        10000,
        10000,
      );
    });

    test('黑边内的点击夹到边界，不产生越界值', () {
      final LetterboxFit fit = LetterboxFit.contain(
        boxWidth: 1000,
        boxHeight: 400,
        aspectRatio: 16 / 9,
      );
      // 左侧黑边中点：x 应为 0，y 为中间。
      expectNorm(fit.normalize(Offset(fit.offsetX / 2, 200)), 0, 5000);
      // 右侧黑边中点。
      expectNorm(
        fit.normalize(Offset(fit.offsetX + fit.contentWidth + 10, 200)),
        10000,
        5000,
      );
      // 控件盒外（负数）也夹住。
      expectNorm(fit.normalize(const Offset(-50, -50)), 0, 0);
    });

    test('四角 + 中心 5 点自检：误差 ≤ 2% 画面宽度（Z2 验收口径）', () {
      // 用一个「有黑边」的真实场景：1280x600 可视区放 1920x1080 画面。
      final LetterboxFit fit = LetterboxFit.contain(
        boxWidth: 1280,
        boxHeight: 600,
        aspectRatio: 1920 / 1080,
      );
      // 内容区宽 = 600 * 16/9 ≈ 1066.67，左右各约 106.67 黑边。
      expect(fit.contentWidth, closeTo(1066.6667, 0.01));

      // 5 个目标点：四角 + 中心，期望归一化值。
      final List<({double u, double v, int xn, int yn})> probes =
          <({double u, double v, int xn, int yn})>[
            (u: 0, v: 0, xn: 0, yn: 0),
            (u: 1, v: 0, xn: 10000, yn: 0),
            (u: 0, v: 1, xn: 0, yn: 10000),
            (u: 1, v: 1, xn: 10000, yn: 10000),
            (u: 0.5, v: 0.5, xn: 5000, yn: 5000),
          ];

      for (final ({double u, double v, int xn, int yn}) p in probes) {
        // 正算：把「画面上的相对位置」换成控件盒本地坐标，再归一化回来。
        final Offset local = Offset(
          fit.offsetX + p.u * fit.contentWidth,
          fit.offsetY + p.v * fit.contentHeight,
        );
        final ({int xNorm, int yNorm}) got = fit.normalize(local);
        // 2% 画面宽度 = 200 个归一化单位。
        expect((got.xNorm - p.xn).abs() <= 200, isTrue,
            reason: 'x 误差超 2%：期望 ${p.xn} 实际 ${got.xNorm}');
        expect((got.yNorm - p.yn).abs() <= 200, isTrue,
            reason: 'y 误差超 2%：期望 ${p.yn} 实际 ${got.yNorm}');
      }
    });

    test('若误用控件盒归一化，四角落点会明显偏（反证测试有效性）', () {
      // 这个测试证明「用控件盒而不是内容区」确实会错 —— 防止有人把实现
      // 简化回 local.dx / boxWidth 却仍然过测试。
      final LetterboxFit fit = LetterboxFit.contain(
        boxWidth: 1280,
        boxHeight: 600,
        aspectRatio: 1920 / 1080,
      );
      // 画面左上角在控件盒里的位置。
      final Offset contentTopLeft = Offset(fit.offsetX, fit.offsetY);
      // 正确做法：0。
      expectNorm(fit.normalize(contentTopLeft), 0, 0);
      // 错误做法（按控件盒）：106.67/1280 ≈ 833，偏了 8.3% —— 远超 2% 门槛，
      // 所以上面的 5 点自检确实能抓住这个错误。
      final int wrong = (contentTopLeft.dx / 1280 * 10000).round();
      expect(wrong, greaterThan(800));
      expect((wrong - 0).abs() > 200, isTrue);
    });
  });

  group('反算 denormalize 与正算互逆', () {
    test('任意归一化点往返一致', () {
      final LetterboxFit fit = LetterboxFit.contain(
        boxWidth: 900,
        boxHeight: 700,
        aspectRatio: 4 / 3,
      );
      for (final int xn in <int>[0, 1, 2500, 5000, 7500, 9999, 10000]) {
        for (final int yn in <int>[0, 3333, 5000, 6667, 10000]) {
          final Offset local = fit.denormalize(xNorm: xn, yNorm: yn);
          final ({int xNorm, int yNorm}) back = fit.normalize(local);
          expectNorm(back, xn, yn, tol: 2);
        }
      }
    });
  });

  group('remoteAspectRatio', () {
    test('用真实分辨率', () {
      expect(remoteAspectRatio(width: 1920, height: 1080), closeTo(16 / 9, 1e-9));
      expect(remoteAspectRatio(width: 2560, height: 1080), closeTo(2560 / 1080, 1e-9));
      // 竖屏也不特殊处理：比例就是比例。
      expect(remoteAspectRatio(width: 1080, height: 1920), closeTo(9 / 16, 1e-9));
    });

    test('缺失或非法时退回 16:9', () {
      expect(remoteAspectRatio(), kDefaultRemoteAspect);
      expect(remoteAspectRatio(width: 0, height: 1080), kDefaultRemoteAspect);
      expect(remoteAspectRatio(width: 1920, height: 0), kDefaultRemoteAspect);
      expect(remoteAspectRatio(width: -1, height: -1), kDefaultRemoteAspect);
    });
  });

  group('clampRemoteSize', () {
    test('正常值原样返回', () {
      expect(clampRemoteSize(1920, 1080), (width: 1920, height: 1080));
    });

    test('超大值夹到 u16 上限', () {
      expect(clampRemoteSize(70000, 90000), (width: 65535, height: 65535));
    });

    test('非正数返回 null（不该声明）', () {
      expect(clampRemoteSize(0, 1080), isNull);
      expect(clampRemoteSize(1920, 0), isNull);
      expect(clampRemoteSize(-5, -5), isNull);
    });
  });
}
