import 'dart:io' show Platform;

import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';

/// 主控端本机输入法的开关（Windows 由 runner 的 TSF 停用实现，见 `ime_bridge.cpp`）。
///
/// 为什么要关：中文输入法在消息循环里就把 `abc` 组成拼音、再以上屏结果交给 Flutter，
/// 壳于是只能把「按不出」当 `session.text` 发出去——远端收到什么键由**主控端**的输入法
/// 决定，方向是反的。默认关掉本机输入法，物理按键原样下发，远端用它自己的输入法；
/// 用户想用本机输入法打中文时再打开（上屏结果走文本通道）。
///
/// 非 Windows、或插件不在（widget 测试）时一律返回 false 的「做不到」，
/// 调用方据此把开关显示成不可用，而不是假装切了。
class LocalImeControl {
  const LocalImeControl();

  static const MethodChannel _channel = MethodChannel('nycdesk/ime');

  Future<bool> setEnabled(bool enabled) async {
    if (!Platform.isWindows) {
      return false;
    }
    try {
      final Object? result = await _channel.invokeMethod<Object?>(
        'setLocalImeEnabled',
        <String, Object?>{'enabled': enabled},
      );
      return result == true;
    } on MissingPluginException {
      return false;
    } on PlatformException catch (error) {
      debugPrint('[nycdesk] 切换本机输入法失败：${error.code} ${error.message ?? ''}');
      return false;
    }
  }
}
