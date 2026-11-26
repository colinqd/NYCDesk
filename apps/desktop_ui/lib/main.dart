import 'dart:io';

import 'package:flutter/material.dart';

import 'src/endpoint/endpoint_config.dart';
import 'src/pairing/pairing_gateway.dart';
import 'src/pairing/pairing_page.dart';
import 'src/platform/platform_gateway.dart';

void main() {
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
  runApp(NycDeskApp(
    gateway: createPlatformPairingGateway(),
    // 端点三层来源（内置默认 < %PROGRAMDATA%/nycdesk/endpoint.json < 用户填写）在这里接线：
    // 只有真实进程入口读文件，widget 测试注入自己的 store。
    endpointStore: EndpointStore(paths: EndpointPaths.forCurrentPlatform()),
    autoHost: autoHost,
    autoPort: autoPort,
    autoCode: autoCode,
  ));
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
  });

  final PairingGateway gateway;

  /// 仅进程启动时由 NYCDESK_AUTOCONNECT 注入；widget 测试保持 null。
  final String? autoHost;
  final String? autoPort;
  final String? autoCode;

  /// 端点配置来源；null = 不读写配置（测试默认）。
  final EndpointStore? endpointStore;

  @override
  Widget build(BuildContext context) {
    return MaterialApp(
      title: 'NYCDesk',
      debugShowCheckedModeBanner: false,
      theme: ThemeData(
        colorScheme: ColorScheme.fromSeed(
          seedColor: const Color(0xFF2F81F7),
          brightness: Brightness.dark,
        ),
        useMaterial3: true,
      ),
      home: PairingPage(
        gateway: gateway,
        endpointStore: endpointStore,
        autoHost: autoHost,
        autoPort: autoPort,
        autoCode: autoCode,
      ),
    );
  }
}
