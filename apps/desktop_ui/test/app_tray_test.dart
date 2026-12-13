import 'package:flutter_test/flutter_test.dart';
import 'package:tray_manager/tray_manager.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_session_controller.dart';
import 'package:nycdesk_desktop_ui/src/tray/app_tray.dart';

void main() {
  int allowCalls = 0;
  int denyCalls = 0;
  int showCalls = 0;
  int quitCalls = 0;

  List<MenuItem> menuFor(ControlledPhase phase) {
    allowCalls = 0;
    denyCalls = 0;
    showCalls = 0;
    quitCalls = 0;
    return controlledTrayMenuItems(
      phase,
      onShow: () => showCalls++,
      onAllow: () => allowCalls++,
      onDeny: () => denyCalls++,
      onQuit: () => quitCalls++,
    );
  }

  MenuItem item(List<MenuItem> items, String key) =>
      items.firstWhere((MenuItem entry) => entry.key == key);

  test('未被控时：状态可读、允许可点、断开不可点', () {
    final List<MenuItem> items = menuFor(ControlledPhase.idle);
    expect(item(items, 'state').label, '当前状态：未启动');
    expect(item(items, 'state').disabled, isTrue);
    expect(item(items, 'allow').disabled, isFalse);
    expect(item(items, 'deny').disabled, isTrue);
  });

  test('等待与被控期间：断开可点，允许不可点（永远只有一个授权入口）', () {
    for (final ControlledPhase phase in <ControlledPhase>[
      ControlledPhase.waiting,
      ControlledPhase.controlling,
    ]) {
      final List<MenuItem> items = menuFor(phase);
      expect(item(items, 'allow').disabled, isTrue);
      expect(item(items, 'deny').disabled, isFalse);
    }
    // 词表全应用一张（`controlledPhaseLabel`）：托盘、状态栏、诊断叠加层说同一句。
    expect(item(menuFor(ControlledPhase.controlling), 'state').label, '当前状态：正在被控');
    expect(item(menuFor(ControlledPhase.waiting), 'state').label, '当前状态：等待配对');
  });

  test('菜单回调接到对应动作上', () {
    final List<MenuItem> items = menuFor(ControlledPhase.controlling);
    item(items, 'show').onClick!(item(items, 'show'));
    item(items, 'deny').onClick!(item(items, 'deny'));
    item(items, 'quit').onClick!(item(items, 'quit'));
    expect(showCalls, 1);
    expect(denyCalls, 1);
    expect(quitCalls, 1);
    expect(allowCalls, 0);
  });

  test('从未被控切到被控时图标换一张', () {
    expect(kTrayIconIdle, isNot(kTrayIconControlled));
  });
}
