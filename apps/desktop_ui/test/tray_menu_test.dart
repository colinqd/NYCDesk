import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_session_controller.dart';
import 'package:nycdesk_desktop_ui/src/tray/app_tray.dart';
import 'package:tray_manager/tray_manager.dart';

void main() {
  test('托盘右键菜单四项按用户指定顺序：显示主页面 / 设置 / 停止被控 / 退出', () {
    final List<MenuItem> items = controlledTrayMenuItems(
      ControlledPhase.waiting,
      onShow: () {},
      onOpenSettings: () {},
      onAllow: () {},
      onDeny: () {},
      onQuit: () {},
    );
    final List<String?> labels = items
        .map((MenuItem item) => item.label)
        .whereType<String>()
        .toList();
    expect(labels.first, '显示主页面');
    expect(labels, contains('设置'));
    expect(labels, contains('断开被控'));
    expect(labels.last, '退出 NYCDesk（停止被控）');
  });

  test('未提供开设置页的回调时（非 Windows/测试），菜单不出现"设置"这一项', () {
    final List<MenuItem> items = controlledTrayMenuItems(
      ControlledPhase.idle,
      onShow: () {},
      onAllow: () {},
      onDeny: () {},
      onQuit: () {},
    );
    expect(items.map((MenuItem item) => item.label), isNot(contains('设置')));
    expect(items.first.label, '显示主页面');
  });
}
