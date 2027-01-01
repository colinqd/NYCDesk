package com.nycdesk.app.net

import com.nycdesk.app.protocol.CursorMsg
import com.nycdesk.app.view.LetterboxFit
import kotlin.math.abs

/**
 * 主控端的光标通道状态机（纯 Kotlin，零 `android.*` 依赖，JVM 单测直跑）。
 *
 * 为什么它住 `net/` 而不是 `view/`：这里是**协议接收侧**的状态机（seq 丢旧、pts 对齐、
 * 形状 LRU 与重发请求、烘焙开关、读数），与 [SessionClient] 的回包解析同一层；`view/` 只留
 * 绘制（[com.nycdesk.app.view.RemoteViewport] 与覆盖层）。平台层 LOC 预算也不是原因，
 * 归宿是原因：`net/ViewportAck.kt` 早就按同一条规则 import `view.SourceRect`，方向不新。
 *
 * 它回答四个问题，每一个都对应一条**肉眼可见**的错误：
 *   1. **什么时候画哪一条 cursor**：按 `pts_us` 对齐到正在显示的那一帧（§3.5）。画早了 =
 *      指针先于画面跳到新位置；宁可慢一帧，也不把指针画到错误的位置上。但等待有上限
 *      （[PTS_WAIT_TIMEOUT_MS] = 50ms）：上屏间隔一长（低帧率或解码/渲染积压），无限等会把
 *      期间每一条 cursor 都覆盖掉、光标跟着视频一起冻住；等满 50ms 墙钟还没等到 pts 足够的
 *      帧，就把最新 pending 直接画在当前画面上（指针最多领先画面 50ms），用
 *      [Stats.ptsTimeouts] 记账。
 *   2. **形状从哪来**：按 `shape_id` 缓存 32 张位图（LRU），被淘汰后再遇到就发
 *      `cursor_shape_request` 要回来（§3.7）。没有形状时不画，绝不把热点当 (0,0) 硬画。
 *   3. **画在哪**：归一坐标（0..10000，相对被控端**目标屏**）经 [LetterboxFit] 换算成
 *      控件像素 —— 缩放 / letterbox / 平移 / 裁剪窗口全都在那一个对象里。
 *      落在这一帧覆盖范围之外（黑边、或裁剪帧没覆盖到的桌面）就不画。
 *   4. **该不该画**：`visible=false`、`transform_version` 与当前帧不一致、`display_id`
 *      与当前帧不一致、`cursor_baked=true`，四种情况都不画（§3.5 / §3.6 / §3.7）。
 *
 * 线程模型：读线程写（[onCursor] / [onShape]），UI 线程读（[placement] / [stats]）。
 * 一把锁保护全部状态 —— 与 [RemoteViewport] 不同（它只在 UI 线程上跑）。
 */
class CursorChannel(
    /** 缓存容量（§3.7 定的是 32 张）。 */
    private val cacheCapacity: Int = DEFAULT_CAPACITY,
    /** 单调时钟（毫秒）。测试注入假时钟，产品用 [System.nanoTime]。 */
    private val nowMs: () -> Long = { System.nanoTime() / 1_000_000L },
) {
    /** 本端算出来的落点（控件像素）与要用的位图。 */
    data class Placement(
        /** 位图左上角（已扣掉热点、已按显示缩放换算）。 */
        val left: Float,
        val top: Float,
        /** 显示尺寸（位图尺寸 × 缩放）。 */
        val width: Float,
        val height: Float,
        val shape: CursorMsg.Shape,
    )

    /** 收包读数（每秒一行的 `cursor_rx` 用它）。 */
    data class Stats(
        val cursorBaked: Boolean,
        val rows: Long,
        val rowsPerSecond: Double,
        val droppedStale: Long,
        val shapesCached: Int,
        val shapeRequests: Long,
        val lastXNorm: Int,
        val lastYNorm: Int,
        /** 与上一条相比的归一化位移（0..10000 空间）：验收用它证明「真的在动」。 */
        val lastDeltaNorm: Int,
        /** 最后一条落地的 cursor 的 pts 与那一刻已上屏帧的 pts：对不上就永远不落地。 */
        val lastPtsUs: Long,
        val presentedPtsUs: Long,
        /** 等上屏帧 pts 超时（满 50ms）后强制落地的次数：>0 说明低帧率兜底生效了。 */
        val ptsTimeouts: Long,
    )

    /**
     * 一条 cursor 到达。返回 `true` = 状态变了（调用方据此安排重绘）。
     *
     * @param presentedPtsUs 当前**已经上屏**那一帧的 pts（还没有帧时传 -1）。
     */
    fun onCursor(cursor: CursorMsg.Cursor, presentedPtsUs: Long): Boolean {
        synchronized(lock) {
            // 乱序/重放：seq 不增就丢（TCP 不乱序，但重连/换路时同一个 seq 空间会重叠）。
            if (cursor.seq <= lastSeq) {
                ++droppedStale
                return false
            }
            lastSeq = cursor.seq
            ++rowsReceived
            // 来了 cursor = 对端在跑通道 = 它已经不烘焙了（见 cursorBaked 的注释）。
            if (cursorBaked) cursorBaked = false
            pending = cursor
            if (cursor.shapeId != 0L && !cache.containsKey(cursor.shapeId)) {
                // 同一张形状在途时不重复请求：60 Hz 的光标每秒来 60 条，每条都发就是把上行打满，
                // 被控端还会一秒重发 60 次同一张位图。
                if (pendingShapeRequest != cursor.shapeId) {
                    pendingShapeRequest = cursor.shapeId
                    ++shapeRequests
                }
            }
            presented = presentedPtsUs
            return commitLocked(nowMs())
        }
    }

    /** 形状位图到达（长度不符/不认识的直接丢，绝不用它画）。返回 `true` = 可以重绘了。 */
    fun onShape(shape: CursorMsg.Shape): Boolean {
        if (!shape.isValid()) return false
        synchronized(lock) {
            cache.remove(shape.shapeId)
            cache[shape.shapeId] = shape
            while (cache.size > cacheCapacity) {
                val eldest = cache.keys.first()
                cache.remove(eldest)
            }
            if (pendingShapeRequest == shape.shapeId) pendingShapeRequest = 0L
            return commitLocked(nowMs())
        }
    }

    /**
     * 一帧上屏（解码器报告的 pts）。返回 `true` = 光标落地了。
     *
     * `ptsUs == null` = 不改写 presented，只用当前水位重新评估一次：50ms 兜底到期时由
     * UI 线程调用，此时没有新帧上屏，但等待已满 [PTS_WAIT_TIMEOUT_MS]，[commitLocked]
     * 会把最新 pending 直接落地（见 [ptsWaitRemainingMs]）。
     *
     * 为什么是 `Long?` 而不是 `Long = presented`：默认实参在**进锁前**求值，会与解码
     * 线程的 [onFramePresented] 并发读到旧水位再写回去，把 presented 倒退（32 位还有
     * long 撕裂）；可空参数保证 presented 只在锁内读写（NYCD-510 M2）。
     */
    fun onFramePresented(ptsUs: Long? = null): Boolean {
        synchronized(lock) {
            if (ptsUs != null) presented = ptsUs
            return commitLocked(nowMs())
        }
    }

    /**
     * 还要等多久才到 [PTS_WAIT_TIMEOUT_MS] 兜底（毫秒，0 = 已到期）；当前没有在等上屏帧时
     * 为 null。UI 线程据此 postDelayed 一次 [onFramePresented]（无参 = 复查同一 presented
     * 水位），不轮询。
     */
    val ptsWaitRemainingMs: Long?
        get() = synchronized(lock) {
            val cursor = pending ?: return null
            if (presented < 0 || cursor.ptsUs <= presented || waitSinceMs < 0) return null
            (waitSinceMs + PTS_WAIT_TIMEOUT_MS - nowMs()).coerceAtLeast(0L)
        }

    /**
     * 当前这一帧的几何（UI 线程每帧同步一次）。[fit] 是 [RemoteViewport.fit] 的出口 ——
     * 它已经带着 source（这一帧覆盖桌面的哪一块），所以黑边与裁剪都在它里面。
     *
     * [desktopPixelWidth] 是**桌面**有多少物理像素宽（= 帧像素宽 ÷ source.width）。位图
     * （shape.pixels）是桌面物理像素口径，缩放系数只能按「控件里这一帧多宽 ÷ 桌面多宽」算;
     * 用帧宽算会在裁剪帧上把指针放大/缩小一个 source 宽度的倍数。
     */
    fun onGeometry(
        fit: LetterboxFit,
        displayId: Int,
        transformVersion: Long,
        desktopPixelWidth: Double,
    ) {
        synchronized(lock) {
            frame = fit
            desktopWidthPx = desktopPixelWidth
            if (!fit.isEmpty && fit.source.width > 0.0 && fit.source.height > 0.0) {
                desktopId = displayId
                transformVersionAtFrame = transformVersion
                revealed = true
            }
        }
    }

    /** 会话结束/重连：清空一切（形状缓存、seq 水位、烘焙真值与读数）。 */
    fun reset() {
        synchronized(lock) {
            cache.clear()
            pending = null
            shown = null
            lastSeq = -1L
            presented = -1L
            waitSinceMs = -1L
            ptsTimeouts = 0L
            frame = null
            revealed = false
            desktopId = -1
            transformVersionAtFrame = -1L
            desktopWidthPx = 0.0
            pendingShapeRequest = 0L
            // 新会话要重新协商烘焙真值：上一场已经解除烘焙，不代表下一台宿主也不烘焙。
            cursorBaked = true
            rowsReceived = 0L
            droppedStale = 0L
            shapeRequests = 0L
            lastXNorm = 0
            lastYNorm = 0
            lastDeltaNorm = 0
            lastPtsUs = 0L
            lastLeft = null
            lastTop = null
            windowStartMs = nowMs()
        }
    }

    /**
     * 被控端在 `session.start.cursor_baked` 里报的真值，外加一条更强的证据：[onCursor]。
     *
     * 为什么它是硬开关而不是尽力而为：true = 画面里**已经有**一个指针，本地再画一个就是两个
     * （§3.7 判据直接判失败）；false = 画面里没有指针，本地不画就是"一个都没有"。
     *
     * 为什么收到 cursor 就置 false：通道只在对端**停止烘焙之后**才激活（被控端先
     * SetCursorBaking(false)，失败就放弃通道并继续烘焙），所以「来了 cursor」本身就证明
     * 画面里没有指针。只信 START 的话，那条 START 一旦错过（老路径、回调注册晚于到达），
     * 就会永远停在 baked=true 上：一条都不画，而日志全是正常的（2026-12-09 模拟机现场
     * `rows=1 applied=1 baked=1 enabled=0`，屏幕上一颗指针都没有）。
     */
    var cursorBaked: Boolean = true
        private set

    /**
     * 换掉「指针在不在视频里」这个真值（`baked` = true 表示它重新烘进视频了），本地跟着收起/继续画。
     *
     * 两个来源共用这一个入口，因为它们是**同一次状态转移**：
     *  * `session.start.cursor_baked`（协商时，不带水位）—— 只换真值；
     *  * `session.cursor_fallback`（schema_rev 27，COL-228，运行期回退）—— 同时带一个水位：
     *    [lastSeq] 之前的光标一律当旧值丢弃，否则队列里迟到的两条会把指针又拽回断流前的位置。
     * 合在一个锁里做，两件事就不会在中间被一条 cursor 插队。
     */
    fun setCursorBaked(baked: Boolean, lastSeq: Long = -1L) {
        synchronized(lock) {
            // 回退前最后一条的 seq 就是水位：<= 它的迟到 cursor 在 onCursor 里按旧值丢掉。
            if (lastSeq > this.lastSeq) this.lastSeq = lastSeq
            cursorBaked = baked
            if (baked) {
                shown = null
                pending = null
                waitSinceMs = -1L
            }
        }
    }

    /** 需要发给被控端的 shape_id（0 = 不需要）。取走后清零 —— 同一张形状只请求一次。 */
    fun takeShapeRequest(): Long = synchronized(lock) {
        val id = pendingShapeRequest
        pendingShapeRequest = 0L
        id
    }

    /** 本地合成是否生效：协商过（[setCursorBaked] 收到 false）且没有烘焙。 */
    val enabled: Boolean
        get() = synchronized(lock) { !cursorBaked }

    /**
     * 当前该画的那个光标（UI 线程每次重绘前取一次）。`null` = 不画。
     *
     * 判据按顺序（每一条都对应 §3.5/§3.6 的一句，见类注释）。
     */
    fun placement(): Placement? {
        synchronized(lock) {
            if (cursorBaked || !revealed) return null
            val cursor = shown ?: return null
            val fit = frame ?: return null
            if (!cursor.visible) return null
            if (cursor.transformVersion != transformVersionAtFrame) return null
            if (desktopId >= 0 && cursor.displayId != desktopId) return null
            val shape = cache[cursor.shapeId] ?: return null

            val u = cursor.xNorm.coerceIn(0, NORM_MAX) / NORM_MAX.toDouble()
            val v = cursor.yNorm.coerceIn(0, NORM_MAX) / NORM_MAX.toDouble()
            val source = fit.source
            val s1 = source.left + source.width
            val t1 = source.top + source.height
            // 落在这一帧覆盖的桌面范围之外：不画。letterbox 里的点击会被夹到画面边缘，
            // 但指针不是"操作"，画到黑边上就是凭空一个指针漂在框外。
            if (u < source.left - EPS || u > s1 + EPS || v < source.top - EPS || v > t1 + EPS) {
                return null
            }
            val (screenX, screenY) = fit.denormalize(cursor.xNorm, cursor.yNorm)
            if (screenX < fit.offsetX - EPS || screenX > fit.offsetX + fit.contentWidth + EPS) {
                return null
            }
            if (screenY < fit.offsetY - EPS || screenY > fit.offsetY + fit.contentHeight + EPS) {
                return null
            }
            // 热点随位图一起缩（§3.6 最后一句：不能只缩图像不缩热点）。
            val scale = cursorScale(fit, desktopWidthPx)
            lastLeft = (screenX - shape.hotspotX * scale).toFloat()
            lastTop = (screenY - shape.hotspotY * scale).toFloat()
            return Placement(
                left = lastLeft!!,
                top = lastTop!!,
                width = (shape.width * scale).toFloat(),
                height = (shape.height * scale).toFloat(),
                shape = shape,
            )
        }
    }

    /** 每秒一行的读数。[rollWindow] 为 true 时把「每秒条数」的窗口重新起算。 */
    fun stats(rollWindow: Boolean): Stats {
        synchronized(lock) {
            val now = nowMs()
            val span = (now - windowStartMs).coerceAtLeast(1L)
            val rate = rowsReceived * 1000.0 / span
            val snapshot = Stats(
                cursorBaked = cursorBaked,
                rows = rowsReceived,
                rowsPerSecond = rate,
                droppedStale = droppedStale,
                shapesCached = cache.size,
                shapeRequests = shapeRequests,
                lastXNorm = lastXNorm,
                lastYNorm = lastYNorm,
                lastDeltaNorm = lastDeltaNorm,
                lastPtsUs = lastPtsUs,
                presentedPtsUs = presented,
                ptsTimeouts = ptsTimeouts,
            )
            if (rollWindow) {
                windowStartMs = now
                rowsReceived = 0
            }
            return snapshot
        }
    }

    // ---- 内部状态（全部在 lock 下访问）----
    private val lock = Any()
    // 插入顺序 + 「命中先删再放」= LRU（避免依赖 accessOrder 的两种等价写法各写一份）。
    private val cache = LinkedHashMap<Long, CursorMsg.Shape>(16, 0.75f, false)
    private var pending: CursorMsg.Cursor? = null
    private var shown: CursorMsg.Cursor? = null
    private var lastSeq: Long = -1L
    private var presented: Long = -1L
    private var frame: LetterboxFit? = null
    private var revealed = false
    private var desktopId: Int = -1
    private var transformVersionAtFrame: Long = -1L
    private var desktopWidthPx: Double = 0.0
    private var pendingShapeRequest: Long = 0L
    private var windowStartMs: Long = nowMs()
    private var rowsReceived: Long = 0L
    private var droppedStale: Long = 0L
    private var shapeRequests: Long = 0L
    private var lastXNorm: Int = 0
    private var lastYNorm: Int = 0
    private var lastDeltaNorm: Int = 0
    private var lastPtsUs: Long = 0L
    private var ptsTimeouts: Long = 0L
    private var waitSinceMs: Long = -1L
    private var lastLeft: Float? = null
    private var lastTop: Float? = null

    /**
     * 待显示的那一条能否落地：帧比它新才算（宁可慢一帧，不画错位置）；但最多等
     * [PTS_WAIT_TIMEOUT_MS]，超时后把最新 pending 直接画在当前画面上。
     */
    private fun commitLocked(now: Long): Boolean {
        val cursor = pending ?: return false
        // presented < 0 = 还没有任何一帧上过屏：此刻画出来就是画在"没有画面"的位置上。
        if (presented < 0) return false
        var forced = false
        if (cursor.ptsUs > presented) {
            // 起点只记第一条被压住的 cursor：后来者覆盖 pending 时不能把等待计时重置，
            // 否则 60Hz 的 cursor 流每 16ms 就来一条、永远等不到 50ms，等于没有兜底。
            if (waitSinceMs < 0) waitSinceMs = now
            if (now - waitSinceMs < PTS_WAIT_TIMEOUT_MS) return false
            forced = true
        }
        if (!cache.containsKey(cursor.shapeId)) {
            // 形状还没到：位置记下来（它不依赖形状），等形状到了 [onShape] 再落地。
            return false
        }
        if (forced) ++ptsTimeouts
        shown = cursor
        pending = null
        waitSinceMs = -1L
        lastPtsUs = cursor.ptsUs
        if (lastXNorm != cursor.xNorm || lastYNorm != cursor.yNorm) {
            lastDeltaNorm = abs(cursor.xNorm - lastXNorm) + abs(cursor.yNorm - lastYNorm)
            lastXNorm = cursor.xNorm
            lastYNorm = cursor.yNorm
        }
        return true
    }

    companion object {
        const val DEFAULT_CAPACITY: Int = 32
        const val NORM_MAX: Int = 10000

        /**
         * 光标等上屏帧 pts 的最长时间（毫秒）：50ms ≈ 20Hz 的兜底节拍，也是指针允许
         * 领先当前画面的上限。
         *
         * 口径按**墙钟**：从第一条被压住的 cursor 到达起算，若它对应的 pts 帧（或更晚的
         * 帧）50ms 内还没上屏就触发。名义 30fps 正常 33ms 内不会触发，但解码/渲染积压、
         * 丢帧让该帧上屏超过 50ms 时同样会触发；它不是「帧率 <20fps」的档位判断，作用是
         * 让光标不跟着视频的实际上屏间隔一起冻结（NYCD-510 L5）。
         */
        const val PTS_WAIT_TIMEOUT_MS: Long = 50L
        private const val EPS = 1.0 / NORM_MAX
    }
}

/**
 * 位图缩放 = 控件里**整块桌面**的宽 ÷ 桌面物理宽。
 *
 * 位图是桌面物理像素口径，而 fit.contentWidth 只是这一帧槽位的宽（裁剪帧时 =
 * 整块桌面显示宽 × source.width）；少除 source.width 会把裁剪帧上的指针画小一半
 * （NYCD-509 low）。desktopWidthPx ≤ 0（几何还没到）时按 1:1 画。
 */
private fun cursorScale(fit: LetterboxFit, desktopWidthPx: Double): Double {
    if (!(desktopWidthPx > 0.0)) return 1.0
    val desktopVisibleWidth =
        if (fit.source.width > 0.0) fit.contentWidth / fit.source.width else fit.contentWidth
    return desktopVisibleWidth / desktopWidthPx
}
