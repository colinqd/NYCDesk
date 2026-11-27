package com.nycdesk.app.media

/**
 * 解码器与「当前那个 Surface」的绑定槽。
 *
 * 为什么需要它：MediaCodec 把 Surface 记在 `configure` 那一刻，之后 Surface 失效它**不报错**，
 * 只是把帧渲染到一个没人显示的地方。而 SurfaceView 的 surface 会被系统销毁重建 ——
 * 切后台（Activity 被 stop）、旋转、分屏切换都会发生。旧代码在 `surfaceDestroyed` 里什么都不做、
 * 且 `launchDecoder` 里有 `if (videoDecoder != null) return`，于是回前台时拿到的是一个绑在
 * **已失效 Surface** 上的解码器：帧还在到、解码还在跑、屏幕永久黑（日志里一行错误都没有）。
 * 用户报的「会话中途画面丢失」里，「切后台再回来」这一类就是它。
 *
 * 判据三条，都放在这里（而不是散在 Activity 里）：
 *   * key 变了或还没有解码器 → 必须新建（旧的先拆）；
 *   * key 相同 → 复用，不重建（重建会丢 GOP，画面要等下一个 IDR）；
 *   * surface 销毁 → **只拆绑在那个 key 上的那一个**。
 *
 * 最后一条是踩过的坑：SurfaceView 换 surface 时，「新 surface 的 created」可能先于
 * 「旧 surface 的 destroyed」被投递。无条件的 release() 会把刚建好的解码器一起拆掉，
 * 表现为「切后台回来还是黑屏，而且这次连 MediaCodec 都没了」——比原来的 bug 更难查。
 *
 * key 用 `Any`（调用方传 Surface 本身）而不是 Int：对象身份比较没有哈希碰撞风险，
 * 两个不同次创建的 surface 一定不相等。
 *
 * 纯逻辑、不碰 android.*，JVM 单测可以逐条驱动 —— MediaCodec 本身只能在设备上验。
 */
class DecoderSlot<T : Any>(private val closeDecoder: (T) -> Unit) {

    private var decoder: T? = null
    private var key: Any? = null

    /** 当前解码器（没有则 null）。 */
    fun current(): T? = decoder

    /** 当前绑定的 key（null = 没绑）。 */
    fun boundKey(): Any? = key

    /**
     * 某个 surface 可用了：需要时建一个并绑定 [key]。
     *
     * @param create 真正创建解码器的动作；只有需要重建时才调用。
     * @return 是否**新建**了解码器（false = 复用原来那个，或 [key] 被拒绝）。
     */
    fun acquire(key: Any?, create: () -> T): Boolean {
        if (key == null) {
            return false
        }
        if (decoder != null && this.key === key) {
            return false
        }
        release()
        decoder = create()
        this.key = key
        return true
    }

    /** surface 销毁：只有它正是当前绑定的那个才拆（乱序回调不许误伤新解码器）。 */
    fun releaseIf(key: Any?) {
        if (key != null && this.key === key) {
            release()
        }
    }

    /** 无条件拆掉（断开连接/Activity 销毁时用）。 */
    fun release() {
        val existing = decoder ?: return
        decoder = null
        key = null
        closeDecoder(existing)
    }
}
