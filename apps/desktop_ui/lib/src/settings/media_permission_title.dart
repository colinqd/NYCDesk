// 「允许主控端查看本机摄像头 / 听本机麦克风」这两行的标题：标题 + 一个问号。
//
// 为什么抽成一个组件而不是两页各写一遍：这两行在设置页与被控页是同一个字段、同一份文案，
// 标题行的形状（文字 + 问号）也必须一样 —— 一处忘了带问号，用户就只会在其中一页看到
// 「开启到底等于允许什么」「改完什么时候生效」。问号本体复用 shell/info_tip.dart。

import 'package:flutter/material.dart';

import '../shell/info_tip.dart';

/// 媒体授权开关的标题行：左边是标题，右边是收着解释的问号。
class MediaPermissionTitle extends StatelessWidget {
  const MediaPermissionTitle({
    super.key,
    required this.title,
    required this.help,
    required this.tipKey,
  });

  final String title;

  /// 收进问号的说明（[kAllowRemoteCameraHelp] / [kAllowRemoteAudioHelp]）。
  final String help;

  /// 两页的 Key 不同：测试要能分别指着「设置页那一枚」和「被控页那一枚」说话。
  final Key tipKey;

  @override
  Widget build(BuildContext context) {
    return Row(
      mainAxisSize: MainAxisSize.min,
      children: <Widget>[
        Flexible(child: Text(title)),
        const SizedBox(width: 6),
        InfoTip(key: tipKey, message: help),
      ],
    );
  }
}
