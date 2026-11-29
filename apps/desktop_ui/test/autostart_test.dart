// 自启的验证面：解析、开关、以及与计划任务的优先级。
//
// 这组用例关心的只有两件事：`reg add` / `schtasks /Create` 到底有没有发出去，
// 以及命令的输出被读成了什么。命令面用三处共用的 FakeCommandRunner（见 support/fake_commands.dart），
// 免得每个文件各写一份几乎一样的假实现。

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/controlled/autostart.dart';

import 'support/fake_commands.dart';

void main() {
  const String exe = r'C:\Program Files\NYCDesk\nycdesk_desktop_ui.exe';

  group('解析 reg query 输出', () {
    test('取值名那一行的第三列（多空格分隔，CRLF 也认）', () {
      const String output =
          '\r\nHKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Run\r\n'
          '    NYCDesk    REG_SZ    "C:\\a\\nycdesk_desktop_ui.exe" --autostart\r\n\r\n';
      expect(parseRunValue(output), '"C:\\a\\nycdesk_desktop_ui.exe" --autostart');
    });

    test('没有这一项 / 名字不完全匹配 → null（不猜）', () {
      expect(parseRunValue(''), isNull);
      expect(parseRunValue('    NYCDeskOther    REG_SZ    x'), isNull);
    });

    test('自启命令行 = 带引号的可执行文件 + --autostart', () {
      expect(autostartCommandLine(exe), '"$exe" --autostart');
    });
  });

  group('查询与开关', () {
    test('计划任务在管时优先承认它，并拒绝再写 Run 键', () async {
      final FakeCommandRunner commands = autostartRunner(taskExists: true, runValue: 'old');
      final AutostartController controller =
          AutostartController(commands: commands, executablePath: exe, isWindows: true);

      final AutostartStatus status = await controller.query();
      expect(status.owner, AutostartOwner.scheduledTask);
      expect(status.enabled, isTrue);

      final AutostartStatus afterEnable = await controller.enable();
      expect(afterEnable.owner, AutostartOwner.scheduledTask);
      expect(commands.flat.contains('add'), isFalse,
        reason: '两种自启同时存在会登录起两份进程（两份都抢托盘/都监听）',
      );
    });

    test('只有 Run 键时如实报 runKey，并给出命令行原文', () async {
      final FakeCommandRunner commands = autostartRunner(runValue: autostartCommandLine(exe));
      final AutostartController controller =
          AutostartController(commands: commands, executablePath: exe, isWindows: true);
      final AutostartStatus status = await controller.query();
      expect(status.owner, AutostartOwner.runKey);
      expect(status.detail, contains('--autostart'));
    });

    test('开启写 HKCU Run 键（命令里带完整命令行），关闭删同一个值', () async {
      final FakeCommandRunner commands = autostartRunner();
      final AutostartController controller =
          AutostartController(commands: commands, executablePath: exe, isWindows: true);

      expect((await controller.query()).owner, AutostartOwner.none);
      await controller.enable();
      final List<String> add = commands.flat;
      expect(add, contains(kAutostartRunKeyPath));
      expect(add, contains(autostartCommandLine(exe)));
      expect(add, contains('/f'), reason: '幂等：重复开不产生第二次询问');

      await controller.disable();
      expect(commands.flat, contains('delete'));
      expect(commands.flat, contains(kAutostartRunValueName));
    });

    test('非 Windows：一律未开启，且不执行任何命令', () async {
      final FakeCommandRunner commands = autostartRunner();
      final AutostartController controller =
          AutostartController(commands: commands, executablePath: exe, isWindows: false);
      final AutostartStatus status = await controller.query();
      expect(status.owner, AutostartOwner.none);
      expect(status.detail, contains('Windows'));
      expect(commands.calls, isEmpty);
    });
  });
}
