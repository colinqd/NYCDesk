// 内存里的设置存储：widget 测试不碰真实文件 IO（`pumpAndSettle` 等不到 dart:io 的完成）。
//
// 两个页面（被控端 / 设置）现在写同一份 `controlled.listen_port`，所以这份替身必须能
// 同时给它们用：谁的 `save` 落了哪份值，是"两处同步显示"那条断言的唯一证据。

import 'package:nycdesk_desktop_ui/src/settings/desktop_settings.dart';

class FakeSettingsStore extends SettingsStore {
  FakeSettingsStore({DesktopSettings? initial})
      : _initial = initial,
        super(paths: const SettingsPaths(path: r'C:\fake\desktop-settings.json'));

  final DesktopSettings? _initial;
  DesktopSettings? savedSettings;

  @override
  DesktopSettings? get current => savedSettings ?? _initial;

  @override
  Future<DesktopSettings> load() async => current ?? const DesktopSettings();

  @override
  Future<void> save(DesktopSettings settings) async => savedSettings = settings;
}
