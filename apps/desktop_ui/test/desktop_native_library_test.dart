import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/desktop_native.dart';
import 'package:nycdesk_desktop_ui/native/ffi.dart'
    show
        nycdeskEventConnected,
        nycdeskEventDisconnected,
        nycdeskEventFailed,
        nycdeskEventFrameFailed,
        nycdeskEventFrameReady;

/// 原生库查找顺序的纯函数测试：真正 dlopen 需要 .so/.dll，测试机不一定有，
/// 但「先看环境变量、再看 exe 同目录、最后退回系统库名」这条顺序必须能钉住 ——
/// 弄反的话，打包后 exe 旁边的库永远命中不了，而进程会去系统路径里捞到旧版本。
void main() {
  const String separator = '/';

  String resolve({
    String? envPath,
    String? exe,
    Set<String>? existing,
  }) {
    return resolveNativeLibraryPath(
      libraryName: 'libnycdesk_ffi.so',
      envPath: envPath,
      resolvedExecutable: exe,
      pathSeparator: separator,
      exists: (String path) => existing?.contains(path) ?? false,
    );
  }

  test('NYCDESK_FFI_PATH 覆盖一切', () {
    expect(
      resolve(
        envPath: '/opt/nycdesk/libnycdesk_ffi.so',
        exe: '/opt/nycdesk/nycdesk_desktop_ui',
        existing: <String>{'/opt/nycdesk/libnycdesk_ffi.so'},
      ),
      '/opt/nycdesk/libnycdesk_ffi.so',
    );
  });

  test('空环境变量不生效（导出但没值，等价于没设置）', () {
    expect(
      resolve(
        envPath: '   ',
        exe: '/opt/nycdesk/nycdesk_desktop_ui',
        existing: <String>{'/opt/nycdesk/libnycdesk_ffi.so'},
      ),
      '/opt/nycdesk/libnycdesk_ffi.so',
    );
  });

  test('可执行文件同目录存在时优先于系统库名', () {
    expect(
      resolve(
        exe: '/opt/nycdesk/nycdesk_desktop_ui',
        existing: <String>{'/opt/nycdesk/libnycdesk_ffi.so'},
      ),
      '/opt/nycdesk/libnycdesk_ffi.so',
    );
  });

  test('exe 同目录没有：退回系统库名（交给 dlopen 搜索路径）', () {
    expect(
      resolve(
        exe: '/opt/nycdesk/nycdesk_desktop_ui',
        existing: <String>{},
      ),
      'libnycdesk_ffi.so',
    );
  });

  test('没有 exe 路径（异常环境）：退回系统库名而不是拼出半截路径', () {
    expect(resolve(exe: null), 'libnycdesk_ffi.so');
    expect(resolve(exe: 'nycdesk_desktop_ui'), 'libnycdesk_ffi.so');
  });

  // 事件 kind 的数值必须与 C 头文件逐字对得上。
  //
  // 为什么要有这条：Dart 侧是按**数字**分派事件的（`kind == nycdeskEventConnected`），
  // 而头文件里的 `#define NYCDESK_EVENT_*` 是另一份独立的说法。两份各自改一次、
  // 或者有人插了一个新事件把后面全部挪了位，Dart 就会把 DISCONNECTED 当成 CONNECTED
  // —— 界面永远显示「会话进行中」，而且没有任何东西会红。
  //
  // 只在仓库里跑（读得到头文件）：打包产物里没有 native/ 目录。
  test('事件 kind 与 nycdesk_ffi.h 的 #define 一致', () {
    final File header = File('../../native/ffi/nycdesk_ffi.h');
    if (!header.existsSync()) {
      // 不在仓库树里跑（例如把 test 目录单独拷出去）：如实跳过，不假装验过。
      markTestSkipped('找不到 ${header.path}，跳过头文件对照');
      return;
    }
    final Map<String, int> defines = <String, int>{};
    for (final String line in header.readAsLinesSync()) {
      final RegExpMatch? match =
          RegExp(r'^#define\s+(NYCDESK_EVENT_[A-Z_]+)\s+(\d+)').firstMatch(line);
      if (match != null) {
        defines[match.group(1)!] = int.parse(match.group(2)!);
      }
    }
    expect(defines, isNotEmpty, reason: '头文件里必须能解析出事件常量');
    expect(nycdeskEventConnected, defines['NYCDESK_EVENT_CONNECTED']);
    expect(nycdeskEventDisconnected, defines['NYCDESK_EVENT_DISCONNECTED']);
    expect(nycdeskEventFailed, defines['NYCDESK_EVENT_FAILED']);
    expect(nycdeskEventFrameReady, defines['NYCDESK_EVENT_FRAME_READY']);
    expect(nycdeskEventFrameFailed, defines['NYCDESK_EVENT_FRAME_FAILED']);
  });
}
