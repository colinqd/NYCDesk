// 监听端口与「对方怎么连我」的拼装规则：设置页输入框、被控页的地址行、主控端的连接串
// 三处说的是同一件事，所以口径只能有一份。
//
// 为什么单拎一层：端口只有一个默认值（7812），而「留空」与「0」是两件事 —— 留空 =
// 用默认端口；0 没有语义（宿主 `--serve` 拒绝端口 0，会直接 `exit code=2`）。文案若还
// 留着"0 = 自动分配"，用户会以为换个端口就能避免冲突，实际两次启动都在抢 7812。

import 'package:flutter/foundation.dart' show visibleForTesting;

import '../connect/connect_string.dart' show formatPairCode;

/// 本机被控端默认监听的端口。设置页、被控页、启动参数三处都从这里取。
///
/// 宿主 `--serve` 要求固定端口（端口每次变，对方记不住地址），所以这个值也是"留空"
/// 与"历史遗留的 0"的唯一落点。
const int kListenPortDefault = 7812;

/// 一个端口值能不能直接交给宿主。0 不在其中：它既不是"随机"也不是"默认"。
bool isValidListenPort(int port) => port >= 1 && port <= 65535;

/// 设置里的端口值落到哪个端口。合法值原样返回，0/越界（旧设置文件、手改的 JSON）落到默认 7812。
int effectiveListenPort(int configured) =>
    isValidListenPort(configured) ? configured : kListenPortDefault;

/// 输入框下面那一行：只说「留空会发生什么」——它决定用户填不填。
///
/// 为什么不再把三句话都摆在这儿：设置页与被控页的输入框下面压着 3–4 行说明时，
/// 「应用 / 保存」按钮被挤到注意力之外。为什么不能随机、改完何时生效属于理解，
/// 收进输入框右侧的问号（[kListenPortExplanation]），两页共用同一份。
const String kListenPortHelperText = '留空 = 默认端口 $kListenPortDefault。';

/// 输入框问号里的解释：范围、为什么不能随机、改完何时生效。
const String kListenPortExplanation =
    '也可以填 1–65535 之间的固定端口。宿主不接受随机端口'
    '（端口每次变，对方记不住地址），固定端口被占用时被控会启动失败。'
    '改完要重新「开启监听」才换端口。';

/// 保存被拦时的原因。与 [kListenPortHelperText] / [kListenPortExplanation] 同一套说法，
/// 不另起一句"自动分配"。
const String kListenPortErrorText = '监听端口必须是 1–65535；留空 = 默认端口 $kListenPortDefault。'
    '不要填 0：0 既不是随机端口也不是默认端口';

/// 解析输入框；null = 不合法（0、负数、超范围、非数字）。
///
/// **空串是合法的**，落到默认端口：用户把输入框清空的意图就是"用默认值"，不是"我填错了"。
int? parseListenPort(String raw) {
  final String text = raw.trim();
  if (text.isEmpty) {
    return kListenPortDefault;
  }
  final int? value = int.tryParse(text);
  if (value == null || !isValidListenPort(value)) {
    return null;
  }
  return value;
}

/// 一个端口值的一句话结论（设置页回显、被控页端口行）。
@visibleForTesting
String listenPortSummary(int port) =>
    isValidListenPort(port) ? '$port' : '默认端口 $kListenPortDefault';

/// 宿主报回的真实端口能不能拼进地址：null / 0 / 越界一律不给。
///
/// 单独一层是因为"宿主没报端口"与"宿主报了 0"在界面上的正确表现相同（不显示地址），
/// 而漏掉任何一边都会拼出 `192.168.1.5:0` 这种看起来能连、实际拨不通的串。
int? portForAddressRows(int? reported) =>
    reported != null && isValidListenPort(reported) ? reported : null;

/// 宿主还没报端口时地址区要说的话（不给一个拨不通的地址）。
const String kNoReportedPortNotice =
    '宿主还没有报告端口（未启动，或还在绑定端口），这里先不显示地址；'
    '点「开启监听」后宿主报回真实端口，地址就会出现在这里';

/// 改端口后必须重启宿主：正在跑的进程还占着老端口，设置里改了也不会自己搬。
///
/// 返回 null = 一致，不用打扰用户。比较的是**实际生效值**（0 → 7812），
/// 否则"把 7812 改成 0"会被当成区间改动。
String? listenPortRestartNotice({required int configured, required int actual}) {
  final int wanted = effectiveListenPort(configured);
  if (wanted == actual) {
    return null;
  }
  return '设置里的端口是 $wanted，但当前宿主还在听 $actual：'
      '端口只在下一次「开启监听」时生效。请先「$kRestartHostLabel」再重新允许，'
      '或点「$kRestartNowLabel」一步做完。';
}

/// 重启动作在界面上的名字（提示文案引用它，改了这里两处一起变）。
const String kRestartHostLabel = '断开被控';

/// 一键"断开 → 用新端口重新允许"的按钮名字。
const String kRestartNowLabel = '立即重启被控';

/// 宿主 stderr 里那行 `host: 监听 <addr>:<port> 失败（<Status>）` 的内容。
///
/// 端口被占时宿主 `--serve` 不会退出，而是一直退避重试；界面若只等 `port=`，就会停在
/// 「注册中」——用户看到的是"点了开启监听，一直转圈"，而真相是另一个进程占着 7812。
class ListenPortFailure {
  const ListenPortFailure({required this.port, required this.reason});

  final int port;

  /// 宿主报的 `Status` 名（如 `IoError`）。宿主分不出"被别的进程占着"和"没权限绑定"，
  /// 所以这里只照抄它说的，不替它编原因。
  final String reason;

  @override
  bool operator ==(Object other) =>
      other is ListenPortFailure && other.port == port && other.reason == reason;

  @override
  int get hashCode => Object.hash(port, reason);
}

/// 从宿主 stderr 的一行里读出监听失败。不匹配返回 null（不猜）。
///
/// 格式来自 `native/common/src/session/host_runner.cpp`：
///   `host: 监听 0.0.0.0:7812 失败（IoError）`
ListenPortFailure? parseHostListenFailure(String line) {
  final String text = line.trim();
  if (!text.contains('监听 ') || !text.contains('失败（')) {
    return null;
  }
  final RegExpMatch? match =
      RegExp(r'监听\s+(\S+)\s+失败（([^）]*)）').firstMatch(text);
  if (match == null) {
    return null;
  }
  final String address = match.group(1) ?? '';
  final int colon = address.lastIndexOf(':');
  if (colon <= 0) {
    return null;
  }
  final int? port = int.tryParse(address.substring(colon + 1));
  final String reason = (match.group(2) ?? '').trim();
  if (port == null || !isValidListenPort(port) || reason.isEmpty) {
    return null;
  }
  return ListenPortFailure(port: port, reason: reason);
}

/// 「端口 7812 已被占用（宿主报告 IoError）」——一句说清是哪个端口、宿主报了什么。
String listenPortFailureText(int port, String reason) =>
    '端口 $port 已被占用（宿主报告 $reason）';

/// 冲突之后用户能做的两件事。不承诺"马上会好"：宿主的重试是它自己的事。
const String kListenPortFailureHint =
    '宿主会自动重试；换成别的端口后点「$kRestartNowLabel」，或先关掉占用这个端口的程序。';

/// 裸 IPv6 字面量：主机名/域名不会有冒号，所以"含冒号"就够判。
bool isIpv6Literal(String host) => host.trim().contains(':');

/// `主机:端口`。IPv6 字面量必须加方括号，否则最后一个冒号会被当成端口分隔符。
String formatHostPort(String host, int port) {
  final String trimmed = host.trim();
  if (trimmed.startsWith('[') && trimmed.endsWith(']')) {
    return '$trimmed:$port';
  }
  return isIpv6Literal(trimmed) ? '[$trimmed]:$port' : '$trimmed:$port';
}

/// 主控端的「连接与配对」能不能收这个 host。
///
/// 不能：`parseServerAddress` 明确拒绝 `[` 开头的 IPv6 字面量（端点层的 host 校验不接受
/// 带冒号的值）。这里是**同一判据的下游**，不是新规则——给一个粘过去必然报错的地址，
/// 比不给更糟。
bool controllerAcceptsHost(String host) => !isIpv6Literal(host);

/// 「配对码@主机:端口」——主控端能整条粘进输入框的唯一形态。
///
/// 缺码、缺地址、端口越界一律返回 null：拼一条半成品粘过去只会得到一句错误文案，
/// 用户分不清是地址错还是码错。
String? connectString({
  required String? pairCode,
  required String host,
  required int port,
}) {
  final String code = (pairCode ?? '').trim();
  if (code.isEmpty || host.trim().isEmpty || port <= 0 || port > 65535) {
    return null;
  }
  // IPv6 字面量不拼：主控端的解析器收不了，拼出来就是一条"粘过去必然报错"的串。
  if (!controllerAcceptsHost(host)) {
    return null;
  }
  // 大写与分组交给 connect_string 的同一份格式化：粘到主控端后它还会被规范化一次，
  // 所以这里只负责"看起来和别处一样"。
  return '${formatPairCode(code.toUpperCase())}@${formatHostPort(host, port)}';
}

/// 多网卡时一次复制全部候选，一行一条（主控端那边一条不对还有下一条）。
String? connectStrings({
  required String? pairCode,
  required Iterable<String> hosts,
  required int port,
}) {
  final List<String> lines = <String>[
    for (final String host in hosts)
      if (controllerAcceptsHost(host))
        if (connectString(pairCode: pairCode, host: host, port: port) case final String line)
          line,
  ];
  return lines.isEmpty ? null : lines.join('\n');
}

/// 没有可被局域网访问的地址时，界面要说的话（不给一个拨不通的地址）。
const String kNoLanAddressNotice =
    '本机没有可被局域网访问的地址（只有回环或虚拟网卡时不列），请检查网络连接后重试';
