import 'dart:ffi';
import 'dart:typed_data';
import 'dart:ui' as ui;

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/ffi.dart'
    show
        nycdeskErrInvalidArgument,
        nycdeskErrNotFound,
        nycdeskErrUnsupported,
        nycdeskOk;
import 'package:nycdesk_desktop_ui/native/frame_pull.dart';

/// 假帧源：按脚本回填视图/错误码，并记录调用次数与每次实拷的容量。
///
/// 这是本文件的核心测试夹具：CPU 上屏逻辑的判定（「有没有新帧」「要不要扩容」）
/// 只看错误码与 view，不碰 .so，也不碰真实解码。
class FakeFrameSource implements FrameSource {
  FakeFrameSource({
    this.available = true,
    this.width = 2,
    this.height = 2,
    this.sequence = 1,
  });

  @override
  bool available;

  int width;
  int height;
  int sequence;

  /// 下一次实拷回 -1 并把 view 回填成放大后的尺寸：复现「探测与实拷之间尺寸变了」。
  bool expandOnCopy = false;

  /// 下一次探测（只问尺寸）返回的错误码：-3 = 还没有帧。
  int probeError = nycdeskOk;

  int probeCount = 0;
  int copyCount = 0;
  final List<int> copiedCapacities = <int>[];
  int disposeCount = 0;

  int get stride => width * 4;

  @override
  int copy(Uint8List? out, FrameView view) {
    if (out == null) {
      probeCount++;
      view
        ..width = width
        ..height = height
        ..stride = stride
        ..sequence = sequence;
      return probeError;
    }
    copiedCapacities.add(out.length);
    if (expandOnCopy) {
      expandOnCopy = false;
      width *= 2;
      height *= 2;
      view
        ..width = width
        ..height = height
        ..stride = stride
        ..sequence = sequence;
      return nycdeskErrInvalidArgument;
    }
    copyCount++;
    // 帧内容按 sequence 填，便于断言「拷的是哪一帧」。
    out.fillRange(0, out.length, sequence & 0xff);
    view
      ..width = width
      ..height = height
      ..stride = stride
      ..sequence = sequence;
    return nycdeskOk;
  }

  @override
  void dispose() {
    disposeCount++;
  }
}

/// 假解码器：记录参数，并给每次回调一张**新的** clone（FramePull 会 dispose 上一张，
/// 复用同一张会在第二次 dispose 时断言失败）。
class FakeDecoder {
  FakeDecoder(this.imageFactory);

  final ui.Image Function() imageFactory;
  final List<({int width, int height, int rowBytes, int length})> calls =
      <({int width, int height, int rowBytes, int length})>[];
  final List<ui.Image> produced = <ui.Image>[];

  void decode(
    Uint8List bytes,
    int width,
    int height,
    int rowBytes,
    void Function(ui.Image image) onImage,
  ) {
    calls.add((width: width, height: height, rowBytes: rowBytes, length: bytes.length));
    final ui.Image image = imageFactory();
    produced.add(image);
    onImage(image);
  }
}

void main() {
  // createTestImage 需要真实异步（引擎解码），而 testWidgets 的 FakeAsync 区里不行；
  // setUpAll 是文档给的做法。
  TestWidgetsFlutterBinding.ensureInitialized();
  late ui.Image template;

  setUpAll(() async {
    template = await createTestImage(width: 4, height: 4, cache: false);
  });

  tearDownAll(() {
    template.dispose();
  });

  test('NycdeskFrameView 的 C 布局：4 个 uint32 + 2 个 uint64 = 32 字节', () {
    // 布局漂移会让 C 侧 struct_size 校验拒绝整条通道，而 Dart 这边只会看到 -1。
    // 这个断言不需要 .so，能在任何机器上钉住字段顺序与对齐。
    expect(sizeOf<NycdeskFrameView>(), 32);
  });

  test('老库没有 nycdesk_frame_copy：可选绑定得到 available=false，不抛', () {
    // 用进程自身当「没有该符号的库」：测试可执行文件里不可能有这个名字。
    final FfiFrameSource source = FfiFrameSource(DynamicLibrary.process(), nullptr);
    expect(source.available, isFalse);
    expect(source.copy(Uint8List(16), FrameView()), nycdeskErrUnsupported);
    source.dispose();
  });

  test('sequence 不变：只问尺寸，不再拷帧也不解码', () {
    final FakeFrameSource source = FakeFrameSource(sequence: 7);
    final FakeDecoder decoder = FakeDecoder(template.clone);
    final FramePull pull = FramePull(source: source, decode: decoder.decode);
    addTearDown(pull.dispose);

    pull.tick();
    expect(source.copyCount, 1);
    expect(decoder.calls, hasLength(1));

    final int probes = source.probeCount;
    pull.tick();
    expect(source.probeCount, probes + 1, reason: '每拍都要先问尺寸，才知道有没有新帧');
    expect(source.copyCount, 1, reason: 'sequence 没变就不该再做一次 4MB 拷贝');
    expect(decoder.calls, hasLength(1));
  });

  test('新帧到达：解码参数与帧一致，旧图被释放', () {
    final FakeFrameSource source = FakeFrameSource(width: 3, height: 2, sequence: 1);
    final FakeDecoder decoder = FakeDecoder(template.clone);
    final FramePull pull = FramePull(source: source, decode: decoder.decode);
    addTearDown(pull.dispose);

    pull.tick();
    expect(decoder.calls.single.width, 3);
    expect(decoder.calls.single.height, 2);
    expect(decoder.calls.single.rowBytes, 12);
    expect(decoder.calls.single.length, 24);
    expect(pull.frames.value, same(decoder.produced[0]));

    source.sequence = 2;
    pull.tick();
    expect(decoder.calls, hasLength(2));
    expect(pull.frames.value, same(decoder.produced[1]));
    expect(decoder.produced[0].debugDisposed, isTrue,
        reason: '上一帧的纹理必须释放，否则 30Hz 下就是每秒 30 个泄漏');
  });

  test('尺寸变了：按新尺寸重建缓冲（不是把旧缓冲继续用）', () {
    final FakeFrameSource source = FakeFrameSource(width: 2, height: 2, sequence: 1);
    final FakeDecoder decoder = FakeDecoder(template.clone);
    final FramePull pull = FramePull(source: source, decode: decoder.decode);
    addTearDown(pull.dispose);

    pull.tick();
    source
      ..width = 4
      ..height = 4
      ..sequence = 2;
    pull.tick();
    expect(source.copiedCapacities, <int>[16, 64]);
  });

  test('容量不足：按回填的真实尺寸扩容后重取成功', () {
    final FakeFrameSource source = FakeFrameSource(width: 2, height: 2, sequence: 1)
      ..expandOnCopy = true;
    final FakeDecoder decoder = FakeDecoder(template.clone);
    final FramePull pull = FramePull(source: source, decode: decoder.decode);
    addTearDown(pull.dispose);

    pull.tick();
    expect(source.copiedCapacities, <int>[16, 64], reason: '先按旧尺寸拷、收到 -1 后按新尺寸再来');
    expect(source.probeCount, 2);
    expect(decoder.calls.single.width, 4);
    expect(decoder.calls.single.length, 64);
    expect(pull.frames.value, isNotNull);
  });

  test('还没有帧（-3）：不解码、不上屏', () {
    final FakeFrameSource source = FakeFrameSource()..probeError = nycdeskErrNotFound;
    final FakeDecoder decoder = FakeDecoder(template.clone);
    final FramePull pull = FramePull(source: source, decode: decoder.decode);
    addTearDown(pull.dispose);

    pull.tick();
    expect(source.copyCount, 0);
    expect(decoder.calls, isEmpty);
    expect(pull.frames.value, isNull);
  });

  test('老库没有导出的符号（available=false）：不启动、也不拷', () {
    final FakeFrameSource source = FakeFrameSource(available: false);
    final FakeDecoder decoder = FakeDecoder(template.clone);
    final FramePull pull = FramePull(source: source, decode: decoder.decode);
    addTearDown(pull.dispose);

    pull.start();
    expect(pull.isRunning, isFalse);
    pull.tick();
    expect(source.probeCount, 0);
    expect(decoder.calls, isEmpty);
  });

  test('FFI 返回不支持（Windows 的 -2）：安静跳过', () {
    final FakeFrameSource source = FakeFrameSource()..probeError = nycdeskErrUnsupported;
    final FakeDecoder decoder = FakeDecoder(template.clone);
    final FramePull pull = FramePull(source: source, decode: decoder.decode);
    addTearDown(pull.dispose);

    pull.tick();
    expect(decoder.calls, isEmpty);
    expect(pull.frames.value, isNull);
  });

  test('dispose：停表、释放当前图与源缓冲，之后 tick 不再拷', () {
    final FakeFrameSource source = FakeFrameSource(sequence: 1);
    final FakeDecoder decoder = FakeDecoder(template.clone);
    final FramePull pull = FramePull(source: source, decode: decoder.decode);
    pull.start();
    expect(pull.isRunning, isTrue);

    pull.tick();
    final int probes = source.probeCount;
    pull.dispose();

    expect(pull.isRunning, isFalse);
    expect(pull.frames.value, isNull);
    expect(decoder.produced.single.debugDisposed, isTrue);
    expect(source.disposeCount, 1);

    pull.tick();
    expect(source.probeCount, probes, reason: 'dispose 之后不该再碰原生实例');
    expect(decoder.calls, hasLength(1));
  });

  testWidgets('Timer：按注入间隔真的触发；dispose 之后不再触发', (WidgetTester tester) async {
    final FakeFrameSource source = FakeFrameSource(sequence: 1);
    final ui.Image templateImage =
        (await tester.runAsync(() => createTestImage(width: 2, height: 2, cache: false)))!;
    final FakeDecoder decoder = FakeDecoder(templateImage.clone);
    final FramePull pull = FramePull(
      source: source,
      interval: const Duration(milliseconds: 10),
      decode: decoder.decode,
    );
    pull.start();
    // start() 立刻拉一帧，之后每 10ms 一拍；每拍都换 sequence，好让每拍都真的拷。
    for (int i = 0; i < 3; i++) {
      source.sequence++;
      await tester.pump(const Duration(milliseconds: 10));
    }
    expect(source.probeCount, greaterThanOrEqualTo(4));

    pull.dispose();
    final int probes = source.probeCount;
    await tester.pump(const Duration(milliseconds: 50));
    expect(source.probeCount, probes);
    templateImage.dispose();
  });
}
