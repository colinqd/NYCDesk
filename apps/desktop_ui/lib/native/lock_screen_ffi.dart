// 锁屏远端 FFI 常量与状态快照（v1.33，schema_rev 12/13/32）。
//
// 单独一份而不是塞进 ffi.dart：控制器 / 通道 / 测试都要引用同一组常量与快照类型，
// 而 ffi.dart 的绑定层（NycdeskLockState 结构体与 lookup）只负责把 DLL 的值搬进来。
// 常量与 native/ffi/nycdesk_ffi.h 同值，改一边必须改另一边。

/// 锁屏结果（`lock_screen_ack` 到达）。payload = 12 字节小端：int32 ok、int32 lock_error、
/// uint32 seq。真实值一律取快照。
const int nycdeskEventLockScreenState = 18;

/// 宿主推送的锁相关状态（`lock_state` 或 `lock_share_state` 到达）。payload = 12 字节小端：
/// int32 kind（0 = lock_state，1 = lock_share_state）、int32 value、uint32 seq。
/// 真实值一律取快照。
const int nycdeskEventLockState = 19;

const int nycdeskLockErrNone = 0;
const int nycdeskLockErrUnsupported = 1;
const int nycdeskLockErrFailed = 2;

/// 锁屏画面共享状态（与协议 `LockSharePhase` 同值）。
const int nycdeskLockShareStopped = 0;
const int nycdeskLockShareSharing = 1;
const int nycdeskLockShareFailed = 2;

/// 锁屏画面共享失败原因（与协议 `LockShareReason` 同值）。
const int nycdeskLockShareReasonOk = 0;
const int nycdeskLockShareReasonServiceUnavailable = 1;
const int nycdeskLockShareReasonServiceBusy = 2;
const int nycdeskLockShareReasonServiceTooOld = 3;
const int nycdeskLockShareReasonLocal = 4;

/// v1.33 锁屏远端状态快照（`nycdesk_lock_screen_status` 的 out 参数）。
///
/// `locked` 是远端此刻锁着（ack ok 或 lock_state=Locked）；`lockShareState` /
/// `lockShareReason` 是宿主推来的锁屏画面共享状态与失败原因（失败时界面必须说清
/// 「画面黑不是断线」以及下一步去哪）。
class LockScreenStatusSnapshot {
  const LockScreenStatusSnapshot({
    this.haveState = false,
    this.ok = false,
    this.locked = false,
    this.lockError = 0,
    this.errorCode = nycdeskLockErrNone,
    this.seq = 0,
    this.pending = false,
    this.haveLockState = false,
    this.lockStateSeq = 0,
    this.lockShareState = nycdeskLockShareStopped,
    this.lockShareReason = nycdeskLockShareReasonOk,
    this.lockShareSeq = 0,
  });

  /// 1 = 收到过 `lock_screen_ack`。
  final bool haveState;

  /// 最近一次 ack 是否成功。
  final bool ok;

  /// 远端此刻锁着（ack ok 或 `lock_state=Locked`）。
  final bool locked;

  /// `LockWorkStation` 失败时的 `GetLastError`；0 = 无。
  final int lockError;

  /// `nycdeskLockErr*`。
  final int errorCode;

  /// 最近一次 ack 回显的请求序号。
  final int seq;

  /// 请求已登记 / 已发出、在等 ack。
  final bool pending;

  /// 1 = 收到过 `lock_state` 推送。
  final bool haveLockState;

  /// 最近一次 `lock_state` 的 seq（宿主实例内单调，宿主重启归零）。
  final int lockStateSeq;

  /// `nycdeskLockShare*`。
  final int lockShareState;

  /// `nycdeskLockShareReason*`。
  final int lockShareReason;

  /// 最近一次 `lock_share_state` 的 seq。
  final int lockShareSeq;
}
