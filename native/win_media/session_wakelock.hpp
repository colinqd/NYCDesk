// 会话期的电源请求：采集开着的时候，不许显示器自己省电、也不许整机休眠。
//
// 为什么这条属于「画面丢失」而不是「省电优化」：
// 显示器一进 DPMS 关闭，DWM 就不再为这块输出合成；WGC 的帧来自 DWM 的合成结果，
// 于是远端看到的是**画面定格**（GDI 更糟：它继续 BitBlt 那个冻结的表面，看起来也像「画面不动」），
// 而会话本身还活着、心跳正常 —— 用户描述就是「用着用着画面没了」。
// 远程桌面宿主在会话期持有 ES_DISPLAY_REQUIRED 是标准做法（被控端屏幕本来就不需要省电）。
//
// 三条纪律：
//   ① 只在**采集会话**在的时候持锁（不是进程一起来就持）：会话结束立刻还原，不要把
//      「远程在用」这个前提外的整机行为改掉；
//   ② 还原必须**只用 ES_CONTINUOUS 单独调用**（文档要求），不能把之前拿到的 flags 再传一遍；
//   ③ 引用计数：同一个线程上可能有不止一个对象（换级、重建都会新建一个），最后一个析构才还原，
//      否则先析构的那个会把还会持续的会话的请求清掉。
//
// 线程语义：SetThreadExecutionState 是**按线程**的请求（系统按线程聚合），所以本类的
// 构造与析构必须在同一个线程上 —— 采集会话正好满足（Init/Shutdown 都在会话线程）。

#ifndef NYCDESK_WIN_MEDIA_SESSION_WAKELOCK_HPP_
#define NYCDESK_WIN_MEDIA_SESSION_WAKELOCK_HPP_

namespace nycdesk {
namespace media {
namespace win {

class SessionWakeLock final {
 public:
  SessionWakeLock() noexcept;
  ~SessionWakeLock();

  SessionWakeLock(const SessionWakeLock&) = delete;
  SessionWakeLock& operator=(const SessionWakeLock&) = delete;

  // 这一次构造是否真的置起了请求（SetThreadExecutionState 失败时为 false）。
  // 探针/测试读它；产品路径不靠它做判断 —— 拿不到电源请求只是省电策略没被压住，
  // 不该让采集失败。
  bool active() const noexcept { return active_; }

 private:
  bool active_{false};
};

}  // namespace win
}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_WIN_MEDIA_SESSION_WAKELOCK_HPP_
