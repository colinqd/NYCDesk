// 桌面端的主题：跟随系统明暗，两套都由同一颗种子色生成。
//
// 之前只有一套写死的深色。桌面 App 会被放在系统设置旁边一起看，用户点「跟随系统」
// 却发现只有它不跟，这种不一致本身就会让人怀疑"这软件是不是坏了"。
//
// 对比度口径与 Android 面板那次一致：正文与背景 ≥ 4.5:1（WCAG AA）。
// 由 `test/theme_contrast_test.dart` 逐对断言，而不是靠肉眼——换种子色或
// Flutter 升级改了 tonal palette 时，测试会先红。

import 'package:flutter/material.dart';

/// 品牌种子色（与旧深色主题同一个蓝）。
const Color kSeedColor = Color(0xFF2F81F7);

ThemeData nycDeskTheme(Brightness brightness) {
  final ColorScheme scheme = ColorScheme.fromSeed(
    seedColor: kSeedColor,
    brightness: brightness,
  );
  return ThemeData(
    useMaterial3: true,
    colorScheme: scheme,
    // 卡片与背景要有一点层次，否则大片同色在浅色主题下看不清区块边界。
    cardTheme: CardThemeData(
      elevation: 0,
      color: scheme.surfaceContainerLow,
      shape: RoundedRectangleBorder(
        borderRadius: BorderRadius.circular(12),
        side: BorderSide(color: scheme.outlineVariant),
      ),
    ),
  );
}

ThemeData get nycDeskLightTheme => nycDeskTheme(Brightness.light);

ThemeData get nycDeskDarkTheme => nycDeskTheme(Brightness.dark);
