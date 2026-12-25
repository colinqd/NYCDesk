import 'dart:async';
import 'dart:ffi';
import 'dart:ui' as ui;

import 'package:ffi/ffi.dart' show Arena, malloc, using;
import 'package:flutter/foundation.dart';

import 'ffi.dart';

/// `NycdeskFrameView`（nycdesk_ffi.h §3.2）。
///
/// 字段顺序与宽度就是 C ABI 的一部分：`struct_size` 必须由调用方在调用前写入，
/// C 侧据此判断调用方认识哪个版本。改这里等于改 ABI，必须与头文件同步。
final class NycdeskFrameView extends Struct {
  @Uint32()
  external int structSize;

  @Uint32()
  external int width;

  @Uint32()
  external int height;

  @Uint32()
  external int stride;

  @Uint64()
  external int sequence;

  @Uint64()
  external int timestampUs;
}

typedef _FrameCopyNative = Int32 Function(
    Pointer<Void>, Pointer<Uint8>, Uint32, Pointer<NycdeskFrameView>);
typedef _FrameCopyDart = int Function(
    Pointer<Void>, Pointer<Uint8>, int, Pointer<NycdeskFrameView>);

/// 一次拷帧调用回填的视图（C 输出结构体的 Dart 侧持有者）。
class FrameView {
  int width = 0;
  int height = 0;

  /// 行字节数，C 侧保证 = width * 4。
  int stride = 0;

  /// 每次落帧 +1；与上次读到的相等 = 没有新帧。
  int sequence = 0;
  int timestampUs = 0;

  /// 一帧 RGBA8888 的字节数。
  int get byteLength => stride * height;
}

/// `nycdesk_frame_copy` 的抽象。
///
/// 抽出来是为了让 CPU 上屏链路（[FramePull]）能在**不加载 .so** 的测试里跑：
/// 真实实现需要一个原生实例指针，测试只需要伪造错误码与视图尺寸。
abstract class FrameSource {
  /// 本库是否真的有 `nycdesk_frame_copy` 导出（老库没有时不能抛，只能降级）。
  bool get available;

  /// 语义与 C 一致：[out] 为 null 或空 = 只回填 [view]（先问尺寸）；
  /// 返回 0 表示成功，其余是 FFI 错误码（-3 还没有帧 / -1 容量不足 / -2 不支持）。
  ///
  /// `struct_size` 由实现方在每次调用前写入：那是 C 契约的一部分，不该让每个
  /// 调用点重复记着。
  int copy(Uint8List? out, FrameView view);

  /// 释放实现内部持有的原生缓冲（默认无）。
  void dispose() {}
}

/// 真实后端：在已加载的 [DynamicLibrary] 上**可选**绑定 `nycdesk_frame_copy`。
///
/// 符号缺失时只把 [available] 置 false，不抛异常：Windows 侧这个符号存在但返回
/// UNSUPPORTED（那边走共享纹理），老库则可能根本没有这条导出，两种情况都要能启动。
class FfiFrameSource implements FrameSource {
  FfiFrameSource(DynamicLibrary library, this._instance)
      : _copy = _lookup(library);

  static const String kSymbol = 'nycdesk_frame_copy';

  final Pointer<Void> _instance;
  final _FrameCopyDart? _copy;

  /// 原生侧暂存缓冲：一帧 4MB，30Hz 下每帧 malloc/free 就是 120MB/s 的堆抖动，
  /// 这里按需扩到最大帧尺寸后复用；拷进 Dart 的 Uint8List 那次复制仍然免不了，
  /// 因为解码是异步的，Dart 必须自己持有一份不会被下一帧覆盖的像素。
  Pointer<Uint8> _staging = nullptr;
  int _stagingCapacity = 0;

  static _FrameCopyDart? _lookup(DynamicLibrary library) {
    try {
      return library.lookupFunction<_FrameCopyNative, _FrameCopyDart>(kSymbol);
    } on Object {
      return null;
    }
  }

  @override
  bool get available => _copy != null;

  @override
  int copy(Uint8List? out, FrameView view) {
    final _FrameCopyDart? bind = _copy;
    if (bind == null) {
      return nycdeskErrUnsupported;
    }
    return using((Arena arena) {
      final Pointer<NycdeskFrameView> native = arena<NycdeskFrameView>();
      native.ref.structSize = sizeOf<NycdeskFrameView>();
      final int capacity = out?.length ?? 0;
      Pointer<Uint8> buffer = nullptr;
      if (capacity > 0) {
        if (_stagingCapacity < capacity) {
          if (_staging != nullptr) {
            malloc.free(_staging);
          }
          _staging = malloc<Uint8>(capacity);
          _stagingCapacity = capacity;
        }
        buffer = _staging;
      }
      final int code = bind(_instance, buffer, capacity, native);
      view
        ..width = native.ref.width
        ..height = native.ref.height
        ..stride = native.ref.stride
        ..sequence = native.ref.sequence
        ..timestampUs = native.ref.timestampUs;
      // 容量不足时 C 侧不写 out（但仍回填真实尺寸），这里也不该读暂存缓冲：
      // 调用方会按新尺寸扩容后重来一次。
      if (code == nycdeskOk && capacity > 0) {
        out!.setAll(0, _staging.asTypedList(capacity));
      }
      return code;
    });
  }

  @override
  void dispose() {
    if (_staging != nullptr) {
      malloc.free(_staging);
      _staging = nullptr;
      _stagingCapacity = 0;
    }
  }
}

/// 解码回调。默认走 `ui.decodeImageFromPixels`；抽出来是为了让单元测试不依赖
/// 引擎解码线程（只验「该拷的帧拷了、该跳的跳了」）。
typedef FrameDecoder = void Function(
  Uint8List bytes,
  int width,
  int height,
  int rowBytes,
  void Function(ui.Image image) onImage,
);

void _decodeRgba8888(
  Uint8List bytes,
  int width,
  int height,
  int rowBytes,
  void Function(ui.Image image) onImage,
) {
  ui.decodeImageFromPixels(bytes, width, height, ui.PixelFormat.rgba8888, onImage,
      rowBytes: rowBytes);
}

/// Linux 的 CPU 视频通道：按固定节奏把原生最近一帧拷进 Dart 并解码成 [ui.Image]。
///
/// 为什么 Linux 必须这样：Flutter 的 Linux embedder 不暴露外部纹理接口，
/// Windows 那套 D3D11 共享纹理在这里没有对应物，只能 CPU 拷帧 + RawImage。
class FramePull {
  FramePull({
    required this.source,
    this.interval = defaultInterval,
    FrameDecoder decode = _decodeRgba8888,
  }) : _decode = decode;

  /// 约 30Hz。用 33 而不是 33.333：Duration 是微秒精度，33ms 略快于 30Hz，
  /// 比略慢更不容易在缝里丢掉一帧（丢帧表现为画面一顿）。
  static const Duration defaultInterval = Duration(milliseconds: 33);

  /// 一次 tick 里「问尺寸 → 拷帧」的重试上限。尺寸在两次调用之间变化时 C 会回
  /// INVALID_ARGUMENT 并回填新尺寸，重来一轮即可；上限只是防止实现出错时死循环。
  static const int maxCopyAttempts = 3;

  final FrameSource source;
  final Duration interval;
  final FrameDecoder _decode;

  /// 最新可上屏的帧；null = 还没有帧（界面显示原有占位）。
  final ValueNotifier<ui.Image?> frames = ValueNotifier<ui.Image?>(null);

  final FrameView _view = FrameView();

  /// 复用同一块缓冲：尺寸不变就不重建（30Hz 下每帧新分配 4MB 会把 GC 拖进帧间隔）。
  Uint8List? _buffer;

  /// 已经上屏（或正在解码）的那一帧的 sequence；0 = 一帧都没读到。
  int _lastSequence = 0;

  Timer? _timer;
  bool _disposed = false;

  /// 解码在途标记。`decodeImageFromPixels` 是异步的，而 [_buffer] 会被下一帧复用；
  /// 不等解码回来就再拷一帧，等于把半新半旧的两帧拼给用户看，所以这一拍直接跳过。
  bool _decoding = false;

  @visibleForTesting
  bool get isRunning => _timer != null;

  /// 开始按 [interval] 轮询；老库没有符号时什么都不做（界面保持占位）。
  void start() {
    if (_disposed || _timer != null || !source.available) {
      return;
    }
    _timer = Timer.periodic(interval, (Timer _) => tick());
    // 立刻拉一帧：会话页挂上时不必先等一个间隔才出画面。
    tick();
  }

  /// 拉一次。公开是为了让测试不靠真实时钟推进。
  void tick() {
    if (_disposed || !source.available || _decoding) {
      return;
    }
    for (int attempt = 0; attempt < maxCopyAttempts; attempt++) {
      if (source.copy(null, _view) != nycdeskOk) {
        // -3 = 还没有帧；-2 = 平台不支持（Windows 的共享纹理路径）。
        return;
      }
      if (_view.sequence == _lastSequence) {
        return;
      }
      final int length = _view.byteLength;
      if (_view.width <= 0 || _view.height <= 0 || length <= 0) {
        return;
      }
      final Uint8List? buffer = _buffer;
      if (buffer == null || buffer.length != length) {
        _buffer = Uint8List(length);
      }
      final int code = source.copy(_buffer, _view);
      if (code == nycdeskOk) {
        // 先记 sequence 再解码：解码期间再有 tick 进来时，同一帧应被当成
        // 「没有新帧」，否则会给同一帧排两次解码。
        _lastSequence = _view.sequence;
        _publish();
        return;
      }
      if (code != nycdeskErrInvalidArgument) {
        return;
      }
      // 容量不足：view 已被回填成真实尺寸，回到循环按新尺寸重建缓冲再来一次。
    }
  }

  void _publish() {
    final Uint8List bytes = _buffer!;
    _decoding = true;
    _decode(bytes, _view.width, _view.height, _view.stride, (ui.Image image) {
      _decoding = false;
      if (_disposed) {
        // 解码回来时页面已经销毁：这张图没人持有，必须在这里释放。
        image.dispose();
        return;
      }
      final ui.Image? previous = frames.value;
      frames.value = image;
      // 每帧换一张 ui.Image，上一张的纹理必须显式释放；不释放就是每秒 30 个纹理泄漏。
      previous?.dispose();
    });
  }

  /// 停 Timer、释放当前图与源缓冲。幂等。
  void dispose() {
    if (_disposed) {
      return;
    }
    _disposed = true;
    _timer?.cancel();
    _timer = null;
    final ui.Image? image = frames.value;
    frames.value = null;
    image?.dispose();
    source.dispose();
  }
}
