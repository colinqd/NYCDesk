// 连接页的信息架构：本机角色（主控端 / 被控端）× 连接方式（直连 / 信令服务器）。
//
// 为什么要有这一份纯模型：三端要同一套骨架、同一套文案（docs/ui-ia.md §3），
// 但每端**今天真的能做什么**不同 —— Android 只能主控 + 信令，桌面端只能直连且能当被控端。
// 把「能力」作为数据传进来，页面结构就只有一份实现，不会出现「入口画出来了，按下去没人接」。
//
// 与 Android 的 `ConnectScreen.kt` 一一对应：改一边必须改另一边，表驱动测试也是同一张表
// （角色 2 × 方式 2 × 两张能力表）。
//
// 零 Flutter 依赖（只有 const/enum/字符串）：`flutter test` 直接跑。

/// 本机在这条会话里的角色。副标题解释「我是谁」，不让人靠猜。
enum LinkRole {
  controller('主控端', '我在控制别人'),
  controlled('被控端', '允许别人控制我');

  const LinkRole(this.label, this.tagline);

  final String label;
  final String tagline;
}

/// 连接方式。两种方式**不是同一个输入框的不同格式**：直连要对方地址，信令要服务器。
enum LinkMode {
  direct('直连', '不经服务器，直接填对方地址'),
  signaling('信令服务器', '经服务器找到对方');

  const LinkMode(this.label, this.tagline);

  final String label;
  final String tagline;
}

/// 各方式需要的字段。顺序就是界面上的顺序。
enum LinkField {
  peerAddress('被控端地址', '例如 192.168.1.10'),
  peerPort('端口', '例如 7812'),
  server('服务器', '例如 signal.example.com:8443'),
  pairingCode('配对码', '例如 ABCD-1234'),
  localPort('本机端口', '例如 7812');

  const LinkField(this.label, this.hint);

  final String label;
  final String hint;
}

/// 状态区只有这四个词（三端共用），细节跟在冒号后面。
enum LinkPhase {
  idle('未连接'),
  connecting('连接中'),
  connected('已连接'),
  failed('失败');

  const LinkPhase(this.label);

  final String label;
}

/// 一个平台今天的能力表 —— 记录**已实现并验证过**的路径，不是路线图。
class LinkCapability {
  const LinkCapability({
    required this.name,
    required this.controllerDirect,
    required this.controllerSignaling,
    required this.controlledDirect,
    required this.controlledSignaling,
    required this.summary,
  });

  /// 端名（写进「本端暂不支持…」那句原因里）。
  final String name;
  final bool controllerDirect;
  final bool controllerSignaling;
  final bool controlledDirect;
  final bool controlledSignaling;

  /// 缺口的一句人话解释；同端的各个入口共用，避免三处各说各的。
  final String summary;

  bool supports(LinkRole role, LinkMode mode) {
    switch (role) {
      case LinkRole.controller:
        return mode == LinkMode.direct ? controllerDirect : controllerSignaling;
      case LinkRole.controlled:
        return mode == LinkMode.direct ? controlledDirect : controlledSignaling;
    }
  }

  /// 这个角色在本端有没有任何一条可用路径（整端没做与某方式没做要分开说）。
  bool supportsRole(LinkRole role) =>
      supports(role, LinkMode.direct) || supports(role, LinkMode.signaling);
}

/// 桌面端今天的事实：主控与被控端、直连与信令，四条路都成立。
///
/// 「主控端 / 信令」自 NYCD-178 起是 true：FFI 多了 `nycdesk_connect_via_signaling`
/// （dial → lookup → 候选 → 建会话），走的是 CLI 早就有的那条实现。
/// 「被控端 / 信令」一直是 true：宿主启动时挂上信令就会注册（`controlled_host.dart` 的
/// `--signal` 系列参数），界面上的「信令：已注册／未启用」就是它。
const LinkCapability kDesktopCapability = LinkCapability(
  name: '桌面端',
  controllerDirect: true,
  controllerSignaling: true,
  controlledDirect: true,
  controlledSignaling: true,
  summary: '桌面端主控与被控在直连、信令服务器两种方式下都可用。',
);

/// Android 今天的事实（与 `ConnectScreen.Capability.ANDROID` 同一份，用于跨端一致性测试）。
const LinkCapability kAndroidCapability = LinkCapability(
  name: 'Android 端',
  controllerDirect: false,
  controllerSignaling: true,
  controlledDirect: false,
  controlledSignaling: false,
  summary: 'Android 端目前只能作为主控端、经信令服务器连接；直连与被控端还未实现。',
);

/// 本方式不可用时的出路。只指向**同一角色下真的可用**的另一种方式。
class LinkAlt {
  const LinkAlt(this.label, this.mode);

  final String label;
  final LinkMode mode;
}

/// 一次渲染需要的全部决定。
class LinkPlan {
  const LinkPlan({
    required this.role,
    required this.mode,
    required this.fields,
    required this.primaryLabel,
    required this.primaryEnabled,
    required this.notice,
    required this.alt,
    required this.details,
  });

  final LinkRole role;
  final LinkMode mode;
  final List<LinkField> fields;

  /// 每屏只有一个主操作；不可用时是「本端暂不支持」并且禁用。
  final String primaryLabel;
  final bool primaryEnabled;

  /// 不可用时那句原因（含「本端暂不支持」与缺口说明）；可用时为 null。
  final String? notice;
  final LinkAlt? alt;

  /// 「详情」（pin、端点、诊断）只在本方式可用时给。
  final bool details;
}

const String kUnsupportedLabel = '本端暂不支持';

/// 角色 × 方式 → 这次要显示什么。判断只有这一份，页面不许再写一遍 if。
LinkPlan planFor(LinkRole role, LinkMode mode, LinkCapability capability) {
  final bool supported = capability.supports(role, mode);
  final LinkMode other = mode == LinkMode.direct ? LinkMode.signaling : LinkMode.direct;
  final LinkAlt? alt = (!supported && capability.supports(role, other))
      ? LinkAlt('改用${other.label}', other)
      : null;
  // 角色级的缺口优先：Android 被控端整端没做，说「这个方式不支持」会把话说小。
  String? notice;
  if (!supported) {
    if (!capability.supportsRole(role)) {
      notice = '$kUnsupportedLabel${role.label}：${capability.summary}';
    } else {
      notice = '$kUnsupportedLabel${mode.label}：${capability.summary}'
          '${alt == null ? '' : ' 本次请${alt.label}。'}';
    }
  }
  return LinkPlan(
    role: role,
    mode: mode,
    fields: fieldsFor(role, mode),
    primaryLabel: supported ? primaryLabelFor(role) : kUnsupportedLabel,
    primaryEnabled: supported,
    notice: notice,
    alt: alt,
    details: supported,
  );
}

/// 每个角色 × 方式只列它真正需要的字段：多列一个就是让用户去理解不存在的概念。
List<LinkField> fieldsFor(LinkRole role, LinkMode mode) {
  switch (role) {
    case LinkRole.controller:
      return mode == LinkMode.direct
          ? const <LinkField>[LinkField.peerAddress, LinkField.peerPort, LinkField.pairingCode]
          : const <LinkField>[LinkField.server, LinkField.pairingCode];
    case LinkRole.controlled:
      return mode == LinkMode.direct
          ? const <LinkField>[LinkField.localPort, LinkField.pairingCode]
          : const <LinkField>[LinkField.server, LinkField.pairingCode];
  }
}

/// 每屏只有一个主操作，角色决定它的名字。
String primaryLabelFor(LinkRole role) {
  switch (role) {
    case LinkRole.controller:
      return '连接';
    case LinkRole.controlled:
      return '开始允许被控';
  }
}

/// 状态区一行字：四个状态词 + 可选的细节（「连接中：正在核实配对码」）。
String statusLine(LinkPhase phase, [String? detail]) =>
    (detail == null || detail.isEmpty) ? phase.label : '${phase.label}：$detail';
