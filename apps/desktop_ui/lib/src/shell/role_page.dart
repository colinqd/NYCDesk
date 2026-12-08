// 角色选择页（新首页，规格 §4.1）：hero + 两张 role-card，点击切页。
//
// 为什么要有这一页：ycdesk 的第一屏先问"你要控制别人，还是让别人控制你"，
// 而不是直接甩一张连接表单。NYCDesk 原来默认停在主控端，被控端要用户自己在导航里找，
// 于是"我点了允许被控为什么对面连不上"这类问题里，一半的人根本没打开过被控页。
//
// 这一页不做任何授权：点卡片只是切页，真正的允许仍然在被控页上手动点一次。

import 'package:flutter/material.dart';

import '../theme/components.dart';
import '../theme/desktop_theme.dart';
import 'app_info.dart';
import 'app_shell.dart' show ShellTab;

class RolePage extends StatelessWidget {
  const RolePage({super.key, required this.onSelect});

  /// 选好角色之后切到哪一页（由壳执行，页面不去碰导航状态）。
  final ValueChanged<ShellTab> onSelect;

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    return AppPageBody(
      children: <Widget>[
        Padding(
          padding: const EdgeInsets.only(top: 16, bottom: 8),
          child: Column(
            children: <Widget>[
              Container(
                width: 52,
                height: 52,
                alignment: Alignment.center,
                decoration: BoxDecoration(
                  color: kSidebarActive,
                  borderRadius: BorderRadius.circular(kRadiusLg),
                ),
                child: Text(
                  kAppMark,
                  style: uiText(size: 20, weight: FontWeight.w800, color: kSurface),
                ),
              ),
              const SizedBox(height: 12),
              Text(kAppName, style: theme.textTheme.headlineLarge),
              const SizedBox(height: 6),
              Text(kAppTagline, style: theme.textTheme.bodyMedium?.copyWith(color: kTextSecondaryAa)),
            ],
          ),
        ),
        Center(
          child: ConstrainedBox(
            constraints: const BoxConstraints(maxWidth: 560),
            // 两张卡等高：IntrinsicHeight 先把行高算出来，再由 stretch 拉平。
            // 外层是 SingleChildScrollView（高度无界），Row 直接 stretch 会拿不到高度。
            child: IntrinsicHeight(
              child: Row(
                crossAxisAlignment: CrossAxisAlignment.stretch,
                  children: <Widget>[
                  Expanded(
                    child: _RoleCard(
                      cardKey: const Key('roleCardController'),
                      icon: Icons.mouse_outlined,
                      title: '主控端',
                      description: '控制其他电脑：填对方地址与配对码就能连。',
                      onTap: () => onSelect(ShellTab.control),
                    ),
                  ),
                  const SizedBox(width: 16),
                  Expanded(
                    child: _RoleCard(
                      cardKey: const Key('roleCardControlled'),
                      icon: Icons.desktop_windows_outlined,
                      title: '被控端',
                      description: '让其他电脑控制本机：启动监听，把配对码念给对方。',
                      onTap: () => onSelect(ShellTab.controlled),
                    ),
                  ),
                ],
              ),
            ),
          ),
        ),
      ],
    );
  }
}

class _RoleCard extends StatelessWidget {
  const _RoleCard({
    required this.cardKey,
    required this.icon,
    required this.title,
    required this.description,
    required this.onTap,
  });

  final Key cardKey;
  final IconData icon;
  final String title;
  final String description;
  final VoidCallback onTap;

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    return AppTappable(
      key: cardKey,
      borderRadius: kRadiusLg,
      semanticLabel: title,
      onTap: onTap,
      child: Container(
        padding: const EdgeInsets.symmetric(horizontal: 20, vertical: 26),
        decoration: BoxDecoration(
          color: theme.colorScheme.surfaceContainerLow,
          borderRadius: BorderRadius.circular(kRadiusLg),
          border: Border.all(color: theme.colorScheme.outline, width: 2),
          boxShadow: kCardShadow,
        ),
        child: Column(
          children: <Widget>[
            Icon(icon, size: 34, color: theme.colorScheme.primary),
            const SizedBox(height: 12),
            Text(title, style: theme.textTheme.headlineSmall),
            const SizedBox(height: 8),
            Text(
              description,
              textAlign: TextAlign.center,
              style: theme.textTheme.bodyMedium?.copyWith(color: kTextSecondaryAa),
            ),
          ],
        ),
      ),
    );
  }
}
