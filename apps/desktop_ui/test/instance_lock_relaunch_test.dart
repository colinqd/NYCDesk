import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/main.dart';

/// 单实例锁在「降级重启」时的等待口径。
///
/// 渲染降级会重启进程（软件渲染开关在引擎创建那一刻就被读走，而同进程换引擎会让托盘通道
/// 消失、`main()` 跑两遍）。新进程起来时旧进程可能还没退完，锁还在它手上 —— 立刻判
/// 「已有实例」会让降级变成「程序自己消失」。
///
/// 但**只有被降级拉起来时才等**：手动双击第二份仍然要立刻判「已有实例」，不能让用户白等。
void main() {
  test('被降级拉起来时，在时限内一直等锁', () {
    expect(shouldKeepWaitingForInstanceLock(relaunched: true, waitedMs: 0), isTrue);
    expect(shouldKeepWaitingForInstanceLock(relaunched: true, waitedMs: 4999), isTrue);
  });

  test('等满时限就不再等（有界，不许变成永远起不来）', () {
    expect(shouldKeepWaitingForInstanceLock(relaunched: true, waitedMs: kRelaunchLockWaitMs), isFalse);
    expect(shouldKeepWaitingForInstanceLock(relaunched: true, waitedMs: 60000), isFalse);
  });

  test('不是降级拉起来的：立刻判已有实例，不白等', () {
    expect(shouldKeepWaitingForInstanceLock(relaunched: false, waitedMs: 0), isFalse);
    expect(shouldKeepWaitingForInstanceLock(relaunched: false, waitedMs: 100), isFalse);
  });
}
