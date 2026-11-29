import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/desktop_native.dart';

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
}
