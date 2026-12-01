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

/// 开发身份文档的**文件覆盖**（`NYCDESK_DEVTRUST_FILE=<path>`）。
///
/// 为什么需要它：本机联调时被控端的会话 TLS 身份是每次运行现生成的自签证书，
/// 它的 pin 只在那次运行的启动横幅里。写死的 [kDevDocument] 不可能对上它，
/// 于是"devtrust=on"在真实联调里只能退到明文——而阶段 0-1 之后明文是要被拒绝的方向。
/// 有了这个入口，验收脚本可以把「这一次的 pin」写进一份临时文档再启动 App。
///
/// 约束（与 devtrust 本体同一条）：只在**非 release 构建**里、且显式请求 devtrust 时才会读；
/// 读了会打一行醒目日志。它不比 `NYCDESK_DEVTRUST=on` 多给任何权限——那一个本身就已经是
/// "接受任意开发身份"的开关。
String? devTrustDocumentOverride({Map<String, String>? environment}) {
  final Map<String, String> env = environment ?? Platform.environment;
  final String path = env['NYCDESK_DEVTRUST_FILE'] ?? '';
  if (path.trim().isEmpty) {
    return null;
  }
  try {
    final File file = File(path.trim());
    if (!file.existsSync()) {
      return null;
    }
    debugPrint('[nycdesk] devtrust 身份文档来自文件：${file.path}（仅限开发构建）');
    return file.readAsStringSync();
  } on FileSystemException {
    return null;
  }
}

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

/// 会话通道**明文**开关（桌面主控端）。
///
/// 与 devtrust 同一条纪律：release 构建硬关闭 + 显式请求（`NYCDESK_ALLOW_PLAINTEXT=1`）。
///
/// 为什么是独立开关而不是复用 devtrust：devtrust 决定"身份值从哪来"，明文决定"没有身份时
/// 是不是干脆不加密"。合成一个会让"想用开发 pin"顺手变成"顺便允许明文"，而这正是最不该
/// 被顺带打开的东西（Android 侧 `DevTrust.allowPlaintext` 是同一个理由拆开的）。
///
/// 默认关，且关着的时候"没有 pin"是**拒绝**而不是明文（见 FfiPairingGateway）。
bool allowInsecurePlaintext({
  bool releaseBuild = kReleaseMode,
  Map<String, String>? environment,
}) {
  if (releaseBuild) {
    return false;
  }
  try {
    final Map<String, String> env = environment ?? Platform.environment;
    return env['NYCDESK_ALLOW_PLAINTEXT'] == '1';
  } on Object {
    return false;
  }
}
