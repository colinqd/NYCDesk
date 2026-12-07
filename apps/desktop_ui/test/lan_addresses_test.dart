import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/controlled/lan_addresses.dart';

// 本体：被控页要告诉用户「对方该连哪个地址」。列错了就是把"连不上"写进界面，
// 所以回环/APIPA/通配/组播必须被挡掉，家用网段排在前面。
void main() {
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
}
