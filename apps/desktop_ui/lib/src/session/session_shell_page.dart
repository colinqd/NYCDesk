import 'dart:math' as math;

import 'package:flutter/material.dart';

import '../pairing/pairing_gateway.dart';

/// 会话只读展示壳：无会话状态机。
///
/// 视频区在 `textureId != null` 时挂载真实 `Texture(textureId:)`：
/// `textureRegistered == true` 时 id 来自引擎注册，`false` 时是 DLL token 占位并显示
/// PARTIAL 提示（注册失败/平台端未接入，docs/desktop-ffi-v1.md §8）。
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
                      '${session.deviceName} · TLS ${session.tlsVersion} · pin ${session.pinStatus}'
                      '${_textureSummary()}',
                    ),
                  ),
                ),
                const SizedBox(height: 12),
                Wrap(
                  spacing: 8,
                  runSpacing: 8,
                  children: <Widget>[
                    Chip(
                      key: const Key('sessionStatusChip'),
                      label: Text(
                        session.sessionRunning ? '会话进行中' : '会话已结束（一轮握手）',
                      ),
                    ),
                    if (session.persistent)
                      const Chip(
                        key: Key('sessionPersistentChip'),
                        label: Text('常驻会话 · 可取消'),
                      ),
                  ],
                ),
                const SizedBox(height: 12),
                SessionVideoDock(
                  textureId: session.textureId,
                  textureRegistered: session.textureRegistered,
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

  String _textureSummary() {
    if (!session.nativeBacked) {
      return '';
    }
    final int? id = session.textureId;
    return id == null ? ' · FFI 纹理未创建' : ' · FFI 纹理 #$id';
  }
}

/// 视频区：有纹理就挂 [Texture]，没有就显示占位。
///
/// 用 [LayoutBuilder] 按可视宽度算 16:9，并限制最大高度 480；窗口缩放时不会溢出
/// （widget 测试覆盖 1280/600/360 三档宽度）。
class SessionVideoDock extends StatelessWidget {
  const SessionVideoDock({
    super.key,
    required this.textureId,
    required this.textureRegistered,
  });

  final int? textureId;
  final bool textureRegistered;

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    return LayoutBuilder(
      builder: (BuildContext context, BoxConstraints constraints) {
        final double available = constraints.maxWidth.isFinite ? constraints.maxWidth : 960;
        final double height = math.min(available * 9 / 16, 480);
        final double width = math.min(available, height * 16 / 9);
        return Center(
          child: SizedBox(
            width: width,
            height: height,
            child: DecoratedBox(
              decoration: BoxDecoration(
                color: Colors.black,
                borderRadius: BorderRadius.circular(12),
              ),
              child: ClipRRect(
                borderRadius: BorderRadius.circular(12),
                child: _buildContent(theme),
              ),
            ),
          ),
        );
      },
    );
  }

  Widget _buildContent(ThemeData theme) {
    final int? id = textureId;
    if (id == null) {
      return Container(
        key: const Key('videoPlaceholder'),
        alignment: Alignment.center,
        color: theme.colorScheme.surfaceContainerHighest,
        child: const Padding(
          padding: EdgeInsets.all(16),
          child: Text(
            '原生纹理尚未创建（FFI 已就绪；远端画面待会话落帧）',
            textAlign: TextAlign.center,
          ),
        ),
      );
    }
    return Stack(
      fit: StackFit.expand,
      children: <Widget>[
        Texture(
          key: const Key('sessionTexture'),
          textureId: id,
          filterQuality: FilterQuality.low,
        ),
        Positioned(
          top: 8,
          left: 8,
          child: Container(
            key: Key(textureRegistered ? 'sessionTextureActive' : 'sessionTexturePending'),
            padding: const EdgeInsets.symmetric(horizontal: 8, vertical: 4),
            decoration: BoxDecoration(
              color: Colors.black54,
              borderRadius: BorderRadius.circular(6),
            ),
            child: Text(
              textureRegistered ? '原生纹理已注册' : '原生纹理待引擎注册（PARTIAL）',
              style: const TextStyle(color: Colors.white70, fontSize: 12),
            ),
          ),
        ),
      ],
    );
  }
}
