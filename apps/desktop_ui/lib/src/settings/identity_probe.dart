// 设备身份探针：问宿主要「这台机器的身份是什么」，以及重置它。
//
// 为什么不让 Dart 自己读：身份是 Windows CNG 里的一把 P-256 密钥（容器名由身份目录派生、
// 指纹由公钥派生），这套派生规则在 `native/win_media/device_identity.cpp`。
// 在 UI 里再写一遍 = 两套规则，而任何一次走样的表现都是"界面显示的身份不是真正在用的身份"。
// 所以这里只做一件事：起 `nycdesk_host.exe --print-identity`（或 `--reset-identity`）并解析输出。

import 'dart:async';
import 'dart:convert';
import 'dart:io';

import '../controlled/controlled_host.dart';

/// 一次身份查询的结果。
class IdentitySnapshot {
  const IdentitySnapshot({
    this.shortFingerprint,
    this.deviceId,
    this.directory,
    this.containerName,
    this.error,
  });

  /// 短指纹（16 hex）。null = 身份不可用，原因在 [error]。
  final String? shortFingerprint;
  final String? deviceId;

  /// 身份目录与 CNG 密钥容器名（只显示，不提供修改入口）。
  final String? directory;
  final String? containerName;

  /// 不可用/重置失败的原因。文案来自宿主，原样显示。
  final String? error;

  bool get ready => shortFingerprint != null;
}

/// 解析 `--print-identity` 的输出。解析失败一律给 null 字段，绝不猜。
///
/// 输出形状（`native/host/main.cpp`）：
/// ```
/// identity_dir=C:\Users\x\AppData\Local\NYCDesk\identity
/// identity_meta container=NYCDesk.DeviceIdentity.abcd...
/// identity=ready fingerprint=0123456789abcdef device_id=nycdesk-host-0123456789abcdef
/// ```
IdentitySnapshot parseIdentityOutput(Iterable<String> lines) {
  String? fingerprint;
  String? deviceId;
  String? directory;
  String? container;
  String? error;
  for (final String raw in lines) {
    final String line = raw.trim();
    if (line.startsWith('identity_dir=')) {
      directory = line.substring('identity_dir='.length);
      continue;
    }
    if (line.startsWith('identity_meta ')) {
      container = hostLineValue(line, 'container');
      continue;
    }
    if (line.startsWith('identity=ready')) {
      fingerprint = hostLineValue(line, 'fingerprint');
      deviceId = hostLineValue(line, 'device_id');
      continue;
    }
    if (line.startsWith('identity=absent')) {
      error = hostLineValue(line, 'reason') ?? '宿主没有给出原因';
      continue;
    }
    if (line.startsWith('identity=reset-failed')) {
      error = hostLineValue(line, 'reason') ?? '重置失败（宿主没有给出原因）';
    }
  }
  return IdentitySnapshot(
    shortFingerprint: fingerprint,
    deviceId: deviceId,
    directory: directory,
    containerName: container,
    error: fingerprint == null ? (error ?? '宿主没有返回身份信息') : null,
  );
}

/// 身份查询/重置失败（宿主缺失或输出不可解析）。
class IdentityProbeException implements Exception {
  const IdentityProbeException(this.message);

  final String message;

  @override
  String toString() => message;
}

class IdentityProbe {
  IdentityProbe({
    String? appDirectory,
    Map<String, String>? environment,
    this.timeout = const Duration(seconds: 20),
  })  : appDirectory = appDirectory ?? File(Platform.resolvedExecutable).parent.path,
        environment = environment ?? Platform.environment;

  final String appDirectory;
  final Map<String, String> environment;
  final Duration timeout;

  /// 读一次身份。宿主缺失时抛 [IdentityProbeException]（界面据此说明"找不到宿主程序"）。
  Future<IdentitySnapshot> read() async {
    final ProcessResult result = await _run(<String>['--print-identity']);
    final IdentitySnapshot snapshot =
        parseIdentityOutput(const LineSplitter().convert(result.stdout as String));
    if (result.exitCode != 0 && snapshot.error == null) {
      final String stderr = (result.stderr as String).trim();
      return IdentitySnapshot(error: stderr.isEmpty ? '宿主退出码 ${result.exitCode}' : stderr);
    }
    return snapshot;
  }

  /// 读一次身份，失败也返回一张能显示的卡（异常不许直接冲到界面）。
  ///
  /// 被控端与主控端都要在"读不到宿主"时照常显示端口/配对码/原因，
  /// 所以三态（读到 / 不可用 / 读取失败）的收敛只有这一处。
  Future<IdentitySnapshot> readOrError() async {
    try {
      return await read();
    } on IdentityProbeException catch (error) {
      return IdentitySnapshot(error: error.message);
    }
  }

  /// 删除并重建身份（调用方必须先二次确认）。
  ///
  /// 重置后再读一次：界面显示的身份必须是**重置之后真的在用**的那一个，
  /// 而不是重置前读到的旧值。
  Future<IdentitySnapshot> reset() async {
    final ProcessResult result = await _run(<String>['--reset-identity']);
    if (result.exitCode != 0) {
      final String stderr = (result.stderr as String).trim();
      throw IdentityProbeException(
          stderr.isEmpty ? '重置身份失败（宿主退出码 ${result.exitCode}）' : stderr);
    }
    return read();
  }

  Future<ProcessResult> _run(List<String> arguments) async {
    final String? exe = resolveControlledHostExecutable(
      appDirectory: appDirectory,
      environment: environment,
    );
    if (exe == null) {
      throw IdentityProbeException(
          '找不到被控宿主程序（找过：${controlledHostCandidates(appDirectory: appDirectory, environment: environment).join('、')}）');
    }
    final Process process = await Process.start(exe, arguments, environment: environment);
    return collectProcessOutput(process, timeout: timeout);
  }
}

/// 收完一个进程的 stdout/stderr 并等它退出；超时则杀掉并抛 [IdentityProbeException]。
///
/// 为什么不能等 `exitCode` 一完成就取消订阅：Dart 的 exitCode 可能早于管道剩余数据
/// 送达，提前 cancel 会把 `--print-identity` 的输出截断成「宿主没有返回身份信息」。
/// 超时路径同样要在 finally 里取消两条订阅，否则管道订阅泄漏。
Future<ProcessResult> collectProcessOutput(
  Process process, {
  required Duration timeout,
}) async {
  final StringBuffer stdout = StringBuffer();
  final StringBuffer stderr = StringBuffer();
  final StreamSubscription<String> outSub =
      process.stdout.transform(utf8.decoder).listen(stdout.write);
  final StreamSubscription<String> errSub =
      process.stderr.transform(utf8.decoder).listen(stderr.write);
  final Future<void> outDone = outSub.asFuture<void>();
  final Future<void> errDone = errSub.asFuture<void>();
  try {
    final int exitCode = await process.exitCode.timeout(
      timeout,
      onTimeout: () {
        process.kill();
        throw const IdentityProbeException('身份命令超时');
      },
    );
    await Future.wait<void>(<Future<void>>[outDone, errDone]);
    return ProcessResult(process.pid, exitCode, stdout.toString(), stderr.toString());
  } finally {
    await outSub.cancel();
    await errSub.cancel();
  }
}
