// 「当前生效」与「自适应状态」两组诊断。
//
// 用户今天就是靠这一组发现画质被降到 200 kbps 的——而在那之前，界面上没有任何地方
// 同时摆着"设置写了什么"和"宿主实际收到什么"。只有一个数字时，对不上的那个永远是猜。
//
// 所以这里固定给四个数并列：设置值 / 会话实际生效 / 编码器最终输出 / 实际发送码率。
// 任一不一致就标黄并写明来源，让用户一眼看出"我改的东西到底有没有到宿主"。

/// 宿主侧自适应（帧率/码率/宽度会被下调）的当前目标与最近一次降档原因。
class SenderAdaptiveState {
  const SenderAdaptiveState({
    this.targetKbps,
    this.targetFps,
    this.targetWidth,
    this.lastDowngradeReason,
  });

  final int? targetKbps;
  final int? targetFps;
  final int? targetWidth;

  /// 后端给的原文（例如 `loss>5%`、`rtt 380ms`）。不翻译：诊断面板里的原话比我的措辞更有用。
  final String? lastDowngradeReason;
}

/// 四个来源的实际值。null = 这一项还没上报（如实显示"未上报"，不编）。
class EffectiveQualityReport {
  const EffectiveQualityReport({
    this.configuredWidth,
    this.configuredKbps,
    this.appliedWidth,
    this.appliedKbps,
    this.appliedSource,
    this.encoderWidth,
    this.encoderHeight,
    this.actualKbps,
  });

  final int? configuredWidth;
  final int? configuredKbps;
  final int? appliedWidth;
  final int? appliedKbps;

  /// 生效值是从哪读到的（例如"宿主命令行"）。标黄时一起显示，否则用户不知道该信哪个。
  final String? appliedSource;

  final int? encoderWidth;
  final int? encoderHeight;
  final int? actualKbps;

  /// 设置 → 生效 是否一致。两个都缺省（0 = 不限制/不缩放）时视为一致。
  bool get configuredMatchesApplied =>
      _normalizeWidth(configuredWidth) == _normalizeWidth(appliedWidth) &&
      _normalizeKbps(configuredKbps) == _normalizeKbps(appliedKbps);

  /// 生效宽度 → 编码器输出宽度：宽度上限是"上限"，比它窄是正常的；比它宽才是异常。
  bool get encoderWithinAppliedWidth {
    final int? applied = _normalizeWidth(appliedWidth);
    if (applied == null || encoderWidth == null) {
      return true;
    }
    return encoderWidth! <= applied;
  }

  /// 目标码率 → 实际发送：超过目标 25% 才算异常（关键帧与场景切换本来就会冲高）。
  bool get actualWithinTarget {
    final int? target = _normalizeKbps(appliedKbps) ?? _normalizeKbps(configuredKbps);
    if (target == null || actualKbps == null || target == 0) {
      return true;
    }
    return actualKbps! <= (target * 1.25).round();
  }
}

int? _normalizeWidth(int? width) => (width == null || width <= 0) ? null : width;
int? _normalizeKbps(int? kbps) => (kbps == null || kbps <= 0) ? null : kbps;

String _widthLabel(int? width) => width == null || width <= 0 ? '不缩放' : '≤ $width';
String _kbpsLabel(int? kbps) => kbps == null || kbps <= 0 ? '不限制' : '$kbps kbps';

/// 从宿主命令行里读出生效的画质参数。
///
/// 为什么读命令行而不是读设置：用户报"太糊"时，能证明"设了什么"的只有命令行——
/// 设置文件可能被迁移改过、可能改完没重启、也可能传参那一步丢了。
({int? width, int? kbps})? parseAppliedQuality(List<String> args) {
  int? width;
  int? kbps;
  for (int i = 0; i < args.length; i++) {
    final String arg = args[i];
    if (i + 1 >= args.length) {
      break;
    }
    if (arg == '--max-width') {
      width = int.tryParse(args[i + 1]);
    } else if (arg == '--bitrate') {
      kbps = int.tryParse(args[i + 1]);
    }
  }
  return width == null && kbps == null ? null : (width: width, kbps: kbps);
}

/// 诊断面板要的两列：行 + 需要标黄的标签。
class QualityDiagnosticsData {
  const QualityDiagnosticsData({required this.rows, this.warns = const <String>{}});

  final List<(String, String)> rows;
  final Set<String> warns;
}

QualityDiagnosticsData buildQualityDiagnostics({
  required EffectiveQualityReport report,
  SenderAdaptiveState? adaptive,
}) {
  final Set<String> warns = <String>{};
  final List<(String, String)> rows = <(String, String)>[];

  final String configured = '${_widthLabel(report.configuredWidth)} · ${_kbpsLabel(report.configuredKbps)}';
  final String applied = '${_widthLabel(report.appliedWidth)} · ${_kbpsLabel(report.appliedKbps)}';
  final String encoder = report.encoderWidth == null
      ? '未上报'
      : '${report.encoderWidth}×${report.encoderHeight ?? '?'}';
  final String actual = report.actualKbps == null ? '未上报' : '${report.actualKbps} kbps';

  rows.add(('设置值', configured));
  final bool appliedMismatch = !report.configuredMatchesApplied;
  if (appliedMismatch) {
    warns.add('实际生效');
  }
  rows.add((
    '实际生效',
    appliedMismatch
        ? '$applied（与设置不一致${report.appliedSource == null ? '' : '，来源：${report.appliedSource}'}）'
        : applied,
  ));

  final bool encoderWide = !report.encoderWithinAppliedWidth;
  if (encoderWide) {
    warns.add('编码器输出');
  }
  rows.add(('编码器输出', encoderWide ? '$encoder（超出宽度上限）' : encoder));

  final bool actualOver = !report.actualWithinTarget;
  if (actualOver) {
    warns.add('实际发送');
  }
  rows.add(('实际发送', actualOver ? '$actual（高于目标 25% 以上）' : actual));

  if (adaptive != null) {
    final List<String> targets = <String>[
      adaptive.targetKbps == null ? '码率未上报' : '${adaptive.targetKbps} kbps',
      adaptive.targetFps == null ? 'fps 未上报' : '${adaptive.targetFps} fps',
      adaptive.targetWidth == null ? '宽度未上报' : '宽 ${adaptive.targetWidth}',
    ];
    rows.add(('自适应目标', targets.join(' · ')));
    rows.add(('最近降档', adaptive.lastDowngradeReason ?? '本会话还没降过档'));
  } else {
    rows.add(('自适应目标', '未上报'));
  }

  return QualityDiagnosticsData(rows: rows, warns: warns);
}
