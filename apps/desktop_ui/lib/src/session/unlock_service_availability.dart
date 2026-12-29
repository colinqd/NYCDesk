// 被控端解锁服务真值的最小适配接口（v1.35 的 UnlockServiceController 与 v1.36 的
// RemoteUnlockController 之间的解耦点）。
//
// 为什么不让 RemoteUnlockController 直接发 unlock_service_get：seq 与在途去重必须只有
// 一个所有者（UnlockServiceController），两个控制器各自发请求会互相覆盖 seq。这里只读
// 它的真值，需要刷新时调 refresh()。

import 'dart:async';

import 'package:flutter/foundation.dart';

import '../../native/ffi.dart' show nycdeskUnlockServiceErrUnsupported;
import 'unlock_service_controller.dart';

abstract class UnlockServiceAvailability implements Listenable {
  /// null = 未知（尚未收到 unlock_service_state，或对端不支持）；未知时调用方 fail-closed。
  bool? get running;

  /// running && 被控端有交互会话（协议字段原义）。
  bool get available;

  /// 人类可读原因（绝不含口令/密钥/管道名）。
  String get reason;

  /// 查询/切换在途。
  bool get busy;

  /// 触发一次 unlock_service_get（由 UnlockServiceController 持有 seq 与去重）。
  void refresh();
}

/// 把 NYCD-469 的 UnlockServiceController 适配成 UnlockServiceAvailability。
class UnlockServiceControllerAvailability implements UnlockServiceAvailability {
  UnlockServiceControllerAvailability(this.controller);

  final UnlockServiceController controller;

  @override
  bool? get running {
    if (!controller.haveState) {
      return null;
    }
    if (controller.errorCode == nycdeskUnlockServiceErrUnsupported) {
      // 对端版本不支持：既不是「服务停了」也不是「服务在跑」，按未知 fail-closed。
      return null;
    }
    return controller.running;
  }

  @override
  bool get available => controller.haveState && controller.unlockAvailable;

  @override
  String get reason => controller.detail;

  @override
  bool get busy => controller.pending;

  @override
  void refresh() {
    if (!controller.pending && controller.available) {
      unawaited(controller.refresh());
    }
  }

  @override
  void addListener(VoidCallback listener) => controller.addListener(listener);

  @override
  void removeListener(VoidCallback listener) => controller.removeListener(listener);
}
