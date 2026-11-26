// 开发模式（devtrust）——桌面端。
//
// 三条设计约束（缺一条就会退化成"默认开、生产忘了关"）：
//
//  1. **生产构建里这条路径硬关闭**：`kReleaseMode`（`dart.vm.product`）是编译期常量，
//     `flutter build windows --release` 下恒为 true，[devTrustEnabled] 恒为 false。
//     注意口径：这是"运行期硬关闭"，**不是**"二进制里一定没有这串常量"——
//     常量是否被 AOT 的死代码消除带走，取决于编译器与优化级别，本仓库没有实测。
//     Android 侧能做到"源码级不存在"（debug/release 源集），桌面侧做不到，如实记在这里。
//  2. **还必须显式请求**：`NYCDESK_DEVTRUST=on`（环境变量）或 `--dart-define=NYCDESK_DEVTRUST=on`。
//     两个都没有就是关。
//  3. **真的用了就打醒目告警**：日志里必须有 `devtrust=on` 与原因，否则
//     "这次连的是不是我以为的那台"事后无人能回答。
//
// 现役 devcert 开发身份就写在这个文件里（显式命名的开发专用文件），
// 生产代码路径不再持有任何 pin 常量。

import 'dart:io';

import 'package:flutter/foundation.dart';

/// 现役 devcert 签出的开发身份（未签名）。只在开发模式生效。
const String kDevDocument =
    '{"schema":1,"version":20261126,"endpoints":[{"host":"signal.aisvr.asia",'
    '"port":3000,"pins":["c4086715c4d1ebb1570bc104892f94b8ba0fddd517b9b2655186a94ab303b559"],'
    '"session_pins":["7a6707d8933ea52dd50cdce1429746d8fa1b354332caf4012341e2224faddc80"]}],'
    '"valid_from":"2026-11-26T00:00:00Z","valid_until":"2099-12-31T00:00:00Z",'
    '"signing_key_id":null,"signature":null}';

/// `--dart-define=NYCDESK_DEVTRUST=on` 的编译期值（默认空）。
const String _defineValue = String.fromEnvironment('NYCDESK_DEVTRUST');

/// 开发模式是否生效。
///
/// @param releaseBuild 供单测注入；生产路径用 [kReleaseMode]。
/// @param request 供单测注入；生产路径读环境变量 / dart-define。
bool devTrustEnabled({
  bool releaseBuild = kReleaseMode,
  String request = '',
}) {
  if (releaseBuild) {
    return false;
  }
  final String value = request.isNotEmpty ? request : _requestedValue();
  return value.toLowerCase() == 'on';
}

/// 显式请求的来源：先看 `--dart-define`，再看环境变量。
///
/// 两处都读是为了让两种启动方式都能用（`flutter run --dart-define=…` 与直接跑已构建的
/// exe 时设环境变量）；都没有就是空串，也就是"没请求"。
String _requestedValue() {
  if (_defineValue.isNotEmpty) {
    return _defineValue;
  }
  try {
    return Platform.environment['NYCDESK_DEVTRUST'] ?? '';
  } on Object {
    // 极少数受限环境里没有环境变量表；读不到就等于没请求。
    return '';
  }
}
