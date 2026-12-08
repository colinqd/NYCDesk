// 视觉层的"只有一处"口径（规格 §1）。
//
// 三条断言：
//   1. 页面里没有写死的十六进制颜色——换主色只改 `src/theme/desktop_theme.dart`；
//   2. 令牌就是 ycdesk 的原值（主色 / 页面底 / 侧栏 / 圆角），不是"差不多的蓝"；
//   3. 文字色用的是加深版且过 AA（ycdesk 的 #718096 在白底上只有 4.01:1）。

import 'dart:io';

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/shell/app_info.dart';
import 'package:nycdesk_desktop_ui/src/theme/desktop_theme.dart';

/// 页面层 = 壳 + 四个页面 + 共用的信令列表行。主题层（`lib/src/theme/`）不在此列。
const List<String> kPageFiles = <String>[
  'lib/src/shell/app_shell.dart',
  'lib/src/shell/role_page.dart',
  'lib/src/shell/status_bar.dart',
  'lib/src/controlled/controlled_page.dart',
  'lib/src/pairing/pairing_page.dart',
  'lib/src/settings/settings_page.dart',
  'lib/src/settings/logs_page.dart',
  'lib/src/connect/signaling_servers_ui.dart',
];

double contrastRatio(Color a, Color b) {
  final double la = a.computeLuminance();
  final double lb = b.computeLuminance();
  final double hi = la > lb ? la : lb;
  final double lo = la > lb ? lb : la;
  return (hi + 0.05) / (lo + 0.05);
}

void main() {
  test('页面里没有写死的颜色（只允许出现在 src/theme/）', () {
    for (final String path in kPageFiles) {
      final String text = File(path).readAsStringSync();
      expect(
        text.contains('Color(0x'),
        isFalse,
        reason: '$path 里有写死的十六进制颜色：请改成 desktop_theme.dart 里的令牌',
      );
    }
  });

  test('令牌就是 ycdesk 的原值', () {
    // 与 `ycdesk windows/src/renderer/css/styles.css :root` 逐条对应。
    expect(kPrimary.toARGB32(), const Color(0xFF4A6CF7).toARGB32());
    expect(kPrimaryDeep.toARGB32(), const Color(0xFF3B5DE7).toARGB32());
    expect(kPrimarySoft.toARGB32(), const Color(0xFFEEF1FE).toARGB32());
    expect(kAccent.toARGB32(), const Color(0xFF6C5CE7).toARGB32());
    expect(kSuccess.toARGB32(), const Color(0xFF00B894).toARGB32());
    expect(kDanger.toARGB32(), const Color(0xFFE17055).toARGB32());
    expect(kWarning.toARGB32(), const Color(0xFFFDCB6E).toARGB32());
    expect(kPageBg.toARGB32(), const Color(0xFFF0F2F5).toARGB32());
    expect(kSidebar.toARGB32(), const Color(0xFF1E2746).toARGB32());
    expect(kSidebarHover.toARGB32(), const Color(0xFF293358).toARGB32());
    expect(kSidebarText.toARGB32(), const Color(0xFF9BA4C4).toARGB32());
    expect(kChromeBorder.toARGB32(), const Color(0xFFE8ECF1).toARGB32());
    expect(kTextPrimary.toARGB32(), const Color(0xFF2D3748).toARGB32());
    expect(kTextSecondary.toARGB32(), const Color(0xFF718096).toARGB32());
    expect(kTextMuted.toARGB32(), const Color(0xFFA0AEC0).toARGB32());
    expect(kBorder.toARGB32(), const Color(0xFFE2E8F0).toARGB32());
    expect(kInputBg.toARGB32(), const Color(0xFFF7F8FA).toARGB32());
    // 尺寸：侧栏 200、顶栏 48、状态栏 32、圆角 6/10/14、正文 13。
    expect(kSidebarWidth, 200);
    expect(kTopbarHeight, 48);
    expect(kStatusbarHeight, 32);
    expect(<double>[kRadiusSm, kRadius, kRadiusLg], <double>[6, 10, 14]);
    expect(kFontSizeBody, 13);
    expect(kUiFontFamily, 'Segoe UI');
    expect(kUiFontFallback, contains('Microsoft YaHei'));
  });

  test('文字色：次要文字用加深版并过 AA（原值 4.01:1 不够）', () {
    expect(
      contrastRatio(kTextSecondaryAa, kSurface),
      greaterThanOrEqualTo(4.5),
    );
    expect(
      contrastRatio(kTextSecondaryAa, kInputBg),
      greaterThanOrEqualTo(4.5),
    );
    expect(
      contrastRatio(kTextSecondary, kSurface),
      lessThan(4.5),
      reason: 'ycdesk 原值的实测对比度：这就是它只能做装饰色的原因',
    );
    // 白字在填充色上：主按钮/选中态用加深版。
    expect(contrastRatio(kSurface, kSidebarActive), greaterThanOrEqualTo(4.5));
    expect(contrastRatio(kSurface, kPrimary), lessThan(4.5),
        reason: '#4A6CF7 上白字只有 4.39:1，所以填充面一律用 #3B5DE7');
    // 侧栏文字在自己的底色上。
    expect(contrastRatio(kSidebarText, kSidebar), greaterThanOrEqualTo(4.5));
  });

  test('版本号只有一份：pubspec 与 kAppVersion 一致', () {
    final String pubspec = File('pubspec.yaml').readAsStringSync();
    final RegExpMatch? match = RegExp(r'^version:\s*([0-9]+\.[0-9]+\.[0-9]+)', multiLine: true)
        .firstMatch(pubspec);
    expect(match, isNotNull);
    // 产品版本只有一份：仓库根 VERSION（升级清单与安装包都读它）。pubspec 是 Flutter 那套
    // `+build` 口径，两者必须同步——不同步就会出现"状态栏写 1.0.0、包名写 0.4.1"。
    final String product = File('../../VERSION').readAsStringSync().trim();
    expect(product, isNotEmpty);
    expect(match!.group(1), product,
        reason: 'pubspec 的版本必须等于仓库根 VERSION（产品版本）');
    expect(kAppVersion, product,
        reason: '状态栏显示的就是产品版本，不能自己维护一个数');
  });
}
