import 'dart:io';

import 'package:flutter/material.dart';

import 'native/ffi.dart';
import 'src/controlled/controlled_page.dart';
import 'src/controlled/controlled_session_controller.dart';
import 'src/endpoint/endpoint_config.dart';
import 'src/pairing/pairing_gateway.dart';
import 'src/pairing/pairing_page.dart';
import 'src/platform/platform_gateway.dart';
import 'src/tray/app_tray.dart';
import 'src/trust/desktop_trust.dart';
import 'src/trust/dev_trust.dart';

Future<void> main() async {
  WidgetsFlutterBinding.ensureInitialized();
  // 只有真实进程入口尝试加载 DLL；widget 测试构造 NycDeskApp 时不触发。
  // NYCDESK_AUTOCONNECT=host:port 时启动即自动连接（交互式桌面画面目测用；
  // 不影响默认交互路径，环境变量缺省时行为完全不变）。
  String? autoHost;
  String? autoPort;
  String? autoCode;
  // 格式 host:port[:code]；code 省略时用占位 000000（UI 校验要求 6 位，
  // host 未启用 --require-code 时该值不参与会话安全）。
  final String? auto = Platform.environment['NYCDESK_AUTOCONNECT'];
  if (auto != null && auto.contains(':')) {
    final List<String> parts = auto.split(':');
    autoHost = parts[0];
    autoPort = parts.length > 1 ? parts[1] : null;
    autoCode = parts.length > 2 ? parts[2] : '000000';
  }
  final EndpointPaths paths = EndpointPaths.forCurrentPlatform();

  // 被控状态只活在这一次进程里：App 启动时一定是「未被控」，没有落盘、没有自动恢复。
  final ControlledSessionController controlled = ControlledSessionController();
  final GlobalKey<NavigatorState> navigatorKey = GlobalKey<NavigatorState>();
  AppTrayController? tray;
  if (Platform.isWindows || Platform.isLinux) {
    tray = AppTrayController(
      session: controlled,
      openControlledPage: () {
        navigatorKey.currentState?.push(
          MaterialPageRoute<void>(
            builder: (_) => ControlledPage(controller: controlled),
          ),
        );
      },
    );
    try {
      await tray.init();
    } catch (error) {
      // 托盘不可用（缺 AppIndicator 之类）不拦启动，但被控页与顶部指示仍然可用。
      debugPrint('托盘初始化失败：$error');
      tray = null;
    }
  }

  runApp(NycDeskApp(
    gateway: createPlatformPairingGateway(),
    // 端点三层来源（内置默认 < %PROGRAMDATA%/nycdesk/endpoint.json < 用户填写）在这里接线：
    // 只有真实进程入口读文件，widget 测试注入自己的 store。
    endpointStore: EndpointStore(paths: paths),
    // 身份（pin）来源：只看签名 manifest（W1.5）。验签走 native DLL 的 v1.11 原语；
    // DLL 缺失时 verifier 返回 null，信任取值会以「本机无法验签」明确失败——
    // 绝不会因此"放行任意证书"。
    trust: DesktopTrust(
      paths: paths,
      verifier: CallbackEcdsaVerifier(_loadVerifier()),
      devTrust: devTrustEnabled(),
    ),
    autoHost: autoHost,
    autoPort: autoPort,
    autoCode: autoCode,
    controlled: controlled,
    navigatorKey: navigatorKey,
  ));
}

/// 取 native DLL 的验签原语。
///
/// 失败（DLL 缺失 / 系统不匹配 / 老 ABI）时返回一个恒为 null 的验签器：
/// 语义是"本机无法验签"，信任取值会据此明确失败并按"无可用 manifest"处理。
/// 这里刻意**不**抛异常给 UI：验签能力缺失是可以解释的状态，不是崩溃。
VerifySignature _loadVerifier() {
  if (!Platform.isWindows) {
    return (_, __, ___) => null;
  }
  try {
    final NycdeskFfi ffi = NycdeskFfi.open();
    if (!ffi.supportsManifestVerify) {
      return (_, __, ___) => null;
    }
    return ffi.verifyEcdsaP256;
  } on Object {
    return (_, __, ___) => null;
  }
}

/// 应用壳：主题 + 连接页。默认网关显式表示原生后端未接入（测试/降级路径）。
class NycDeskApp extends StatelessWidget {
  const NycDeskApp({
    super.key,
    this.gateway = const NativeUnavailablePairingGateway(),
    this.autoHost,
    this.autoPort,
    this.autoCode,
    this.endpointStore,
    this.trust,
    this.controlled,
    this.navigatorKey,
  });

  final PairingGateway gateway;

  /// 仅进程启动时由 NYCDESK_AUTOCONNECT 注入；widget 测试保持 null。
  final String? autoHost;
  final String? autoPort;
  final String? autoCode;

  /// 端点配置来源；null = 不读写配置（测试默认）。
  final EndpointStore? endpointStore;

  /// 身份（pin）来源；null = 该入口不做信任取值（widget 测试默认）。
  final DesktopTrust? trust;

  /// 被控状态机；null = 本壳不提供被控入口（widget 测试的默认路径）。
  final ControlledSessionController? controlled;

  final GlobalKey<NavigatorState>? navigatorKey;

  @override
  Widget build(BuildContext context) {
    final ControlledSessionController? session = controlled;
    return MaterialApp(
      title: 'NYCDesk',
      debugShowCheckedModeBanner: false,
      navigatorKey: navigatorKey,
      theme: ThemeData(
        colorScheme: ColorScheme.fromSeed(
          seedColor: const Color(0xFF2F81F7),
          brightness: Brightness.dark,
        ),
        useMaterial3: true,
      ),
      // 被控指示必须跨页面常驻：用户在会话页里也看得到「本机正在被控制」。
      builder: session == null
          ? null
          : (BuildContext context, Widget? child) => ControlledIndicator(
                controller: session,
                child: child ?? const SizedBox.shrink(),
              ),
      home: PairingPage(
        gateway: gateway,
        endpointStore: endpointStore,
        trust: trust,
        autoHost: autoHost,
        autoPort: autoPort,
        autoCode: autoCode,
        controlled: session,
      ),
    );
  }
}
