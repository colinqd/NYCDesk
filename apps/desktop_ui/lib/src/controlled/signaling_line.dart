// 信令那一行只有**一个**状态，而状态之间必须互斥。
//
// 事故（NYCD-168 截图复核）：`地址 ?? '(未配置)'` 与 `_controlledSignalingWord()` 是两段独立拼接，
// 各自为真、组合起来是假话——宿主报了 `state=online` 而界面没拿到地址时，同一句里出现
// 「(未配置)（已注册）」，用户无从判断到底挂没挂。所以这里把「拿到的事实」压成一句话：
// 先定状态，再由状态决定说什么，绝不再把两个兜底串接在一起。

import 'package:flutter/foundation.dart' show visibleForTesting;

import 'controlled_host.dart' show ControlledSignalingLinkState;

/// 状态的**一个词**（可用性着色、路由行用）。词与词互斥，永远不同时出现两个。
@visibleForTesting
String signalingStateWord(ControlledSignalingLinkState? state) {
  switch (state) {
    case ControlledSignalingLinkState.online:
      return '已注册';
    case ControlledSignalingLinkState.reconnecting:
      return '注册中';
    case ControlledSignalingLinkState.stopped:
      return '已停止';
    case ControlledSignalingLinkState.disabled:
      return '未启用';
    case null:
      return '注册中';
  }
}

/// 「信令」这一行的整句（不含「信令：」前缀，调用方自己带上下文）。
///
/// 四种互斥状态，各自只说自己的事：
///   未配置 → 本次没挂信令 + 主控端只能直连；
///   注册中 → 正在注册到 <地址>（第 N 次，约 X 秒后，原因）；
///   已注册 → 已注册到 <地址>；
///   已停止 / 失败 → 已停止（原因），或注册失败（原因）。
///
/// 地址缺失时**不写"(未配置)"**：那时配置是真的存在（否则不会有注册动作），
/// 只是宿主没把地址报上来——说「宿主未报告服务器地址」才是事实。
String controlledSignalingLine({
  required String? address,
  required ControlledSignalingLinkState? state,
  int attempt = 0,
  Duration? retryRemaining,
  String? reason,
  String? fileError,
}) {
  final String? server = (address == null || address.trim().isEmpty) ? null : address.trim();
  final String why = (reason == null || reason.trim().isEmpty) ? '' : '；原因 $reason';
  switch (state) {
    case ControlledSignalingLinkState.disabled:
      // 本次启动没挂信令：这是唯一能说"未启用"的状态，且此时不提任何地址。
      return '未启用（本次启动没挂信令，主控端只能直连）';
    case ControlledSignalingLinkState.online:
      return server == null
          ? '已注册（宿主未报告服务器地址）'
          : '已注册到 $server';
    case ControlledSignalingLinkState.stopped:
      return server == null ? '已停止$why' : '已停止：原注册到 $server$why';
    case ControlledSignalingLinkState.reconnecting:
      final int seconds =
          retryRemaining == null ? 0 : (retryRemaining.inMilliseconds / 1000).ceil();
      final String when = seconds <= 0 ? '正在重试' : '约 $seconds 秒后重试';
      final String tries = attempt > 0 ? '第 $attempt 次' : '';
      if (server == null) {
        return '注册失败，正在重试（$tries$when$why；宿主未报告服务器地址）';
      }
      return '正在注册到 $server（$tries$when$why）';
    case null:
      // 还没收到宿主的状态行。**不许说未启用**（用户 2026-12-18 报的假状态）：
      // null 的含义是"宿主还没说过"，与宿主明确说过 disabled 是两件事。
      //   「未启用」只允许出现在 disabled 那一档 —— 它是宿主的原话，
      //   而"还没收到"可能只是启动中的那两秒，或者接管/旧壳起的宿主不肯报。
      if (server != null) {
        return '正在注册到 $server（宿主尚未报告结果）';
      }
      if (fileError != null && fileError.trim().isNotEmpty) {
        return '未配置（$fileError）';
      }
      return '状态未知：宿主还没有报告信令状态（本次可能没挂信令，也可能还在注册）';
  }
}
