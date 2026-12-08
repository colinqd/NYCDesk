// 主题入口的旧路径。
//
// NYCD-184 把主题搬进了 `src/theme/`（令牌 + ThemeData + 组件），但 `main.dart` 与
// `test/theme_contrast_test.dart` 一直从这里取 `nycDeskLightTheme` / `nycDeskDarkTheme`。
// 保留这个文件做转发，而不是让二十处 import 一起改：路径不是契约，主题值才是。
//
// 新代码请直接 import `../theme/desktop_theme.dart`。

export '../theme/desktop_theme.dart';
