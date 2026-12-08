// 视觉层：ycdesk 的设计令牌 + 由它生成的 ThemeData。
//
// 为什么单独成层：界面要换成 ycdesk 那一套（NYCD-184），颜色、圆角、间距、字号会同时在
// 壳、四个页面与十几个组件里出现。散在页面里写 `Color(0xFF4A6CF7)` 之后，"换一个主色"
// 就变成全局搜索替换，而"这两个蓝是不是同一个蓝"只能靠肉眼。令牌只有这一份，
// 页面只允许从 `Theme.of(context)` 或这里的常量取色（`test/theme_tokens_test.dart` 钉住）。
//
// 令牌来源：ycdesk `windows/src/renderer/css/styles.css` 的 `:root`（规格 §1 逐条抄录）。
// 两处刻意偏离原值，都在下面写了原因：**文字色**（AA）与**填充色**（白字对比度）。

import 'package:flutter/material.dart';

// ---------------------------------------------------------------------------
// 颜色令牌
// ---------------------------------------------------------------------------

const Color kPrimary = Color(0xFF4A6CF7);
const Color kPrimaryDeep = Color(0xFF3B5DE7);
const Color kPrimarySoft = Color(0xFFEEF1FE);
const Color kAccent = Color(0xFF6C5CE7);
const Color kSuccess = Color(0xFF00B894);
const Color kDanger = Color(0xFFE17055);
const Color kWarning = Color(0xFFFDCB6E);

/// 页面底色、卡片、顶栏/状态栏。
const Color kPageBg = Color(0xFFF0F2F5);
const Color kSurface = Color(0xFFFFFFFF);

/// 深色侧栏四件套：底 / 悬停 / 文字；选中项用主色（见 [kSidebarActive]）。
const Color kSidebar = Color(0xFF1E2746);
const Color kSidebarHover = Color(0xFF293358);
const Color kSidebarText = Color(0xFF9BA4C4);

/// 顶栏与状态栏的描边。
const Color kChromeBorder = Color(0xFFE8ECF1);

const Color kTextPrimary = Color(0xFF2D3748);

/// ycdesk 的次要文字原值。**只用于图标、圆点、分隔这类非文字装饰**：
/// `#718096` 在 `#FFFFFF` 上只有 4.01:1，正文用它过不了 AA（见 [kTextSecondaryAa]）。
const Color kTextSecondary = Color(0xFF718096);

/// 次要**文字**用的加深版：同一色相压暗到 `#5C6773`，白底 5.76:1、输入框底 5.42:1。
///
/// 为什么允许偏离令牌：仓库的对比度口径是硬口径（`test/theme_contrast_test.dart` 逐对断言），
/// 而"像不像 ycdesk"不该以看不见字为代价。色相不变，肉眼仍是同一套灰。
const Color kTextSecondaryAa = Color(0xFF5C6773);

/// ycdesk 的弱化文字。同样只做装饰用途（占位符、时间戳图标）。
const Color kTextMuted = Color(0xFFA0AEC0);

const Color kBorder = Color(0xFFE2E8F0);
const Color kInputBg = Color(0xFFF7F8FA);

/// 日志框的深色底（ycdesk `.log-box` 与侧栏同色）、标题灰、正文绿。
const Color kLogBg = Color(0xFF1E2746);
const Color kLogMuted = Color(0xFF7B8AB8);

/// 清除按钮的说明：日志文件在磁盘上（有轮换），清界面缓冲不等于删文件。
const String kLogClearHint = '只清界面上的这份缓冲，不删磁盘上的日志文件';
const Color kLogText = Color(0xFF22C55E);
const Color kLogBorder = Color(0xFF3A4568);

/// 状态徽标（`status-badge`）的底色与文字：绿色/黄色/红色都只做圆点与浅底，
/// 文字用同色系的深色版本，保证 12px 文字也过 AA。
const Color kOkSoft = Color(0xFFE6F4EA);
const Color kOkText = Color(0xFF135429);
const Color kWarningSoft = Color(0xFFFFF4DB);
const Color kDangerSoft = Color(0xFFFBE3DE);
const Color kDangerOnSoft = Color(0xFF7A2415);
const Color kNeutralSoft = Color(0xFFF1F3F6);

/// 填充面上的白字必须过 AA，所以用加深版。
///
/// `#4A6CF7` 上白字只有 4.39:1（差一点点），`#3B5DE7` 是 5.38:1——两个蓝在界面上几乎
/// 看不出差别，但一个能让按钮文字过 AA、另一个不能。选中态/主按钮一律用 [kPrimaryDeep]。
const Color kSidebarActive = kPrimaryDeep;

/// 危险色的文字/按钮版本：ycdesk 的 `#E17055` 上白字只有 3.19:1，`#B3412B` 是 5.67:1。
const Color kDangerText = Color(0xFFB3412B);

/// 警告色的文字版本（`#FDCB6E` 只能做圆点/图标）。
const Color kWarningText = Color(0xFF8A5A00);

// ---------------------------------------------------------------------------
// 尺寸令牌
// ---------------------------------------------------------------------------

const double kSidebarWidth = 200;
const double kTopbarHeight = 48;
const double kStatusbarHeight = 32;

/// 内容区最大宽度与左右留白（规格 §2）。再宽一行字就长得不像表格了。
const double kContentMaxWidth = 980;
const double kPagePadding = 24;
const double kCardGap = 16;

const double kRadiusSm = 6;
const double kRadius = 10;
const double kRadiusLg = 14;

/// ycdesk 的卡片阴影：两层很浅的投影，只用来把卡片从 `#F0F2F5` 上托起来。
const List<BoxShadow> kCardShadow = <BoxShadow>[
  BoxShadow(color: Color(0x0F000000), blurRadius: 3, offset: Offset(0, 1)),
  BoxShadow(color: Color(0x0A000000), blurRadius: 2, offset: Offset(0, 1)),
];

/// 正文字号基准（ycdesk `body { font-size: 13px }`）。
const double kFontSizeBody = 13;

const String kUiFontFamily = 'Segoe UI';
const List<String> kUiFontFallback = <String>['Microsoft YaHei', 'Segoe UI'];

// ---------------------------------------------------------------------------
// 主题
// ---------------------------------------------------------------------------

/// 供组件直接引用的基础文字样式（ThemeData 之外的那几处：日志、等宽值、机器码）。
TextStyle uiText({
  double size = kFontSizeBody,
  FontWeight weight = FontWeight.w400,
  Color? color,
  double? height,
  double? letterSpacing,
}) =>
    TextStyle(
      fontFamily: kUiFontFamily,
      fontFamilyFallback: kUiFontFallback,
      fontSize: size,
      fontWeight: weight,
      color: color,
      height: height,
      letterSpacing: letterSpacing,
    );

/// 等宽值（配对码、设备 ID、连接串、日志）：与正文同一套回退链，只是换成等宽。
const String kMonoFontFamily = 'Consolas';
const List<String> kMonoFontFallback = <String>['Courier New', 'monospace'];

TextStyle uiMono({
  double size = 13,
  FontWeight weight = FontWeight.w400,
  Color? color,
  double? letterSpacing,
  double? height,
}) =>
    TextStyle(
      fontFamily: kMonoFontFamily,
      fontFamilyFallback: kMonoFontFallback,
      fontSize: size,
      fontWeight: weight,
      color: color,
      letterSpacing: letterSpacing,
      height: height,
    );

ColorScheme _lightScheme(ColorScheme base) => base.copyWith(
      primary: kPrimaryDeep,
      onPrimary: kSurface,
      primaryContainer: kPrimarySoft,
      onPrimaryContainer: const Color(0xFF2B3C8F),
      secondary: kAccent,
      onSecondary: kSurface,
      secondaryContainer: const Color(0xFFEDEAFD),
      onSecondaryContainer: const Color(0xFF3C3288),
      tertiary: kWarningText,
      onTertiary: kSurface,
      tertiaryContainer: const Color(0xFFFFF4DB),
      onTertiaryContainer: const Color(0xFF6B4A00),
      error: kDangerText,
      onError: kSurface,
      errorContainer: const Color(0xFFFBE3DE),
      onErrorContainer: const Color(0xFF7A2415),
      surface: kPageBg,
      onSurface: kTextPrimary,
      surfaceContainerLowest: kSurface,
      surfaceContainerLow: kSurface,
      surfaceContainer: kInputBg,
      surfaceContainerHigh: kSurface,
      surfaceContainerHighest: kInputBg,
      onSurfaceVariant: kTextSecondaryAa,
      outline: kBorder,
      outlineVariant: kChromeBorder,
    );

ColorScheme _darkScheme(ColorScheme base) => base.copyWith(
      primary: const Color(0xFF8FA7FF),
      onPrimary: const Color(0xFF0B1020),
      primaryContainer: const Color(0xFF23305F),
      onPrimaryContainer: const Color(0xFFD8E0FF),
      surface: const Color(0xFF151A24),
      onSurface: const Color(0xFFE3E7EF),
      surfaceContainerLowest: const Color(0xFF10141C),
      surfaceContainerLow: const Color(0xFF1B2130),
      surfaceContainer: const Color(0xFF202738),
      surfaceContainerHigh: const Color(0xFF232B3D),
      surfaceContainerHighest: const Color(0xFF283046),
      onSurfaceVariant: const Color(0xFFB3BDD0),
      outline: const Color(0xFF3A4358),
      outlineVariant: const Color(0xFF2A3141),
    );

TextTheme _textTheme(ColorScheme scheme) {
  return TextTheme(
    headlineLarge: uiText(size: 24, weight: FontWeight.w800, color: scheme.onSurface, height: 1.2),
    headlineMedium: uiText(size: 22, weight: FontWeight.w800, color: scheme.onSurface, height: 1.2),
    headlineSmall: uiText(size: 20, weight: FontWeight.w700, color: scheme.onSurface, height: 1.3),
    titleLarge: uiText(size: 20, weight: FontWeight.w700, color: scheme.onSurface, height: 1.3),
    titleMedium: uiText(size: 14, weight: FontWeight.w600, color: scheme.onSurface, height: 1.4),
    titleSmall: uiText(size: 13, weight: FontWeight.w600, color: scheme.onSurface, height: 1.4),
    bodyLarge: uiText(size: kFontSizeBody, color: scheme.onSurface, height: 1.5),
    bodyMedium: uiText(size: kFontSizeBody, color: scheme.onSurface, height: 1.5),
    bodySmall: uiText(size: 12, color: scheme.onSurfaceVariant, height: 1.5),
    labelLarge: uiText(size: kFontSizeBody, weight: FontWeight.w600, color: scheme.onSurface),
    labelMedium: uiText(size: 12, weight: FontWeight.w600, color: scheme.onSurfaceVariant),
    labelSmall: uiText(size: 11, weight: FontWeight.w600, color: scheme.onSurfaceVariant),
  );
}

ThemeData nycDeskTheme(Brightness brightness) {
  final bool dark = brightness == Brightness.dark;
  final ColorScheme base = ColorScheme.fromSeed(seedColor: kPrimary, brightness: brightness);
  final ColorScheme scheme = dark ? _darkScheme(base) : _lightScheme(base);
  final TextTheme text = _textTheme(scheme);
  final RoundedRectangleBorder inputShape =
      RoundedRectangleBorder(borderRadius: BorderRadius.circular(kRadiusSm));
  const WidgetStatePropertyAll<Size> minButtonSize = WidgetStatePropertyAll<Size>(Size(0, 38));
  final WidgetStatePropertyAll<RoundedRectangleBorder> buttonShape =
      WidgetStatePropertyAll<RoundedRectangleBorder>(inputShape);
  final WidgetStatePropertyAll<TextStyle> buttonText = WidgetStatePropertyAll<TextStyle>(
    uiText(size: kFontSizeBody, weight: FontWeight.w600),
  );

  return ThemeData(
    useMaterial3: true,
    brightness: brightness,
    colorScheme: scheme,
    scaffoldBackgroundColor: scheme.surface,
    textTheme: text,
    // 卡片与背景之间靠描边 + 很浅的阴影分开；高度留给弹出层。
    cardTheme: CardThemeData(
      elevation: 0,
      margin: EdgeInsets.zero,
      color: scheme.surfaceContainerLow,
      shape: RoundedRectangleBorder(
        borderRadius: BorderRadius.circular(kRadius),
        side: BorderSide(color: scheme.outline),
      ),
    ),
    cardColor: scheme.surfaceContainerLow,
    dividerTheme: DividerThemeData(color: scheme.outline, thickness: 1, space: 24),
    focusColor: scheme.primary.withValues(alpha: 0.16),
    hoverColor: scheme.primary.withValues(alpha: 0.06),
    splashFactory: InkSparkle.splashFactory,
    inputDecorationTheme: InputDecorationTheme(
      filled: true,
      fillColor: scheme.surfaceContainer,
      isDense: true,
      contentPadding: const EdgeInsets.symmetric(horizontal: 12, vertical: 11),
      labelStyle: uiText(size: 12, color: scheme.onSurfaceVariant),
      floatingLabelStyle: uiText(size: 12, color: scheme.primary),
      hintStyle: uiText(size: kFontSizeBody, color: dark ? scheme.onSurfaceVariant : kTextMuted),
      helperStyle: uiText(size: 11, color: scheme.onSurfaceVariant),
      helperMaxLines: 2,
      errorStyle: uiText(size: 11, color: scheme.error),
      errorMaxLines: 3,
      border: OutlineInputBorder(borderRadius: BorderRadius.circular(kRadiusSm)),
      enabledBorder: OutlineInputBorder(
        borderRadius: BorderRadius.circular(kRadiusSm),
        borderSide: BorderSide(color: scheme.outline),
      ),
      focusedBorder: OutlineInputBorder(
        borderRadius: BorderRadius.circular(kRadiusSm),
        borderSide: BorderSide(color: scheme.primary, width: 2),
      ),
      errorBorder: OutlineInputBorder(
        borderRadius: BorderRadius.circular(kRadiusSm),
        borderSide: BorderSide(color: scheme.error),
      ),
      focusedErrorBorder: OutlineInputBorder(
        borderRadius: BorderRadius.circular(kRadiusSm),
        borderSide: BorderSide(color: scheme.error, width: 2),
      ),
      disabledBorder: OutlineInputBorder(
        borderRadius: BorderRadius.circular(kRadiusSm),
        borderSide: BorderSide(color: scheme.outlineVariant),
      ),
      suffixIconColor: scheme.onSurfaceVariant,
    ),
    filledButtonTheme: FilledButtonThemeData(
      style: ButtonStyle(
        minimumSize: minButtonSize,
        padding: const WidgetStatePropertyAll<EdgeInsets>(EdgeInsets.symmetric(horizontal: 16)),
        shape: buttonShape,
        textStyle: buttonText,
      ),
    ),
    outlinedButtonTheme: OutlinedButtonThemeData(
      style: ButtonStyle(
        minimumSize: minButtonSize,
        padding: const WidgetStatePropertyAll<EdgeInsets>(EdgeInsets.symmetric(horizontal: 16)),
        shape: buttonShape,
        textStyle: buttonText,
        side: WidgetStatePropertyAll<BorderSide>(BorderSide(color: scheme.outline)),
      ),
    ),
    textButtonTheme: TextButtonThemeData(
      style: ButtonStyle(
        minimumSize: const WidgetStatePropertyAll<Size>(Size(0, 34)),
        padding: const WidgetStatePropertyAll<EdgeInsets>(EdgeInsets.symmetric(horizontal: 10)),
        shape: buttonShape,
        textStyle: buttonText,
      ),
    ),
    iconButtonTheme: IconButtonThemeData(
      style: ButtonStyle(
        minimumSize: const WidgetStatePropertyAll<Size>(Size(32, 32)),
        padding: const WidgetStatePropertyAll<EdgeInsets>(EdgeInsets.all(6)),
        shape: WidgetStatePropertyAll<RoundedRectangleBorder>(
          RoundedRectangleBorder(borderRadius: BorderRadius.circular(kRadiusSm)),
        ),
        iconSize: const WidgetStatePropertyAll<double>(18),
        foregroundColor: WidgetStatePropertyAll<Color>(scheme.onSurfaceVariant),
      ),
    ),
    tooltipTheme: TooltipThemeData(
      decoration: BoxDecoration(
        color: const Color(0xF01E2746),
        borderRadius: BorderRadius.circular(kRadiusSm),
      ),
      textStyle: uiText(size: 12, color: kSurface, height: 1.5),
      padding: const EdgeInsets.symmetric(horizontal: 10, vertical: 8),
      waitDuration: const Duration(milliseconds: 400),
    ),
    snackBarTheme: SnackBarThemeData(
      behavior: SnackBarBehavior.floating,
      backgroundColor: const Color(0xF01E2746),
      contentTextStyle: uiText(size: kFontSizeBody, color: kSurface),
      shape: RoundedRectangleBorder(borderRadius: BorderRadius.circular(kRadiusSm)),
    ),
    dialogTheme: DialogThemeData(
      backgroundColor: scheme.surfaceContainerLow,
      shape: RoundedRectangleBorder(borderRadius: BorderRadius.circular(kRadiusLg)),
      titleTextStyle: text.titleLarge,
      contentTextStyle: text.bodyMedium,
    ),
    switchTheme: SwitchThemeData(
      thumbColor: WidgetStateProperty.resolveWith<Color>((Set<WidgetState> states) {
        return states.contains(WidgetState.selected) ? kSurface : scheme.outline;
      }),
      trackColor: WidgetStateProperty.resolveWith<Color>((Set<WidgetState> states) {
        return states.contains(WidgetState.selected) ? scheme.primary : scheme.surfaceContainerHighest;
      }),
      trackOutlineColor: WidgetStatePropertyAll<Color>(scheme.outline),
    ),
    scrollbarTheme: ScrollbarThemeData(
      thickness: const WidgetStatePropertyAll<double>(8),
      radius: const Radius.circular(4),
    ),
  );
}

ThemeData get nycDeskLightTheme => nycDeskTheme(Brightness.light);

ThemeData get nycDeskDarkTheme => nycDeskTheme(Brightness.dark);
