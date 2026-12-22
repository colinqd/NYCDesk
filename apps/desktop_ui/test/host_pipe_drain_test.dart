// 宿主管道必须**无条件**被抽干。
//
// 红证（2026-12-22 18:47 真机 P0）：壳在一条 `MissingPluginException`（tray_manager 的
// setIcon）之后不再读宿主 stdout → 管道缓冲区满 → 宿主 `printf` 阻塞在写系统调用上 →
// 主线程卡住、端口还在 LISTEN、手机连得上但 SRP 完不成。表现和「宿主卡死」一模一样，
// 而宿主那边一切正常（信令已注册、收帧 40、线程全 Wait）。
//
// 根因是抽干挂在**下游订阅**上：原来 `stdoutLines` 是 lazy 的 `late final` 单订阅流，
// 没人听就不抽、听的人一取消或抛异常也停。
//
// 下面三条分别钉住：没人听也抽干、下游抛异常也抽干、两个下游各收一次。
import 'dart:async';
import 'dart:convert';

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_host.dart';

void main() {
  test('没人订阅 lines 时，管道照样被抽干', () async {
    final StreamController<List<int>> raw = StreamController<List<int>>();
    final List<String> landed = <String>[];
    final HostPipeDrain drain = HostPipeDrain(raw.stream, onLine: landed.add);
    addTearDown(drain.close);

    // **故意不订阅 drain.lines** —— 这正是出事的形态。
    raw.add(utf8.encode('第一行\n第二行\n'));
    await raw.close();
    await Future<void>.delayed(const Duration(milliseconds: 20));

    expect(landed, <String>['第一行', '第二行']);
  });

  test('下游订阅者抛异常，抽干不中断', () async {
    final StreamController<List<int>> raw = StreamController<List<int>>();
    final List<String> landed = <String>[];
    final HostPipeDrain drain = HostPipeDrain(raw.stream, onLine: landed.add);
    addTearDown(drain.close);

    // 下游抛出来的异常是**预期内**的噪音：它不该让抽干停下。用 runZonedGuarded 收掉，
    // 只断言「落盘那一侧一行不少」。
    final List<Object> downstreamErrors = <Object>[];
    await runZonedGuarded(() async {
      // 一个每次收到行就抛的下游：单订阅流会在第一次异常后取消订阅，管道随之停读。
      final StreamSubscription<String> bad = drain.lines.listen((String _) {
        throw StateError('下游炸了');
      });
      addTearDown(bad.cancel);

      raw.add(utf8.encode('a\nb\nc\n'));
      await raw.close();
      await Future<void>.delayed(const Duration(milliseconds: 20));
    }, (Object error, StackTrace _) => downstreamErrors.add(error));

    expect(landed, <String>['a', 'b', 'c']);
    expect(downstreamErrors, isNotEmpty);
  });

  test('两个下游各收到一次，不重复不丢', () async {
    final StreamController<List<int>> raw = StreamController<List<int>>();
    final List<String> landed = <String>[];
    final HostPipeDrain drain = HostPipeDrain(raw.stream, onLine: landed.add);
    addTearDown(drain.close);

    final List<String> first = <String>[];
    final List<String> second = <String>[];
    final StreamSubscription<String> a = drain.lines.listen(first.add);
    final StreamSubscription<String> b = drain.lines.listen(second.add);
    addTearDown(a.cancel);
    addTearDown(b.cancel);

    raw.add(utf8.encode('x\ny\n'));
    await raw.close();
    await Future<void>.delayed(const Duration(milliseconds: 20));

    expect(landed, <String>['x', 'y']);
    expect(first, <String>['x', 'y']);
    expect(second, <String>['x', 'y']);
  });
}
