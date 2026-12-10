// 连接页「角色 × 连接方式」的表驱动断言（docs/ui-ia.md §3）。
//
// 与 Android 的 `ConnectScreenTest` 是同一张表：两张能力表 × 角色 2 × 方式 2。
// 三端要同一套结构、同一套文案，判断就必须是同一份数据，而不是各端各写一遍 if。

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/connect/link_mode.dart';

void main() {
  /// 一组期望值。字段用 list 比较而不是 containsAll：多显示的字段同样是错。
  void assertRow(LinkCapability capability, LinkRole role, LinkMode mode, {
    required bool supported,
    required List<LinkField> fields,
    required String primaryLabel,
    LinkMode? altMode,
  }) {
    final LinkPlan plan = planFor(role, mode, capability);
    final String where = '${capability.name}/${role.label}/${mode.label}';
    expect(plan.fields, fields, reason: '$where 字段');
    expect(plan.primaryEnabled, supported, reason: '$where 支持与否');
    expect(plan.primaryLabel, primaryLabel, reason: '$where 主操作文案');
    expect(plan.alt?.mode, altMode, reason: '$where 出路');
    if (supported) {
      expect(plan.notice, isNull, reason: '$where 可用时不该有说明');
    } else {
      expect(plan.notice, isNotNull, reason: '$where 不可用时必须解释');
      expect(plan.notice, contains('本端暂不支持'), reason: '$where 必须写明本端暂不支持');
      expect(plan.notice, contains(capability.summary), reason: '$where 必须给出原因');
    }
  }

  test('桌面端：主控与被控、直连与信令四条路都成立（NYCD-178 补齐主控的信令）', () {
    assertRow(kDesktopCapability, LinkRole.controller, LinkMode.direct,
        supported: true,
        fields: const <LinkField>[
          LinkField.peerAddress,
          LinkField.peerPort,
          LinkField.pairingCode,
        ],
        primaryLabel: '连接');
    assertRow(kDesktopCapability, LinkRole.controller, LinkMode.signaling,
        supported: true,
        fields: const <LinkField>[LinkField.server, LinkField.pairingCode],
        primaryLabel: '连接');
    assertRow(kDesktopCapability, LinkRole.controlled, LinkMode.direct,
        supported: true,
        fields: const <LinkField>[LinkField.localPort, LinkField.pairingCode],
        primaryLabel: '开始允许被控');
    assertRow(kDesktopCapability, LinkRole.controlled, LinkMode.signaling,
        supported: true,
        fields: const <LinkField>[LinkField.server, LinkField.pairingCode],
        primaryLabel: '开始允许被控');
  });

  test('Android：主控与被控、直连与信令四条路都成立（与 ConnectScreen.kt 同一张表）', () {
    assertRow(kAndroidCapability, LinkRole.controller, LinkMode.direct,
        supported: true,
        fields: const <LinkField>[
          LinkField.peerAddress,
          LinkField.peerPort,
          LinkField.pairingCode,
        ],
        primaryLabel: '连接');
    assertRow(kAndroidCapability, LinkRole.controller, LinkMode.signaling,
        supported: true,
        fields: const <LinkField>[LinkField.server, LinkField.pairingCode],
        primaryLabel: '连接');
    assertRow(kAndroidCapability, LinkRole.controlled, LinkMode.direct,
        supported: true,
        fields: const <LinkField>[LinkField.localPort, LinkField.pairingCode],
        primaryLabel: '开始允许被控');
    assertRow(kAndroidCapability, LinkRole.controlled, LinkMode.signaling,
        supported: true,
        fields: const <LinkField>[LinkField.server, LinkField.pairingCode],
        primaryLabel: '开始允许被控');
  });

  test('「改用另一个方式」这条出路必须真的能走', () {
    for (final LinkCapability capability
        in <LinkCapability>[kDesktopCapability, kAndroidCapability]) {
      for (final LinkRole role in LinkRole.values) {
        for (final LinkMode mode in LinkMode.values) {
          final LinkPlan plan = planFor(role, mode, capability);
          final LinkAlt? alt = plan.alt;
          if (alt == null) {
            continue;
          }
          expect(capability.supports(role, alt.mode), isTrue,
              reason: '${capability.name}/${role.label}/${mode.label} 的出路指向了不可用模式');
          expect(alt.label, '改用${alt.mode.label}', reason: '出路文案与目标模式不一致');
        }
      }
    }
  });

  test('角色级的能力缺口不能被说成「这个方式不支持」', () {
    // 用合成的能力表钉 planFor 的规则：真实出货表（Android）四条路都已打开，
    // 不能再拿它当「整端没做」的样本。
    const LinkCapability noControlled = LinkCapability(
      name: '测试端',
      controllerDirect: true,
      controllerSignaling: true,
      controlledDirect: false,
      controlledSignaling: false,
      summary: '本端没有实现被控端。',
    );
    final LinkPlan plan =
        planFor(LinkRole.controlled, LinkMode.direct, noControlled);
    expect(plan.notice, contains('本端暂不支持被控端'));
  });

  test('两个方式看到的字段集合必须不相交', () {
    for (final LinkRole role in LinkRole.values) {
      final List<LinkField> direct =
          planFor(role, LinkMode.direct, kDesktopCapability).fields;
      final List<LinkField> signaling =
          planFor(role, LinkMode.signaling, kDesktopCapability).fields;
      expect(direct, isNot(contains(LinkField.server)), reason: '直连不该出现服务器字段');
      expect(
        signaling.any((LinkField f) =>
            f == LinkField.peerAddress ||
            f == LinkField.peerPort ||
            f == LinkField.localPort),
        isFalse,
        reason: '信令不该出现直连的对端/本机地址字段',
      );
    }
  });

  test('状态词是三端共用的一套', () {
    expect(statusLine(LinkPhase.idle), '未连接');
    expect(statusLine(LinkPhase.connecting), '连接中');
    expect(statusLine(LinkPhase.connected), '已连接');
    expect(statusLine(LinkPhase.failed), '失败');
    expect(statusLine(LinkPhase.connecting, '正在核实配对码'), '连接中：正在核实配对码');
    expect(statusLine(LinkPhase.failed, '配对码不对'), '失败：配对码不对');
  });
}
