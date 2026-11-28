import 'dart:math' as math;

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/shell/theme.dart';

/// WCAG 相对亮度对比度（与 Android 面板那次同一口径：正文 ≥ 4.5:1）。
double contrastRatio(Color a, Color b) {
  final double la = a.computeLuminance();
  final double lb = b.computeLuminance();
  final double hi = math.max(la, lb);
  final double lo = math.min(la, lb);
  return (hi + 0.05) / (lo + 0.05);
}

void main() {
  for (final (String name, ThemeData theme) in <(String, ThemeData)>[
    ('浅色', nycDeskLightTheme),
    ('深色', nycDeskDarkTheme),
  ]) {
    group('$name主题对比度', () {
      final ColorScheme scheme = theme.colorScheme;

      final Map<String, (Color, Color)> pairs = <String, (Color, Color)>{
        '正文 / 页面背景': (scheme.onSurface, scheme.surface),
        '正文 / 卡片': (scheme.onSurface, scheme.surfaceContainerLow),
        '次要文字 / 卡片': (scheme.onSurfaceVariant, scheme.surfaceContainerLow),
        '次要文字 / 状态条': (scheme.onSurfaceVariant, scheme.surfaceContainerHigh),
        '次要文字 / 日志面板': (scheme.onSurfaceVariant, scheme.surfaceContainerHighest),
        '主按钮文字 / 主按钮': (scheme.onPrimary, scheme.primary),
        '主色容器文字 / 主色容器': (scheme.onPrimaryContainer, scheme.primaryContainer),
        '次色容器文字 / 次色容器': (scheme.onSecondaryContainer, scheme.secondaryContainer),
        '第三色容器文字 / 第三色容器': (scheme.onTertiaryContainer, scheme.tertiaryContainer),
        '错误容器文字 / 错误容器': (scheme.onErrorContainer, scheme.errorContainer),
        '错误按钮文字 / 错误按钮': (scheme.onError, scheme.error),
        '导航选中文字 / 导航底色': (scheme.onSecondaryContainer, scheme.secondaryContainer),
      };

      pairs.forEach((String label, (Color background, Color foreground) pair) {
        test('$label ≥ 4.5:1', () {
          final double ratio = contrastRatio(pair.$1, pair.$2);
          expect(ratio, greaterThanOrEqualTo(4.5),
              reason: '$label 只有 ${ratio.toStringAsFixed(2)}:1');
        });
      });
    });
  }

  test('两套主题确实不同（跟随系统才有意义）', () {
    expect(nycDeskLightTheme.brightness, Brightness.light);
    expect(nycDeskDarkTheme.brightness, Brightness.dark);
    expect(
      nycDeskLightTheme.colorScheme.surface,
      isNot(nycDeskDarkTheme.colorScheme.surface),
    );
  });
}
