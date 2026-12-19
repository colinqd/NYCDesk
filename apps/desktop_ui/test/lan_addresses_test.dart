// 本机地址探测：按**适配器**分类，再按网段挑地址（用户 2026-12-19 04:59）。
//
// 两件事必须分开测：虚拟网卡与物理网卡上的 172.x 长得一模一样，只有名字能分开；
// 而 192.168.1.5 与 127.0.0.1 的差别在地址本身。混成一坨时，"WSL 的地址不该出现"
// 这条就会退化成一个谁也说不清的口径。
//
// 反面素材来自真机：172.30.64.1（WSL）、172.30.96.1（另一个 vEthernet）被列成
// "局域网地址"。所以这里的用例先断言它们**消失**，再断言真地址还在——只测前者的话，
// 一个什么都不返回的版本也能全绿。

import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/controlled/lan_addresses.dart';

LanAdapter adapter(String name, List<String> addresses) => LanAdapter(
      name,
      <InternetAddress>[for (final String address in addresses) InternetAddress(address)],
    );

void main() {
  group('地址级过滤（原有口径，逐条保留）', () {
    test('过滤回环、APIPA、通配与组播', () {
      final List<InternetAddress> input = <InternetAddress>[
        InternetAddress('127.0.0.1'),
        InternetAddress('169.254.12.34'),
        InternetAddress('0.0.0.0'),
        InternetAddress('224.0.0.1'),
        InternetAddress('192.168.110.228'),
      ];
      expect(lanIpv4(input), <String>['192.168.110.228']);
    });

    test('家用网段优先，重复只留一条，非 IPv4 忽略', () {
      final List<InternetAddress> input = <InternetAddress>[
        InternetAddress('8.8.8.8'),
        InternetAddress('10.0.0.5'),
        InternetAddress('192.168.110.228'),
        InternetAddress('172.20.0.9'),
        InternetAddress('192.168.110.228'),
        InternetAddress('fe80::1'),
      ];
      expect(
        lanIpv4(input),
        <String>['192.168.110.228', '10.0.0.5', '172.20.0.9', '8.8.8.8'],
      );
    });

    test('探测不到就返回空表，不拿回环顶上', () {
      expect(lanIpv4(<InternetAddress>[InternetAddress('127.0.0.1')]), isEmpty);
      expect(lanIpv4(const <InternetAddress>[]), isEmpty);
    });

    test('limit 限制条数', () {
      final List<InternetAddress> input = <InternetAddress>[
        InternetAddress('192.168.1.2'),
        InternetAddress('10.0.0.2'),
        InternetAddress('172.16.0.2'),
        InternetAddress('8.8.8.8'),
        InternetAddress('1.1.1.1'),
      ];
      expect(lanIpv4(input, limit: 2), <String>['192.168.1.2', '10.0.0.2']);
    });
  });

  group('哪块网卡算虚拟（只认名字，不猜网段）', () {
    test('Windows：vEthernet / WSL / Hyper-V / VMware / VirtualBox / 回环伪接口',
        () {
      for (final String name in <String>[
        'vEthernet (WSL)',
        'vEthernet (Default Switch)',
        'WSL',
        'Hyper-V Virtual Ethernet Adapter',
        'VMware Network Adapter VMnet8',
        'VMnet1',
        'VirtualBox Host-Only Network',
        'Docker Desktop',
        'Npcap Loopback Adapter',
        'Teredo Tunneling Pseudo-Interface',
        'isatap.example.com',
        'Loopback Pseudo-Interface 1',
      ]) {
        expect(isVirtualAdapter(name), isTrue, reason: '$name 是虚拟/回环口');
      }
    });

    test('Linux：docker0 / veth / br- / virbr / cni / flannel / lo', () {
      for (final String name in <String>[
        'docker0',
        'veth1a2b3c',
        'br-9f8e7d',
        'virbr0',
        'cni0',
        'flannel.1',
        'lo',
        'lo0',
      ]) {
        expect(isVirtualAdapter(name), isTrue, reason: '$name 是虚拟/回环口');
      }
    });

    test('真实网卡与真实 VPN 一律保留（挡掉它们等于把可用通路关掉）', () {
      for (final String name in <String>[
        '以太网',
        'WLAN',
        'Ethernet',
        'Wi-Fi',
        'eth0',
        'enp3s0',
        'wlan0',
        'tun0',
        'tap0',
        'wg0',
        'tailscale0',
        'utun3',
      ]) {
        expect(isVirtualAdapter(name), isFalse, reason: '$name 是对端可能连到的通路');
      }
    });
  });

  group('挑地址：分类先于网段', () {
    test('物理网卡 + WSL：只留物理那块，172.30.x 不出现', () {
      final LanAddresses picked = lanIpv4FromInterfaces(<LanAdapter>[
        adapter('以太网', <String>['192.168.1.10']),
        adapter('vEthernet (WSL)', <String>['172.30.64.1']),
        adapter('vEthernet (Default Switch)', <String>['172.30.96.1']),
      ]);

      expect(picked.addresses, <String>['192.168.1.10']);
      expect(picked.virtualOnly, isFalse);
    });

    test('真实的 172.16/12 办公网还在：过滤按网卡名，不按网段', () {
      final LanAddresses picked = lanIpv4FromInterfaces(<LanAdapter>[
        adapter('以太网', <String>['172.20.8.31']),
        adapter('vEthernet (WSL)', <String>['172.30.64.1']),
      ]);

      expect(picked.addresses, <String>['172.20.8.31'],
          reason: '172.16/12 是合法私网：靠网段猜会把整个公司网一起误杀');
    });

    test('只找到虚拟网卡：兜底列出来并标 virtualOnly', () {
      final LanAddresses picked = lanIpv4FromInterfaces(<LanAdapter>[
        adapter('vEthernet (WSL)', <String>['172.30.64.1']),
      ]);

      expect(picked.addresses, <String>['172.30.64.1']);
      expect(picked.virtualOnly, isTrue, reason: '界面据此自报"对端通常连不到"');
    });

    test('一块网卡都没有：空表、不标 virtualOnly、不拿回环顶上', () {
      final LanAddresses picked = lanIpv4FromInterfaces(const <LanAdapter>[]);
      expect(picked.addresses, isEmpty);
      expect(picked.virtualOnly, isFalse);
    });

    test('地址级判定照旧：回环 / APIPA / 通配 / 组播 / IPv6 都不列', () {
      final LanAddresses picked = lanIpv4FromInterfaces(<LanAdapter>[
        adapter('以太网', <String>[
          '127.0.0.1',
          '169.254.10.20',
          '0.0.0.0',
          '224.0.0.1',
          'fe80::1',
        ]),
      ]);
      expect(picked.addresses, isEmpty);
      expect(picked.virtualOnly, isFalse, reason: '这不是"只有虚拟网卡"，是没有可用地址');
    });

    test('同一地址出现在多块网卡上只留一条；私网优先级排序', () {
      final LanAddresses picked = lanIpv4FromInterfaces(<LanAdapter>[
        adapter('以太网', <String>['10.1.2.3']),
        adapter('WLAN', <String>['10.1.2.3', '192.168.1.5', '100.64.9.9']),
      ]);

      expect(picked.addresses.first, '192.168.1.5', reason: '192.168/16 最可能是家用网段');
      expect(picked.addresses.where((String a) => a == '10.1.2.3'), hasLength(1));
      expect(picked.addresses, contains('100.64.9.9'));
    });
  });

  test('limit 在适配器这一层同样生效：只留最可能的那几条', () {
    final LanAddresses picked = lanIpv4FromInterfaces(<LanAdapter>[
      adapter('以太网', <String>['8.8.8.8']),
      adapter('WLAN', <String>['192.168.1.2', '10.0.0.2', '172.16.0.2']),
    ], limit: 2);

    expect(picked.addresses, <String>['192.168.1.2', '10.0.0.2']);
  });
}
