// 系统通知：让"已最小化到托盘"这件事离开应用窗口也说得出口。
//
// 为什么不用 balloon：`tray_manager` 0.5 没有气泡 API，而自己再 Shell_NotifyIcon ADD
// 一个图标会多出第二个托盘图标。这里改走 Windows 通知中心（WinRT Toast）：
// 没有插件依赖、不需要额外权限，用户点开「通知」也能看到。
//
// 失败一律静默：通知是"锦上添花"，它坏掉不能连累最小化本身。

import 'dart:io';

import 'package:flutter/foundation.dart';

/// 弹一条系统通知。返回是否真的弹出去了（失败不抛）。
Future<bool> showSystemNotification({
  required String title,
  required String body,
  Future<ProcessResult> Function(String executable, List<String> arguments)? run,
}) async {
  if (!Platform.isWindows) {
    return false;
  }
  final String escapedTitle = _escape(title);
  final String escapedBody = _escape(body);
  const String appId = 'NYCDesk.DesktopUI';
  final String script = '''
\$ErrorActionPreference = 'Stop'
[Windows.UI.Notifications.ToastNotificationManager, Windows.UI.Notifications, ContentType=WindowsRuntime] | Out-Null
[Windows.Data.Xml.Dom.XmlDocument, Windows.Data.Xml.Dom.XmlDocument, ContentType=WindowsRuntime] | Out-Null
\$template = @"
<toast activationType="foreground">
  <visual>
    <binding template="ToastGeneric">
      <text>$escapedTitle</text>
      <text>$escapedBody</text>
    </binding>
  </visual>
</toast>
"@
\$xml = New-Object Windows.Data.Xml.Dom.XmlDocument
\$xml.LoadXml(\$template)
\$toast = New-Object Windows.UI.Notifications.ToastNotification \$xml
[Windows.UI.Notifications.ToastNotificationManager]::CreateToastNotifier('$appId').Show(\$toast)
''';
  final Future<ProcessResult> Function(String, List<String>) exec = run ??
      (String executable, List<String> arguments) => Process.run(executable, arguments);
  try {
    final ProcessResult result = await exec('powershell', <String>[
      '-NoProfile',
      '-NonInteractive',
      '-WindowStyle',
      'Hidden',
      '-Command',
      script,
    ]);
    if (result.exitCode != 0) {
      debugPrint('[nycdesk] 系统通知失败（exit=${result.exitCode}）：${result.stderr}');
      return false;
    }
    return true;
  } on Object catch (error) {
    debugPrint('[nycdesk] 系统通知失败：$error');
    return false;
  }
}

/// XML 里 `&` `<` `>` 必须转义，否则整条通知直接解析失败。
String _escape(String text) => text
    .replaceAll('&', '&amp;')
    .replaceAll('<', '&lt;')
    .replaceAll('>', '&gt;')
    .replaceAll('"', '&quot;');
