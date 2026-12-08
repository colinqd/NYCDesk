import 'package:flutter/material.dart';

import '../theme/components.dart';
import 'link_mode.dart';

/// 连接方式分段控件：两个入口，不是同一个输入框的两种写法。
///
/// 被控端与主控端各有一份，靠 [keyPrefix] 分出两套 key（`pairing…` / `controlled…`），
/// 语义完全一样——所以只有一处实现，改文案不会两边不一致。
class LinkModeSelector extends StatelessWidget {
  const LinkModeSelector({
    super.key,
    required this.keyPrefix,
    required this.value,
    required this.onChanged,
  });

  final String keyPrefix;
  final LinkMode value;
  final ValueChanged<LinkMode> onChanged;

  @override
  Widget build(BuildContext context) {
    return AppSegmentedControl<LinkMode>(
      key: Key('${keyPrefix}ModeSelector'),
      value: value,
      segments: <AppSegment<LinkMode>>[
        AppSegment<LinkMode>(
          value: LinkMode.direct,
          label: LinkMode.direct.label,
          icon: Icons.lan_outlined,
          key: Key('${keyPrefix}ModeDirect'),
        ),
        AppSegment<LinkMode>(
          value: LinkMode.signaling,
          label: LinkMode.signaling.label,
          icon: Icons.cloud_outlined,
          key: Key('${keyPrefix}ModeSignaling'),
        ),
      ],
      onChanged: onChanged,
    );
  }
}
