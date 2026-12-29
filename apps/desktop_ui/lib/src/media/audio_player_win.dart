// 声音与静音的主控端控制器（v1.22 / schema_rev 29，COL-255）。
//
// 两件事必须分开，这是本文件的唯一要点：
//   * **声音**：被控端麦克风下行 → 本机播放（audio_*）；
//   * **静音**：被控端**本机扬声器**的开关（host_audio*）—— 远端静音。
// 用户说"静音"时指的是后者：关掉本端播放不会让对面房间安静下来。
//
// 为什么平台实现只在 Windows：AAC-LC 解码走 Media Foundation、输出走 WASAPI
// （native/win_media/audio_player_win.cpp）。Linux 桌面壳没有这条能力，FFI 的
// `audio_available` 返回 0，界面就不显示声音入口 —— 而不是给一个按下去永远静默的按钮。
//
// 两条硬语义（与摄像头同一条纪律）：
//   1. `available == false` 就不显示入口（本版本没接入 / 会话还没建立）；
//   2. 静音按钮**不做乐观置位**：点了之后只标记 pending，真实状态等 host_audio_state
//      回来（被控端可能不支持、可能失败），否则一次失败之后按钮就跟对端长期相反，
//      而用户只能靠听来发现。

import 'dart:async';

import 'package:flutter/foundation.dart';

import '../../native/desktop_native.dart';
import '../../protocol/gen/errors_gen.dart';
import '../../native/ffi.dart'
    show
        HostAudioStatusSnapshot,
        nycdeskAudioErrBusy,
        nycdeskAudioErrDenied,
        nycdeskAudioErrFailed,
        nycdeskAudioErrNoDevice,
        nycdeskAudioErrUnsupported,
        nycdeskAudioStateDenied,
        nycdeskAudioStateError,
        nycdeskAudioStateOff,
        nycdeskAudioStateStarting,
        nycdeskAudioStateStreaming,
        nycdeskHostAudioErrNone,
        nycdeskHostAudioErrUnsupported,
        nycdeskErrUnsupported,
        nycdeskOk;

/// 声音这一路在界面上的四态（+ 未开）。
enum AudioState { off, starting, on, denied, failed }

/// 声音开关。用户语义 = 「听被控端的麦克风」。
class AudioController extends ChangeNotifier {
  AudioController({required this.channel}) {
    _subscription = channel.audioStateEvents.listen(_onEvent);
  }

  final AudioChannel channel;
  StreamSubscription<AudioStateEvent>? _subscription;

  AudioState _state = AudioState.off;
  String? _message;

  AudioState get state => _state;
  String? get message => _message;

  /// 没有导出（本版本未接入）或会话不在跑时，界面不显示这个入口。
  bool get available => channel.audioSupported && channel.audioAvailable;

  /// 常驻工具条入口的提示（NYCD-433 批 1 · D2 搬家后提示跟着按钮走）：
  /// 点下去会发生什么；没有能力时说明为什么点了没用。与面板读数各说各的角度——
  /// 提示说「会发生什么」，读数说「现在是什么」。
  String get actionLabel {
    if (!available) {
      return '不可用';
    }
    return switch (_state) {
      AudioState.on => '关闭声音',
      AudioState.starting => '正在打开…',
      AudioState.denied => '重试打开声音',
      AudioState.failed => '重试打开声音',
      AudioState.off => '打开声音',
    };
  }

  Future<void> toggle() async {
    if (!available) {
      return;
    }
    if (_state == AudioState.on || _state == AudioState.starting) {
      await stop();
    } else {
      await start();
    }
  }

  Future<void> start() async {
    if (!available) {
      return;
    }
    // 只是"请求已发出"：真正能播要等对端回 streaming（带回 ASC）。
    _state = AudioState.starting;
    _message = null;
    notifyListeners();
    final int rc = channel.audioStart();
    if (rc != nycdeskOk) {
      _state = AudioState.failed;
      _message = '请求打开声音失败（FFI 错误码 $rc）';
      notifyListeners();
    }
  }

  Future<void> stop() async {
    final int rc = channel.audioStop();
    if (rc != nycdeskOk) {
      _message = '关闭声音失败（FFI 错误码 $rc）';
    }
    // 停止是**本端的决定**（不再听），不依赖对端回话；播放后端的释放由 audio_state
    // 的 Stopped 分支在 common 里完成，所以这里可以直接回到 off。
    _state = AudioState.off;
    notifyListeners();
  }

  void _onEvent(AudioStateEvent event) {
    switch (event.state) {
      case nycdeskAudioStateStreaming:
        _state = AudioState.on;
        _message = null;
      case nycdeskAudioStateDenied:
        _state = AudioState.denied;
        _message = audioErrorText(event.errorCode, event.message);
      case nycdeskAudioStateError:
        _state = AudioState.failed;
        _message = audioErrorText(event.errorCode, event.message);
      case nycdeskAudioStateStarting:
        _state = AudioState.starting;
        _message = null;
      case nycdeskAudioStateOff:
      default:
        _state = AudioState.off;
        _message = null;
    }
    notifyListeners();
  }

  @override
  void dispose() {
    unawaited(_subscription?.cancel());
    _subscription = null;
    super.dispose();
  }
}

/// 被控端外放静音（远端静音）。**不是**关掉本端播放。
class HostAudioController extends ChangeNotifier {
  HostAudioController({
    required this.channel,
    this.pendingTimeout = const Duration(seconds: 5),
  }) {
    // 先读**留存的快照**再订阅：被控端在会话建立时就推一条 seq=0 的真实状态，那一条很可能
    // 早于本控制器创建（握手阶段 / 连接页还没建），广播流不会为迟到的订阅者重放。只订阅
    // 的话，界面会一直显示「还没收到状态」，而用户第一次点按钮发的是"静音" —— 对一台
    // 本来就静音的被控端来说，那正是**最坏的一次猜测**。
    final HostAudioStatusSnapshot? retained = channel.hostAudioStatus;
    if (retained != null && retained.haveState) {
      _apply(retained.haveState, retained.ok, retained.muted, retained.errorCode,
          channel.hostAudioMessage);
    }
    _subscription = channel.hostAudioStateEvents.listen(_onEvent);
  }

  final HostAudioChannel channel;

  /// 发出静音请求后等 host_audio_state 的上限：对端不回话（旧宿主/丢包/忙）时
  /// 不能让 `_pending` 永不复位，否则按钮永久显示「等待被控端…」且拒绝再点（D-11）。
  final Duration pendingTimeout;

  StreamSubscription<HostAudioStateEvent>? _subscription;
  Timer? _pendingTimer;

  bool _pending = false;
  bool _haveState = false;
  bool _muted = false;
  int _errorCode = nycdeskHostAudioErrNone;
  String? _message;

  bool get available => channel.hostAudioSupported && channel.hostAudioAvailable;

  /// 还没收到过被控端的真实状态：界面必须显示"未知"，不能默认"未静音"（那是猜的）。
  bool get haveState => _haveState;
  bool get muted => _haveState && _muted;

  /// 被控端**这一版不支持**：按钮保持可点（用户可能换了被控端），但明确写出来。
  bool get unsupported => _errorCode == nycdeskHostAudioErrUnsupported;
  bool get pending => _pending;
  String? get message => _message;

  /// 按钮文案：写清"按下去会发生什么"。
  String get actionLabel {
    if (!available) {
      return '不可用';
    }
    if (_pending) {
      return '等待被控端…';
    }
    // 不支持时按钮**仍可点**（用户可能换一台被控端），但文案必须写清为什么现在点了没用。
    if (unsupported) {
      return '被控端不支持';
    }
    if (!_haveState) {
      return '让被控端静音';
    }
    return _muted ? '取消被控端静音' : '让被控端静音';
  }

  String get statusText {
    if (!available) {
      return '会话未建立，静音不可用';
    }
    if (unsupported) {
      return '被控端不支持静音（Linux 被控端本版没有实现）';
    }
    if (!_haveState) {
      return '还没收到被控端的静音状态';
    }
    return _muted ? '被控端扬声器已静音' : '被控端扬声器未静音';
  }

  Future<void> toggle() async {
    if (!available || _pending) {
      return;
    }
    // 不知道当前状态时请求"静音"：那是更安全的一侧（与协议枚举零值同一条判断）。
    requestMute(!(_haveState && _muted));
  }

  /// 请求把被控端扬声器静音/取消静音（只入队；真实状态仍等 host_audio_state）。
  ///
  /// 与 [toggle] 的区别：联动（隐私屏开启自动静音、关闭/会话结束恢复）需要在已有请求
  /// 在途时也能按顺序补发恢复请求 —— 协议侧按发送顺序执行，后一条会把状态落回目标值。
  /// 返回 FFI 错误码（0 = 已排队）。
  int requestMute(bool muted) {
    if (!available) {
      return nycdeskErrUnsupported;
    }
    _pending = true;
    _message = null;
    notifyListeners();
    final int rc = channel.hostAudioSetMute(muted: muted);
    if (rc != nycdeskOk) {
      _pending = false;
      _message = '请求静音失败（FFI 错误码 $rc）';
      notifyListeners();
      return rc;
    }
    // 成功排队后**不改** muted：等 host_audio_state 回来。对端一直不回话时到点复位，
    // 让用户能再点一次，而不是永久卡在「等待被控端…」。
    _pendingTimer?.cancel();
    _pendingTimer = Timer(pendingTimeout, () {
      _pendingTimer = null;
      if (!_pending) {
        return;
      }
      _pending = false;
      _message = '被控端没有回应静音请求，可再试一次';
      notifyListeners();
    });
    return rc;
  }

  void _onEvent(HostAudioStateEvent event) {
    _pendingTimer?.cancel();
    _pendingTimer = null;
    _pending = false;
    _apply(event.haveState, event.ok, event.muted, event.errorCode, event.message);
    notifyListeners();
  }

  /// 回包与留存快照走同一个入口：两条路各写一份就会出现"订阅来的对、快照来的错"。
  void _apply(bool haveState, bool ok, bool muted, int errorCode, String message) {
    _haveState = haveState;
    _muted = muted;
    _errorCode = errorCode;
    _message = ok ? null : hostAudioErrorText(errorCode, message);
  }

  @override
  void dispose() {
    _pendingTimer?.cancel();
    _pendingTimer = null;
    unawaited(_subscription?.cancel());
    _subscription = null;
    super.dispose();
  }
}

/// 声音失败原因：按错误码给出**下一步动作**，再接上一句 errors.toml 的原文。
///
/// 为什么两段都要：第一段告诉用户现在该做什么（插耳机 / 关掉占用的程序 / 等对方授权），
/// 第二段是运维对日志时能搜到的原话。只给后者，用户看到的是"新增：…"这种开发者语言。
String audioErrorText(int errorCode, String message) {
  final String? next = switch (errorCode) {
    nycdeskAudioErrNoDevice => '本机没有可用的播放设备（检查耳机/扬声器）',
    nycdeskAudioErrBusy => '本机播放设备被别的程序独占（关掉它再试一次）',
    nycdeskAudioErrDenied => '被控端没有允许使用音频',
    nycdeskAudioErrUnsupported => '当前环境不支持这个音频功能',
    nycdeskAudioErrFailed => '播放失败',
    _ => null,
  };
  final String detail = _codeDescription(switch (errorCode) {
    nycdeskAudioErrNoDevice => ProtocolErrorCode.audioNoDevice,
    nycdeskAudioErrBusy => ProtocolErrorCode.audioBusy,
    nycdeskAudioErrDenied => ProtocolErrorCode.audioDenied,
    nycdeskAudioErrUnsupported => ProtocolErrorCode.capabilityUnsupported,
    _ => ProtocolErrorCode.internal,
  });
  final String? extra = message.trim().isEmpty ? null : message.trim();
  final List<String> parts = <String>[
    if (next != null) next,
    if (detail.isNotEmpty) detail,
    if (extra != null) extra,
  ];
  return parts.isEmpty ? '声音打开失败' : parts.join('：');
}

/// 静音失败原因：同样先讲下一步动作，再给 errors.toml 原文。
String hostAudioErrorText(int errorCode, String message) {
  final String next = switch (errorCode) {
    nycdeskHostAudioErrUnsupported => '被控端本版没有静音实现（重试无用；可在被控端本机静音）',
    _ => '被控端静音失败（设备被切换或卸载，可以再点一次）',
  };
  final String detail = _codeDescription(errorCode == nycdeskHostAudioErrUnsupported
      ? ProtocolErrorCode.hostAudioUnsupported
      : ProtocolErrorCode.hostAudioFailed);
  final String? extra = message.trim().isEmpty ? null : message.trim();
  return <String>[
    next,
    if (detail.isNotEmpty) detail,
    if (extra != null) extra,
  ].join('：');
}

/// generated errors_gen.dart 里的中文说明（errors.toml 原文）。去掉开发者前缀"新增："——
/// 它对用户没有意义，但保留下来的后半句正是运维能在 schema 里搜到的原话。
String _codeDescription(ProtocolErrorCode code) {
  final String text = code.description;
  const String prefix = '新增：';
  return text.startsWith(prefix) ? text.substring(prefix.length) : text;
}
