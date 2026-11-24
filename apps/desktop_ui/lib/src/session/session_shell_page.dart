import 'package:flutter/material.dart';

import '../pairing/pairing_gateway.dart';

/// 会话只读展示壳：无状态机、无网络。视频区在 W2.1/W2.4 原生纹理接入前只放占位。
class SessionShellPage extends StatelessWidget {
  const SessionShellPage({
    super.key,
    required this.session,
    required this.onDisconnect,
  });

  final SessionSummary session;
  final VoidCallback onDisconnect;

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    return Scaffold(
      key: const Key('sessionShellPage'),
      appBar: AppBar(title: const Text('NYCDesk · 会话')),
      body: Center(
        child: SingleChildScrollView(
          padding: const EdgeInsets.all(24),
          child: ConstrainedBox(
            constraints: const BoxConstraints(maxWidth: 960),
            child: Column(
              mainAxisSize: MainAxisSize.min,
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: <Widget>[
                if (session.simulated)
                  Container(
                    key: const Key('sessionSimulatedBanner'),
                    margin: const EdgeInsets.only(bottom: 16),
                    padding: const EdgeInsets.all(12),
                    decoration: BoxDecoration(
                      color: theme.colorScheme.tertiaryContainer,
                      borderRadius: BorderRadius.circular(8),
                    ),
                    child: Text(
                      '模拟数据，未建立真实连接（界面预览）',
                      style: TextStyle(color: theme.colorScheme.onTertiaryContainer),
                    ),
                  ),
                Card(
                  key: const Key('sessionMetaCard'),
                  child: ListTile(
                    leading: const Icon(Icons.computer),
                    title: Text('${session.host}:${session.port}'),
                    subtitle: Text(
                      '${session.deviceName} · TLS ${session.tlsVersion} · pin ${session.pinStatus}',
                    ),
                  ),
                ),
                const SizedBox(height: 16),
                Container(
                  key: const Key('videoPlaceholder'),
                  height: 260,
                  alignment: Alignment.center,
                  decoration: BoxDecoration(
                    color: theme.colorScheme.surfaceContainerHighest,
                    borderRadius: BorderRadius.circular(12),
                  ),
                  child: const Text('视频渲染待 W2.1/W2.4（原生纹理）'),
                ),
                const SizedBox(height: 16),
                Card(
                  key: const Key('sessionStatsPlaceholder'),
                  child: const Padding(
                    padding: EdgeInsets.all(16),
                    child: Wrap(
                      spacing: 24,
                      runSpacing: 8,
                      children: <Widget>[
                        Text('帧率：—'),
                        Text('码率：—'),
                        Text('RTT：—'),
                        Text('丢帧：—'),
                      ],
                    ),
                  ),
                ),
                const SizedBox(height: 24),
                Align(
                  alignment: Alignment.centerRight,
                  child: FilledButton.icon(
                    key: const Key('sessionDisconnectButton'),
                    onPressed: onDisconnect,
                    icon: const Icon(Icons.link_off),
                    label: const Text('断开连接'),
                  ),
                ),
              ],
            ),
          ),
        ),
      ),
    );
  }
}
