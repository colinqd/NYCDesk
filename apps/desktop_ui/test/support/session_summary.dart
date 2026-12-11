// 控制面板用例共用的会话快照（`SessionSummary` 的构造在三个测试文件里各写过一遍）。
//
// 抽出来的理由：控制面板的入参形状变了（加 `audio` / `hostAudio`）时，三个文件里的
// 副本要同步改；而门禁的重复体积也把这几份算成复制。夹具只描述"一条已连接的本地会话"，
// 不含断言 —— 各文件自己想验什么仍写在各自文件里。

import 'package:nycdesk_desktop_ui/src/pairing/pairing_gateway.dart';

/// 一条已经跑起来的本地会话：1920x1080、已注册纹理、TLS 传输、开发信任值。
const SessionSummary kSession = SessionSummary(
  host: '127.0.0.1',
  port: 47777,
  deviceName: '原生会话（FFI v1）',
  transport: SessionTransport.tls,
  pinSourceLabel: '开发信任值',
  nativeBacked: true,
  textureId: 7,
  textureRegistered: true,
  sessionRunning: true,
  persistent: true,
  remoteWidth: 1920,
  remoteHeight: 1080,
);
