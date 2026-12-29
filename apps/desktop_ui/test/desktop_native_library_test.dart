import 'dart:async';
import 'dart:convert';
import 'dart:ffi';
import 'dart:io';
import 'dart:typed_data';

import 'package:ffi/ffi.dart' show Utf8Pointer, calloc;
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/desktop_native.dart';
import 'package:nycdesk_desktop_ui/native/ffi.dart'
    show
        LockScreenStatusSnapshot,
        NycdeskFfi,
        NycdeskUnlockState,
        UnlockServiceStatusSnapshot,
        UnlockStatusSnapshot,
        audioStartWithBindings,
        clampedOutputLength,
        nycdeskErrBusy,
        nycdeskErrUnsupported,
        nycdeskEventConnected,
        nycdeskEventDisconnected,
        nycdeskEventFailed,
        nycdeskEventFrameFailed,
        nycdeskEventFrameReady,
        nycdeskEventLockScreenState,
        nycdeskEventLockState,
        nycdeskEventUnlockServiceState,
        nycdeskEventUnlockState,
        nycdeskLockShareFailed,
        nycdeskLockShareReasonServiceBusy,
        nycdeskOk,
        nycdeskUnlockErrDisabled,
        nycdeskUnlockErrFailed,
        nycdeskUnlockErrNone,
        nycdeskUnlockErrNotLocked,
        nycdeskUnlockErrUnavailable,
        nycdeskUnlockErrUnsupported,
        nycdeskUnlockErrWrongPassword,
        nycdeskUnlockServiceErrFailed,
        unlockSendWithBinding;

/// 只记录调用的假 [NycdeskFfi]：不加载 DLL，验证 dispose 顺序与事件守卫。
class _FakeFfi implements NycdeskFfi {
  final List<Symbol> calls = <Symbol>[];
  int frameStatusCalls = 0;
  int destroyCalls = 0;
  LockScreenStatusSnapshot? lockScreenSnapshot;
  String lockScreenText = '';
  UnlockServiceStatusSnapshot? unlockServiceSnapshot;
  String unlockServiceText = '';
  UnlockStatusSnapshot? unlockSnapshot;
  String unlockText = '';
  @override
  bool supportsManifestVerify = false;
  @override
  bool supportsLockScreen = true;
  @override
  bool supportsPrivacyScreen = true;
  @override
  bool supportsUnlock = false;

  @override
  bool? verifyEcdsaP256(Uint8List signatureDer, Uint8List digest32, Uint8List publicKeySpki) =>
      true;

  @override
  dynamic noSuchMethod(Invocation invocation) {
    final Symbol name = invocation.memberName;
    calls.add(name);
    if (name == #create) {
      return Pointer<Void>.fromAddress(0x1000);
    }
    if (name == #frameStatus) {
      frameStatusCalls++;
      return null;
    }
    if (name == #lockScreenStatus) {
      return lockScreenSnapshot;
    }
    if (name == #lockScreenMessage) {
      return lockScreenText;
    }
    if (name == #unlockServiceStatus) {
      return unlockServiceSnapshot;
    }
    if (name == #unlockServiceMessage) {
      return unlockServiceText;
    }
    if (name == #unlockStatus) {
      return unlockSnapshot;
    }
    if (name == #unlockMessage) {
      return unlockText;
    }
    if (name == #destroy) {
      destroyCalls++;
      return null;
    }
    if (name == #setEventCallback || name == #inputEnable) {
      return 0;
    }
    return null;
  }
}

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
    expect(nycdeskEventLockScreenState, defines['NYCDESK_EVENT_LOCK_SCREEN_STATE']);
    expect(nycdeskEventLockState, defines['NYCDESK_EVENT_LOCK_STATE']);
    expect(nycdeskEventUnlockServiceState, defines['NYCDESK_EVENT_UNLOCK_SERVICE_STATE']);
    expect(nycdeskEventUnlockState, defines['NYCDESK_EVENT_UNLOCK_STATE']);
  });

  test('远程解锁错误码与 nycdesk_ffi.h 的 NYCDESK_UNLOCK_ERR_* 一致', () {
    final File header = File('../../native/ffi/nycdesk_ffi.h');
    if (!header.existsSync()) {
      markTestSkipped('找不到 ${header.path}，跳过错误码对照');
      return;
    }
    final Map<String, int> defines = <String, int>{};
    for (final String line in header.readAsLinesSync()) {
      final RegExpMatch? match =
          RegExp(r'^#define\s+NYCDESK_UNLOCK_ERR_([A-Z_]+)\s+(\d+)').firstMatch(line);
      if (match != null) {
        defines[match.group(1)!] = int.parse(match.group(2)!);
      }
    }
    expect(defines, isNotEmpty, reason: '头文件里必须能解析出解锁错误码');
    expect(nycdeskUnlockErrNone, defines['NONE']);
    expect(nycdeskUnlockErrUnsupported, defines['UNSUPPORTED']);
    expect(nycdeskUnlockErrWrongPassword, defines['WRONG_PASSWORD']);
    expect(nycdeskUnlockErrNotLocked, defines['NOT_LOCKED']);
    expect(nycdeskUnlockErrUnavailable, defines['UNAVAILABLE']);
    expect(nycdeskUnlockErrDisabled, defines['DISABLED']);
    expect(nycdeskUnlockErrFailed, defines['FAILED']);
  });

  test('NycdeskUnlockState 字段布局与 C 结构一致（24 字节）', () {
    expect(sizeOf<NycdeskUnlockState>(), 24);
    final Pointer<NycdeskUnlockState> state = calloc<NycdeskUnlockState>();
    addTearDown(() => calloc.free(state));
    state.ref
      ..structSize = 24
      ..haveState = 1
      ..ok = 1
      ..errorCode = nycdeskUnlockErrFailed
      ..seq = 9
      ..pending = 1;
    expect(state.ref.structSize, 24);
    expect(state.ref.haveState, 1);
    expect(state.ref.ok, 1);
    expect(state.ref.errorCode, nycdeskUnlockErrFailed);
    expect(state.ref.seq, 9);
    expect(state.ref.pending, 1);
  });

  test('远程解锁事件 21：真实值取快照，进 unlockStateEvents', () async {
    final _FakeFfi ffi = _FakeFfi();
    final FfiDesktopNative native = FfiDesktopNative.forTesting(ffi);
    final List<UnlockStateEvent> events = <UnlockStateEvent>[];
    final StreamSubscription<UnlockStateEvent> sub =
        native.unlockStateEvents.listen(events.add);
    ffi.unlockSnapshot = const UnlockStatusSnapshot(
      haveState: true,
      ok: false,
      errorCode: nycdeskUnlockErrWrongPassword,
      seq: 7,
      pending: false,
    );
    ffi.unlockText = '口令被拒';

    native.debugOnNativeEvent(nycdeskEventUnlockState);
    await Future<void>.delayed(Duration.zero);

    expect(events, hasLength(1));
    expect(events.single.snapshot.haveState, isTrue);
    expect(events.single.snapshot.ok, isFalse);
    expect(events.single.snapshot.errorCode, nycdeskUnlockErrWrongPassword);
    expect(events.single.snapshot.seq, 7);
    expect(events.single.snapshot.pending, isFalse);
    expect(events.single.message, '口令被拒');

    await sub.cancel();
    native.dispose();
  });

  test('老 DLL 缺 unlock 符号：unlockSupported=false、unlockAvailable=0、send 返回 UNSUPPORTED，锁屏/隐私屏照常', () {
    final _FakeFfi ffi = _FakeFfi();
    final FfiDesktopNative native = FfiDesktopNative.forTesting(ffi);
    expect(native.unlockSupported, isFalse);
    expect(native.unlockAvailable, isFalse);
    expect(
      native.unlockSend(Uint8List.fromList(<int>[1, 2, 3])),
      (rc: nycdeskErrUnsupported, seq: 0),
    );
    expect(native.lockScreenSupported, isTrue);
    expect(native.privacyScreenSupported, isTrue);
    native.dispose();
  });

  test('unlockSendWithBinding：调用后先清零再释放，错误与异常路径也释放', () {
    final Uint8List input = Uint8List.fromList(utf8.encode('pw-471'));
    Pointer<Uint8>? allocated;
    bool released = false;
    List<int>? seenDuringBind;
    final ({int rc, int seq}) result = unlockSendWithBinding(
      bind: (Pointer<Void> instance, Pointer<Uint8> bytes, int len, Pointer<Uint32> outSeq) {
        allocated = bytes;
        seenDuringBind = bytes.asTypedList(len).toList();
        outSeq.value = 9;
        return nycdeskOk;
      },
      instance: Pointer<Void>.fromAddress(0x1000),
      bytes: input,
      allocate: (int size) => calloc<Uint8>(size),
      release: (Pointer<Uint8> ptr) {
        released = true;
        expect(allocated!.asTypedList(input.length).every((int b) => b == 0), isTrue,
            reason: '释放前 native 缓冲必须已清零');
        calloc.free(ptr);
      },
    );
    expect(result, (rc: nycdeskOk, seq: 9));
    expect(seenDuringBind, utf8.encode('pw-471'));
    expect(released, isTrue);

    final ({int rc, int seq}) errorResult = unlockSendWithBinding(
      bind: (Pointer<Void> instance, Pointer<Uint8> bytes, int len, Pointer<Uint32> outSeq) {
        outSeq.value = 5;
        return nycdeskErrBusy;
      },
      instance: Pointer<Void>.fromAddress(0x1000),
      bytes: input,
      allocate: (int size) => calloc<Uint8>(size),
      release: (Pointer<Uint8> ptr) => calloc.free(ptr),
    );
    expect(errorResult, (rc: nycdeskErrBusy, seq: 0));

    bool releasedOnThrow = false;
    Pointer<Uint8>? nativeOnThrow;
    expect(
      () => unlockSendWithBinding(
        bind: (Pointer<Void> instance, Pointer<Uint8> bytes, int len, Pointer<Uint32> outSeq) {
          nativeOnThrow = bytes;
          throw StateError('boom');
        },
        instance: Pointer<Void>.fromAddress(0x1000),
        bytes: input,
        allocate: (int size) => calloc<Uint8>(size),
        release: (Pointer<Uint8> ptr) {
          releasedOnThrow = true;
          expect(nativeOnThrow!.asTypedList(input.length).every((int b) => b == 0), isTrue,
              reason: '异常路径释放前也必须清零');
          calloc.free(ptr);
        },
      ),
      throwsStateError,
    );
    expect(releasedOnThrow, isTrue);
  });

  test('解锁服务事件 20：真实值取快照，进 unlockServiceStateEvents', () async {
    final _FakeFfi ffi = _FakeFfi();
    final FfiDesktopNative native = FfiDesktopNative.forTesting(ffi);
    final List<UnlockServiceStateEvent> events = <UnlockServiceStateEvent>[];
    final StreamSubscription<UnlockServiceStateEvent> sub =
        native.unlockServiceStateEvents.listen(events.add);
    ffi.unlockServiceSnapshot = const UnlockServiceStatusSnapshot(
      haveState: true,
      running: true,
      available: false,
      errorCode: nycdeskUnlockServiceErrFailed,
      seq: 4,
      pending: false,
    );
    ffi.unlockServiceText = '远程解锁服务在运行，但当前没有交互会话（无人登录）';

    native.debugOnNativeEvent(nycdeskEventUnlockServiceState);
    await Future<void>.delayed(Duration.zero);

    expect(events, hasLength(1));
    expect(events.single.snapshot.haveState, isTrue);
    expect(events.single.snapshot.running, isTrue);
    expect(events.single.snapshot.available, isFalse);
    expect(events.single.snapshot.errorCode, nycdeskUnlockServiceErrFailed);
    expect(events.single.snapshot.seq, 4);
    expect(events.single.message, contains('没有交互会话'));

    await sub.cancel();
    native.dispose();
  });

  test('锁屏事件 18/19：真实值取快照，分别进 lockScreenStateEvents 与 lockStateEvents', () async {
    final _FakeFfi ffi = _FakeFfi();
    final FfiDesktopNative native = FfiDesktopNative.forTesting(ffi);
    final List<LockScreenStateEvent> acks = <LockScreenStateEvent>[];
    final List<LockScreenStateEvent> pushes = <LockScreenStateEvent>[];
    final StreamSubscription<LockScreenStateEvent> subAck =
        native.lockScreenStateEvents.listen(acks.add);
    final StreamSubscription<LockScreenStateEvent> subPush =
        native.lockStateEvents.listen(pushes.add);
    ffi.lockScreenSnapshot = const LockScreenStatusSnapshot(
      haveState: true,
      ok: true,
      locked: true,
      seq: 1,
      haveLockState: true,
      lockStateSeq: 2,
      lockShareState: nycdeskLockShareFailed,
      lockShareReason: nycdeskLockShareReasonServiceBusy,
      lockShareSeq: 3,
    );
    ffi.lockScreenText = 'LockWorkStation failed';

    native.debugOnNativeEvent(nycdeskEventLockScreenState);
    native.debugOnNativeEvent(nycdeskEventLockState);
    await Future<void>.delayed(Duration.zero);

    expect(acks, hasLength(1));
    expect(acks.single.snapshot.locked, isTrue);
    expect(acks.single.snapshot.seq, 1);
    expect(acks.single.message, 'LockWorkStation failed');
    expect(pushes, hasLength(1));
    expect(pushes.single.snapshot.haveLockState, isTrue);
    expect(pushes.single.snapshot.lockStateSeq, 2);
    expect(pushes.single.snapshot.lockShareState, nycdeskLockShareFailed);
    expect(pushes.single.snapshot.lockShareReason, nycdeskLockShareReasonServiceBusy);
    expect(pushes.single.snapshot.lockShareSeq, 3);

    await subAck.cancel();
    await subPush.cancel();
    native.dispose();
  });

  group('原生回写的输出长度夹紧（D-21）', () {
    test('超过容量夹到容量，0/负数视为没有输出', () {
      expect(clampedOutputLength(16, 64), 16);
      expect(clampedOutputLength(64, 64), 64);
      expect(clampedOutputLength(128, 64), 64, reason: '坏 DLL 报大了不能越界读 native 内存');
      expect(clampedOutputLength(0, 64), 0);
      expect(clampedOutputLength(-1, 64), 0);
      expect(clampedOutputLength(10, 0), 0);
    });
  });

  group('audioStart source 路由（PR-2 复核 low 7）', () {
    test('source != 0 必须走 _ex，绝不退回普通 audio_start', () {
      final List<String> calls = <String>[];
      final int rc = audioStartWithBindings(
        start: (instance, id, kbps) {
          calls.add('start:${id.toDartString()}:$kbps');
          return nycdeskOk;
        },
        startEx: (instance, id, kbps, source) {
          calls.add('ex:${id.toDartString()}:$kbps:$source');
          return nycdeskOk;
        },
        instance: Pointer<Void>.fromAddress(0x1000),
        audioId: 'spk-a',
        kbps: 128,
        source: 1,
      );
      expect(rc, nycdeskOk);
      expect(calls, <String>['ex:spk-a:128:1']);
    });

    test('老 DLL 缺 _ex：source != 0 返回 Unsupported，不退回普通 start', () {
      final List<String> calls = <String>[];
      final int rc = audioStartWithBindings(
        start: (instance, id, kbps) {
          calls.add('start');
          return nycdeskOk;
        },
        startEx: null,
        instance: Pointer<Void>.fromAddress(0x1000),
        audioId: 'spk-a',
        kbps: 128,
        source: 1,
      );
      expect(rc, nycdeskErrUnsupported);
      expect(calls, isEmpty);
    });

    test('source == 0 仍走普通 audio_start（正对照）', () {
      final List<String> calls = <String>[];
      final int rc = audioStartWithBindings(
        start: (instance, id, kbps) {
          calls.add('start:${id.toDartString()}:$kbps');
          return nycdeskOk;
        },
        startEx: (instance, id, kbps, source) {
          calls.add('ex');
          return nycdeskOk;
        },
        instance: Pointer<Void>.fromAddress(0x1000),
        audioId: '',
        kbps: 64,
      );
      expect(rc, nycdeskOk);
      expect(calls, <String>['start::64']);
    });
  });

  test('manifestVerifier：DLL 没有验签导出时为 null，有则来自同一实例', () {
    final _FakeFfi ffi = _FakeFfi();
    final FfiDesktopNative native = FfiDesktopNative.forTesting(ffi);
    expect(native.manifestVerifier, isNull);
    ffi.supportsManifestVerify = true;
    expect(native.manifestVerifier, isNotNull);
    native.dispose();
  });

  test('原生库加载失败（缺失 / ABI 不匹配）时 tryOpen 返回 null，manifestVerifier 随之为 null', () {
    expect(FfiDesktopNative.tryOpen('nycdesk_ffi_missing_for_test.dll'), isNull);
  });

  test('FfiDesktopNative.dispose：关闭全部事件流，dispose 后事件不再碰原生实例（D-17）', () async {
    final _FakeFfi ffi = _FakeFfi();
    final FfiDesktopNative native = FfiDesktopNative.forTesting(ffi);
    final List<String> done = <String>[];
    final List<StreamSubscription<Object?>> subs = <StreamSubscription<Object?>>[
      native.frameReadyEvents.listen(null, onDone: () => done.add('frameReady')),
      native.frameFailures.listen(null, onDone: () => done.add('frameFailed')),
      native.sessionEvents.listen(null, onDone: () => done.add('session')),
      native.transferEvents.listen(null, onDone: () => done.add('transfer')),
      native.clipboardEvents.listen(null, onDone: () => done.add('clipboard')),
      native.fileOpEvents.listen(null, onDone: () => done.add('fileOp')),
      native.cameraStateEvents.listen(null, onDone: () => done.add('cameraState')),
      native.cameraFrameEvents.listen(null, onDone: () => done.add('cameraFrame')),
      native.audioStateEvents.listen(null, onDone: () => done.add('audio')),
      native.hostAudioStateEvents.listen(null, onDone: () => done.add('hostAudio')),
      native.lockScreenStateEvents.listen(null, onDone: () => done.add('lockScreen')),
      native.lockStateEvents.listen(null, onDone: () => done.add('lockState')),
      native.unlockServiceStateEvents.listen(null, onDone: () => done.add('unlockService')),
      native.unlockStateEvents.listen(null, onDone: () => done.add('unlockState')),
    ];

    native.dispose();
    native.dispose(); // 幂等：第二次不许再 destroy 一次
    await Future<void>.delayed(Duration.zero);

    expect(done.toSet(), <String>{
      'frameReady',
      'frameFailed',
      'session',
      'transfer',
      'clipboard',
      'fileOp',
      'cameraState',
      'cameraFrame',
      'audio',
      'hostAudio',
      'lockScreen',
      'lockState',
      'unlockService',
      'unlockState',
    });
    expect(native.isAvailable, isFalse);
    expect(ffi.destroyCalls, 1);
    expect(ffi.calls.last, #destroy, reason: 'destroy 必须是最后一条原生调用');

    // dispose 后迟到的事件不许再拿已释放的 _instance 调快照函数。
    native.debugOnNativeEvent(nycdeskEventFrameReady);
    expect(ffi.frameStatusCalls, 0);

    await Future.wait<void>(
      subs.map((StreamSubscription<Object?> sub) => sub.cancel()),
    );
  });
}
