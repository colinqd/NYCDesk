import 'package:flutter/material.dart';

import 'src/pairing/pairing_gateway.dart';
import 'src/pairing/pairing_page.dart';

void main() {
  runApp(const NycDeskApp());
}

/// 应用壳：主题 + 连接页。默认网关显式表示原生后端未接入。
class NycDeskApp extends StatelessWidget {
  const NycDeskApp({super.key, this.gateway = const NativeUnavailablePairingGateway()});

  final PairingGateway gateway;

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
      home: PairingPage(gateway: gateway),
    );
  }
}
