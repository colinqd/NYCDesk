@file:Suppress("TooManyFunctions") // 拆分自 MainActivity 的扩展函数文件；按内聚切分后仍超过单文件 11 个函数的上限。

package com.nycdesk.app

import android.content.*
import android.content.pm.*
import android.content.res.*
import android.os.*
import android.util.Log
import android.view.*
import android.widget.*
import com.nycdesk.app.input.*
import com.nycdesk.app.media.*
import com.nycdesk.app.net.*
import com.nycdesk.app.protocol.*
import com.nycdesk.app.view.*
import java.util.*
import java.util.concurrent.*
import kotlin.math.*

/** 手势期间第一次本地几何变化：开测（幂等）。 */
internal fun MainActivity.noteLocalTransform(role: String) {
    if (gestureActive) return
    gestureActive = true
    gestureRole = role
    gestureStartMs = SystemClock.uptimeMillis()
    gestureProbeFrames = 0
    Choreographer.getInstance().postFrameCallback(frameProbe)
}

/** 松手：记下 0 点，等上报 / ack / 首帧各自补齐后再打一行。 */
internal fun MainActivity.finishGesture() {
    if (!gestureActive) return
    gestureActive = false
    gestureUiFrames = gestureProbeFrames
    gestureReleaseMs = SystemClock.uptimeMillis()
    gestureReportMs = -1L
    gestureAckMs = -1L
    gestureFirstFrameMs = -1L
    // 兜底打点：一条手势必须在日志里留下**一行**，缺的段记 -1。没有这一条，
    // 「某一段没到」与「这条手势根本没发生」在日志上无法区分。
    viewportHandler.postDelayed({ logSmoothness() }, SMOOTHNESS_REPORT_GRACE_MS)
}

/** 丢弃这一条手势窗口（几何没变、不上报；没什么可等的）。 */
internal fun MainActivity.resetSmoothnessWindow() {
    gestureReleaseMs = -1L
    gestureReportMs = -1L
    gestureAckMs = -1L
    gestureFirstFrameMs = -1L
    gestureRole = "none"
    gestureLocalUpdates = 0
}

/**
 * 把「为什么还没画面」的读数写进 PARTIAL 占位。
 *
 * 三类原因必须能分开，否则现场只能猜：帧没到（收帧 0）、帧到了但解码器没起来
 * （解码器: 未启动）、解码器报错（解码器: 错误: …）。旧版这些只在 logcat 里，
 * 用户拿不到，等于没有——而这块占位是没画面时唯一确定会显示的东西。
 *
 * 只在占位可见时写：首帧上屏后它已经 GONE，再改文本没有意义。
 */
/**
 * 首帧兜底的一拍：解码器起来 1 秒还没有任何输出帧，就主动向被控端要一颗 IDR。
 *
 * 为什么是"按时间"而不是"按丢帧"：现场第二种形态是 `收帧 30 · 首帧=无` —— 帧在到，
 * 但一个 IDR 也没有，闸门只能一直等；这时没有任何"丢了什么"可以当触发条件，只有时间。
 * 日志同时把"等了多久、收到了几帧、解码器起没起来"写在一行里（`first_frame=none`），
 * 下一条现场读数不必再靠推理。`reason=no_output` 只说明"还没有输出帧"；重问的节拍由
 * [FirstFrameWatchdog] 退避（1s→2s→4s→8s→10s），所以 `waited_ms` 可以是几十秒 ——
 * 那不是"每秒都在要"，2026-12-05 现场那 59 次重问已经不再可能。
 */
internal fun MainActivity.watchFirstFrame() {
    if (!connected) return
    val now = SystemClock.elapsedRealtime()
    // 谁在等首帧由 [VideoReceivePath] 判：**每一块新解码器**都有自己的等待，
    // 不能拿「这场会话上过屏没有」当判据 —— 那样锁屏解锁之后（会话早就上过屏）
    // 这条兜底永远不会跑，现场就是 `first_frame=none` 打完第一次之后再也不出声。
    if (!videoPath.poll(now)) return
    val waited = now - videoPath.waitingSinceMs()
    val sess = session
    val path = videoPath.stats()
    Log.w(
        TAG,
        "first_frame=none reason=no_output waited_ms=$waited" +
            " frames=${sess?.frameCount ?: 0} drop_timeout=${sess?.droppedTimeout ?: 0}" +
            " drops_keyframe=${sess?.droppedKeyframes ?: 0}" +
            " decoder=${videoPath.decoder() != null} rebinds=${path.rebinds}" +
            " fed=${path.fed} csd=${if (path.decoderHasCsd) 1 else 0}" +
            // 参数集在不在手上 = 新解码器能不能自己初始化。`absent` 时换 Surface 必然黑屏，
            // 而这一格以前在日志里没有，2026-12-11 的现场只能靠推理分开"没输入"和"输入缺参数集"。
            " params=${if (path.hasParameterSets) "cached" else "absent"}" +
            " size=${remoteVideoSize ?: "unreported"}" +
            " request=keyframe_request",
    )
}

/**
 * 光标被上屏帧 pts 压住时，按剩余等待时间（≤ [CursorChannel.PTS_WAIT_TIMEOUT_MS]）排一次
 * 兜底复查（[cursorTimeoutRunnable] 到期调 [CursorChannel.onFramePresented] 无参）；没有在
 * 等帧时什么都不做。只保留一个待执行回调（removeCallbacks 后再 post），后续 cursor 到来
 * 只会把同一个截止时刻重新排上，不会把 50ms 起点往后推。
 */
internal fun MainActivity.scheduleCursorWaitTimeout() {
    val remaining = cursorChannel.ptsWaitRemainingMs ?: return
    viewportHandler.removeCallbacks(cursorTimeoutRunnable)
    // +1ms 余量：Handler 与 nanoTime 的毫秒取整可能差 1，保证到期判定不会提前落空。
    viewportHandler.postDelayed(cursorTimeoutRunnable, remaining + 1L)
}

/**
 * 光标通道的每秒读数（验收口径）：`cursor_rx rows/s=… total=… shapes=… cached=… delta=… baked=…`。
 *
 * 为什么要这一行：验收要证明的是「视频 3 fps 时光标仍按 60 Hz 量级在动」。它给两个数：
 * 每秒收到的条数，以及**相邻两条之间的归一化位移**（位移为 0 = 指针其实没动，
 * 只有条数没有位移就是"看起来很忙"）。它只在真收到过光标消息时打，不刷屏。
 */
internal fun MainActivity.logCursorRate() {
    if (!connected) return
    val now = SystemClock.elapsedRealtime()
    if (now - cursorLogAtMs < CURSOR_LOG_INTERVAL_MS) return
    val first = cursorLogAtMs == 0L
    cursorLogAtMs = now
    if (first) return  // 第一拍只起算窗口，不给出一个 0.0/s 的假读数
    val stats = cursorChannel.stats(rollWindow = true)
    if (stats.rows == 0L) return
    val sess = session
    Log.i(
        TAG,
        // 格式串必须**一个**字面量、占位符个数与实参一一对得上：`"a" + "b".format(...)` 里的
        // `.format` 只作用于 "b"，实参却从第一个开始对位 —— 少一个 `%d`/多一个实参，都会让某个
        // `%d` 吃到一个 Double，抛 IllegalFormatConversionException 把整条会话读循环打死
        // （2026-12-09 模拟机现场：`died: ... d != java.lang.Double`，画面还在动、消息全停）。
        // pts/presented 一并打：光标要落在 `pts <= 已上屏帧的 pts` 之后，这两个数对不上就会
        // 一直不落地（画面静止时尤其明显）。
        ("cursor_rx rows/s=%.1f rows=%d total=%d.%d cached=%d req=%d delta=%d at=%d,%d " +
            "stale=%d baked=%d video_fps=%.1f pts=%d presented=%d timeout=%d").format(
                stats.rowsPerSecond, stats.rows, sess?.cursorRows ?: 0L, sess?.cursorShapes ?: 0L,
                stats.shapesCached, stats.shapeRequests, stats.lastDeltaNorm,
                stats.lastXNorm, stats.lastYNorm, stats.droppedStale,
                if (stats.cursorBaked) 1 else 0, infoRate.fps(),
                stats.lastPtsUs, stats.presentedPtsUs, stats.ptsTimeouts,
            ),
    )
}

internal fun MainActivity.updateVideoPlaceholder() {
    if (videoPlaceholder.visibility != View.VISIBLE) return
    val sess = session
    if (sess == null) {
        videoPlaceholder.text = PARTIAL_HEADER
        return
    }
    videoPlaceholder.text = videoPlaceholderText(
        VideoDiagSnapshot(
            frameCount = sess.frameCount,
            firstFrameRendered = firstFrameRendered,
            droppedTimeout = sess.droppedTimeout,
            droppedMismatch = sess.droppedMismatch,
            droppedStream = sess.droppedStream,
            droppedOverflow = sess.droppedOverflow,
            decoderStarted = videoPath.decoder() != null,
            size = remoteVideoSize,
            error = decoderErrorText,
        )
    )
}

/**
 * 挂接媒体帧回调并启动解码器。SurfaceView 的 surface 可能尚未创建，
 * 用 SurfaceHolder.Callback 在 surfaceCreated 时再 configure MediaCodec。
 */
/**
 * 挂接这条会话的媒体回调（COL-267）。
 *
 * 为什么与「起解码器」拆开：声音（被控端麦克风下行）的包回调原先写死在起解码器那一段里，
 * 而那段只在**进画面**时跑。控制页上把「声音」打开，包照常到、回调却没人接 ——
 * 按钮写着「已开」（回执是真的），用户听到的是沉默。会话回调属于**会话**，
 * 画面与解码器属于**画面**，两件事从这一批起各自有入口。
 */
internal fun MainActivity.attachSessionStreams() {
    val sess = session ?: return
    // 可视区的回答在这里落地：收到 ack 才知道被控端实际裁了哪一块、输出多大。
    sess.onViewportAck = { ack -> onViewportAck(ack) }
    // 光标通道（schema_rev 26）：新会话从零开始 —— 形状缓存也清（shape_id 是**被控端**
    // 的内容哈希，换一台机器同一个 id 未必是同一张位图）。
    cursorChannel.reset()
    cursorOverlay.show(null)
    sess.onSessionStart = { baked ->
        cursorChannel.setCursorBaked(baked)
        Log.i(TAG, "cursor_start baked=${if (baked) 1 else 0}")
        runOnUiThread { cursorOverlay.show(null) }
    }
    sess.onCursor = { cursor ->
        cursorTransformVersion = cursor.transformVersion
        val presented = lastPresentedPtsUs
        if (cursorChannel.onCursor(cursor, presented)) {
            cursorChannel.takeShapeRequest().takeIf { it != 0L }?.let { sess.requestCursorShape(it) }
            runOnUiThread { cursorOverlay.show(cursorChannel.placement()) }
        } else {
            cursorChannel.takeShapeRequest().takeIf { it != 0L }?.let { sess.requestCursorShape(it) }
        }
        scheduleCursorWaitTimeout()
        logCursorRate()
    }
    sess.onCursorShape = { shape ->
        cursorChannel.onShape(shape)
        runOnUiThread { cursorOverlay.show(cursorChannel.placement()) }
    }
    // 运行期回退（schema_rev 27，COL-228）：被控端把指针切回烘焙（或明确说"它没烘"）。
    // 一条日志 + 一次落地就够了 —— 画不画的最终判据仍在 CursorChannel 里（§3.7 双指针）。
    sess.onCursorFallback = { baked, reason, lastSeq ->
        cursorChannel.setCursorBaked(baked, lastSeq)
        Log.i(TAG, "cursor_fallback reason=$reason baked=${if (baked) 1 else 0} last_seq=$lastSeq " +
            "enabled=${if (cursorChannel.enabled) 1 else 0}")
        runOnUiThread { cursorOverlay.show(cursorChannel.placement()) }
        // 恢复：回退把被控端的通道置成未激活，重新声明一次支持就能再激活（不许锁死）。
        // 1 秒延迟避开"断流 → 立刻重试 → 再断流"。
        if (!baked) viewportHandler.postDelayed({ if (connected) session?.requestCursorChannel() }, 1000L)
    }
    // 远端音频：读线程只投递，解码与播放都在 AudioPlayer 自己的线程。
    sess.onAudioPacket = { packet ->
        audioPlayer.push(AudioPlayer.Packet(packet.seq, packet.aac, packet.durationMs))
    }
    // 摄像头那一路（stream_id=1）：一块画布、一个解码器、一个分发口。
    //
    // 判据只有「有没有绑着解码器」（NYCD-263）：画布只有一个，它的显隐由
    // [applyCameraCanvas] 跟着开关状态推，所以这里不需要（也不许）再看任何可见性。
    // 2026-12-14 之前这一条判的是画面页那块浮动小窗是否可见 —— 用另一个页面上的一个
    // View 决定「帧到不到控制页的画布上」。
    sess.onCameraFrame = { frame ->
        cameraShownFrames = sess.cameraFrames
        recorderHost.offerCamera(frame)
        cameraPlayback.submit(frame)
    }
    sess.onFrame = { frame ->
        // 桌面流自己的参数集与录像（用户 2026-12-15：「远程画面里面的截图/录像必须是对远程桌面」）。
        desktopSets.observeAnnexB(frame.annexB)
        recorderHost.offerScreen(frame)
        // 解码器可能正在重建（surface 刚回来）：这一帧直接丢，等新解码器起来后由下一个
        // IDR 接上，而不是把帧塞进一个已经不存在的解码器。
        videoPath.onFrame(frame)
        // 帧率与码率都从这一条事件流算（同一个时钟）：两条时钟混用会让读数在
        // 转屏/回后台之后跳一段。窗口 1 秒，用户看的是「现在流畅吗」。
        hadSession = true
        reconnectPolicy.reset()
        infoRate.sample(SystemClock.elapsedRealtime(), frame.annexB.size)
        val n = sess.frameCount
        if (n == 1 || n % 10 == 0) {
            runOnUiThread {
                videoStats.visibility = View.VISIBLE
                // 分类显示：现场判断"没画面"时，是丢关键帧还是串帧/流号越界，
                // 一眼可分（用户念一句就够，不用翻 logcat）。
                videoStats.text = "收帧 $n · drop 超时=${sess.droppedTimeout} " +
                    "错片=${sess.droppedMismatch} 流=${sess.droppedStream} 溢出=${sess.droppedOverflow}"
            }
        }
    }
}

/**
 * 起画面：首帧兜底、光标通道声明、可视区上报与解码器都在这里。
 *
 * 只有「远程桌面」这一条入口会调它 —— 连上就调，等于「连上自动进画面」。
 */
internal fun MainActivity.startVideoDecoder() {
    val sess = session ?: return
    firstFrameRendered = false
    // 新会话 = 新解码器 + 新的首帧等待：上一场留下的那个绑在上一块 Surface 上，
    // 留着它只会让「有没有解码器」这一格骗人。首帧兜底由 [VideoReceivePath] 按
    // **每一个解码器**重新武装（第二次连接等不到 IDR 就是黑屏，2026-12-05 第三次现场）。
    videoPath.release()
    // 声明支持光标通道（shape_id = 0 = 协商信号）：被控端收到后才停止把指针烘进视频，
    // 并回一条 session.start{cursor_baked=false}。不发这一条，被控端保持烘焙（老行为）。
    sess.requestCursorChannel()
    Log.i(TAG, "video_start cursor_channel=1")
    // 新会话：新的被控端还不知道我们在看哪一块，去重登记必须从零开始
    // （否则第一次上报会被判成"与上一份相同"而永远不发）。
    viewportReportGate.reset()
    // 首帧之后立刻上报一次：被控端据此按可视区定第一帧的编码分辨率（它此前只知道
    // --max-width 的静态上限，也就是改前"整屏降分辨率再放大"的那条路）。
    requestViewportReport()
    // 起步就要一颗 IDR（NYCD-157）：宿主自己的 GOP 最长 2s，2026-12-05 现场那颗关键帧
    // 比解码器起来晚 1.1 秒才发出——而这 1.1 秒只是"在等下一个 GOP"。要一颗比等 GOP 快。
    // 限频在 SessionClient 的 KeyframeResync 里：这一次算"第一次"，同一秒内解码闸门与
    // 首帧兜底再来要都属于合并，不会变成 IDR 风暴。
    sess.onDecoderWaitingForIdr()
    // Surface 的创建回调已在 buildSessionPane 里注册（转屏/回后台都可能重建它），
    // 这里只负责「现在就有一个可用 surface」的那条常见路径。
    val holder = videoSurface.holder
    if (holder.surface != null && holder.surface.isValid) {
        launchDecoder(holder.surface)
    }
}

/**
 * 把解码器接到 [surface] 上。
 *
 * 先关旧的再开新的：Surface 被系统重建时旧解码器绑的是已销毁的 Surface，
 * 不换掉的话画面会停在最后一帧（用户看到的是「转屏后画面冻结」，且不会自愈）。
 * 同一帧里重复调用是安全的：runOnUiThread 里先 close 再赋新值。
 */
internal fun MainActivity.launchDecoder(surface: android.view.Surface) {
    runOnUiThread {
        if (!connected) return@runOnUiThread
        // key 直接用 surface 对象本身：同一块 surface 稳定，系统重建后一定不同，
        // 且没有哈希碰撞风险。[VideoReceivePath] 只在「没有解码器」或「换了 surface」时
        // 真的造一个，并且负责让新解码器自己把画面顶起来。
        if (videoPath.onSurfaceReady(surface, SystemClock.elapsedRealtime())) {
            Log.i(TAG, "video decoder created for new surface")
        }
    }
}

/**
 * 造一个接到 [surface] 上的解码器（只在 [VideoReceivePath] 需要时被调）。
 *
 * 首帧回调只做两件事：让接收路径知道「这块解码器出过画面了」（首帧兜底随之停），
 * 再把 UI 上的 PARTIAL 撤掉。解码器自己的错误/尺寸/几何回调照旧。
 */
internal fun MainActivity.newVideoDecoder(
    surface: android.view.Surface,
    sets: ParameterSetCache.Sets?,
): VideoDecoder {
    // 新解码器 = 上一次的错误不再代表当前状态，先清掉再显示「已启动」。
    decoderErrorText = null
    return VideoDecoder(
        surface = surface,
        onFirstFrame = {
            runOnUiThread {
                firstFrameRendered = true
                val waited = videoPath.waitingSinceMs()
                videoPath.onFirstFrame()
                Log.i(
                    TAG,
                    "first_frame=ok waited_ms=" +
                        if (waited < 0) "-" else (SystemClock.elapsedRealtime() - waited).toString(),
                )
                videoPlaceholder.visibility = View.GONE
                // 首帧上屏只说明**桌面画面**起来了。这一拍（videoDiagTick）还负责
                // 摄像头/声音两路的实测帧率与「开着却没有数据」的兜底 —— 2026-12-09
                // 之前这里把它一起 remove 了，于是每一场会话在首帧之后就不再有任何
                // 媒体读数：声音永远是 0/s、摄像头永远不报「没有画面」，解码器失败
                // 也没有人显示。症状就是用户报的「点了没声音、没画面，也没有任何提示」。
                sessionMeta.text = (sessionMeta.text.toString() + " · 画面已上屏")
            }
        },
        onError = { msg ->
            runOnUiThread {
                // 原文写进占位：用户念一句就能说清解码器为什么没起来，
                // 比让他翻 logcat 快一个数量级。
                decoderErrorText = msg
                updateVideoPlaceholder()
                showError("画面解码失败：$msg")
            }
        },
        // 真实尺寸由解码器从输出格式里取（含 crop），这里只负责喂给几何状态。
        onVideoSizeChanged = { size -> runOnUiThread { onRemoteVideoSize(size) } },
        // 闸门等 IDR 时主动向被控端要一个（限频在 SessionClient 的 KeyframeResync 里）：
        // 干等下一个 GOP 是 3 秒白卡，要一个通常几百毫秒就回来。
        onWaitingForIdr = { session?.onDecoderWaitingForIdr() },
        // 几何与帧同拍落地：解码线程在上屏前同步等主线程（见 onFrameAboutToPresent）。
        onBeforePresent = { onFrameAboutToPresent() },
        // 光标的时间对齐（schema_rev 26，§3.5）：这一帧上屏之后才轮到 pts <= 它的光标。
        onPresented = { ptsUs ->
            lastPresentedPtsUs = ptsUs
            if (cursorChannel.onFramePresented(ptsUs)) {
                runOnUiThread { cursorOverlay.show(cursorChannel.placement()) }
            }
            // 首帧前到达的 cursor 到这一刻才起算 waitSinceMs（presented 从 -1 变有效）：
            // 这里不补排期的话，静止鼠标要等宿主 1Hz 心跳才触发 50ms 兜底（NYCD-510 M3）。
            scheduleCursorWaitTimeout()
        },
        // 参数集在 configure 前交给解码器：新解码器不许依赖对端重发 CSD（COL-264）。
    ).withParameterSets(sets).also { it.start() }
}

/**
 * 远端画面尺寸变化：换分辨率、换被控端、被控端按可视区裁剪都走这里。
 *
 * 这里喂的是**解码器解出来的帧像素**，它是画面形状的唯一事实（见 [RemoteViewport.setFrameSize]）：
 * 桌面多大、裁了哪一块都可以从线上字段来，唯独"这一帧长什么样"不行。改前只在整帧时
 * 才更新宽高比，裁剪帧的形状只能靠 ack 声明 —— 2026-12-05 真机上 ack 把桌面报成
 * 主控端的渲染区尺寸，16:9 的帧被拉开（NYCD-149）。
 *
 * 保留缩放倍数（用户的缩放意图仍然有效），然后重排画面与输入面。
 */
internal fun MainActivity.onRemoteVideoSize(size: VideoSize) {
    if (remoteVideoSize == size) return
    remoteVideoSize = size
    viewport.setFrameSize(size.width, size.height)
    pinSurfaceBuffer()
    refreshGeometry()
    // 帧尺寸变了 = 决定这一份上报的**输入**变了，闸门必须重新认一次（NYCD-315 人审：
    // 窄帧判据会暂时保留旧桌面，若桌面是真的换了（转屏 / 换分辨率），上报值可能逐字段
    // 不变、于是永远不上报，ack 也就永远不来 —— 桌面被冻在旧宽高比，只有用户碰一下才自愈）。
    // 补这一次上报的代价是零：rect/device 与上一份相同时被控端回 Static、不重配编码器，
    // 只是把新的 source_* 带回来，窄帧判据随之解除。降档帧（同一桌面、更小的输出）
    // 走这条也是无害的：上报值不变 → Static，不会把编码宽度再拉回去。
    viewportReportGate.reset()
    requestViewportReport()
}

internal fun MainActivity.pinSurfaceBuffer() {
    val holder = videoSurface.holder
    if (holder.surface == null || !holder.surface.isValid) {
        // surface 还没建好：surfaceChanged 会再来一次（SurfaceHolder 的约定）。
        return
    }
    val size = remoteVideoSize
    if (size == null) {
        surfaceBuffer = null
        holder.setSizeFromLayout()
        return
    }
    val buffer = VideoGeometry.surfaceBufferSize(
        size.width, size.height, stage.width, stage.height,
    )
    surfaceBuffer = buffer
    holder.setFixedSize(buffer.first, buffer.second)
}

/**
 * 按当前几何重排视频 Surface：可见区域 = letterbox 后的内容矩形（黑边留在 stage 底色上）。
 *
 * 为什么不能继续用 MATCH_PARENT：那等于把画面拉伸填满控件，比例不对时人物会变形，
 * 而且一旦按内容矩形归一化落点，画面与落点又会各算一套。
 *
 * SurfaceView 的 buffer 会被 SurfaceFlinger **直接拉伸到这一层的大小**（它不认 buffer
 * 自己的宽高比），所以这里给出的矩形就是画面最终的形状 —— 宽高比算错一次，画面就变形一次。
 * 形状的口径只有 `RemoteViewport.fit`（最终由帧像素定，见 `VideoGeometry`）。唯一的
 * MATCH_PARENT 分支是 stage 还没有尺寸（`fit.isEmpty`）：那一刻什么都没显示，谈不上变形。
 *
 * 这里只改**图层矩形**；buffer 的几何由 [pinSurfaceBuffer] 钉在帧像素上 —— 两者分开
 * 之后，缩放/平移动的是"画多大"，不是"解码器往多大的缓冲里写"（2026-12-05 花屏的机制）。
 */
@Suppress("CyclomaticComplexMethod", "ComplexCondition") // 几何落地要同时判尺寸/边距/缩放/裁剪与 ack 暂存，拆开会让「同一帧生效」的判据散掉。
internal fun MainActivity.applyVideoGeometry() {
    // 验收 A/B 的旁路：关掉「手势期间本地变换」= L1 存在之前的行为。只由
    // DebugGestureProbe 的调试广播设置，release 构建里没有任何代码能打开它。
    if (gestureActive && DebugGestureProbe.localTransformOff) return
    val boxWidth = stage.width
    val boxHeight = stage.height
    if (boxWidth <= 0 || boxHeight <= 0) return
    val fit = viewport.fit(boxWidth.toDouble(), boxHeight.toDouble())
    // 光标层与视频面用**同一个** fit：两边各算一次就迟早对不上（而"指针偏一点"这种事
    // 只能靠肉眼发现）。桌面物理宽度取 ack/帧反推的 remoteWidth（宿主降分辨率时帧宽变小，
    // 但位图仍是桌面物理像素口径）；还没有 remoteWidth 时退回帧像素宽 ÷ 覆盖比例。
    val framePx = remoteVideoSize
    val desktopPx = viewport.remoteWidth?.takeIf { it > 0 }?.toDouble()
        ?: if (framePx != null && viewport.source.width > 0.0) {
            framePx.width / viewport.source.width
        } else {
            0.0
        }
    if (isCursorOverlayInitialized()) {
        cursorChannel.onGeometry(fit, selectedDisplayId, cursorTransformVersion, desktopPx)
        cursorOverlay.show(cursorChannel.placement())
    }
    val current = videoSurface.layoutParams as? FrameLayout.LayoutParams ?: return
    if (fit.isEmpty) {
        if (current.width != ViewGroup.LayoutParams.MATCH_PARENT) {
            videoSurface.layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT
            )
        }
        return
    }
    val computed = RenderRect(
        left = fit.offsetX,
        top = fit.offsetY,
        width = fit.contentWidth,
        height = fit.contentHeight,
        letterboxed = false,
    )
    val applied = RenderRect(
        left = computed.left.roundToInt().toDouble(),
        top = computed.top.roundToInt().toDouble(),
        width = computed.width.roundToInt().toDouble(),
        height = computed.height.roundToInt().toDouble(),
        letterboxed = false,
    )
    // 运行期自查（NYCD-152）：三次修法都在改"哪个字段算形状"，却没有人检查**真正设到
    // SurfaceView 上的**矩形与这一帧的像素是不是同一件事 —— 于是"读数自洽、画面不全"
    // 连活三轮。这里三个数一起比：算出来的、交出去的、帧的像素。不成立就落一行
    // `video_geom_mismatch`，并按帧锁形之后的矩形上屏（不是静默接受错的）。
    val frame = remoteVideoSize
    val audit = VideoGeometry.audit(
        computed = computed,
        applied = applied,
        frameWidth = frame?.width,
        frameHeight = frame?.height,
        viewportWidth = boxWidth.toDouble(),
        // 自查的视口是 fit 实际用的盒子（键盘避让时可能是未缩矮的完整高度 / 退回后的可见高度）。
        viewportHeight = viewport.fitBoxHeight(boxHeight.toDouble()),
        scale = viewport.scale,
        usedDesktopAspect = viewport.aspectRatio,
        ackDesktopAspect = viewport.declaredAspect,
        source = viewport.source,
    )
    lastGeomAudit = if (audit.ok) "ok" else audit.reason
    var rect = computed
    if (!audit.ok) {
        logGeomMismatch(audit)
        if (audit.reason == "aspect" || audit.reason == "override") {
            rect = VideoGeometry.frameLocked(computed, frame?.width, frame?.height)
        }
    } else {
        logGeomCropMismatch(audit)
    }
    val width = rect.width.roundToInt()
    val height = rect.height.roundToInt()
    val left = rect.left.roundToInt()
    val top = rect.top.roundToInt()
    // 缩放后内容可能大于控件：负 margin + 父容器裁剪，等于把放大的画面「探出」可视区。
    if (current.width == width && current.height == height &&
        current.leftMargin == left && current.topMargin == top
    ) {
        return
    }
    if (gestureActive) ++gestureLocalUpdates
    videoSurface.layoutParams = FrameLayout.LayoutParams(width, height).apply {
        leftMargin = left
        topMargin = top
    }
}

/**
 * 自查不通过：矩形的形状/位置/尺寸与事实对不上。
 *
 * 调试与验收只认这一行 —— 它同时带上计算值、上交值、帧像素与视口，四个数一起才判得清
 * 是"算错了"还是"被谁覆盖了"（第三次复报的教训：分开看每一段都自洽）。
 */
internal fun MainActivity.logGeomMismatch(audit: VideoGeometry.GeomAudit) {
    val text = "video_geom_mismatch reason=${audit.reason} ${audit.detail} ${audit.cageDetail}"
    if (text == lastGeomMismatch) return
    lastGeomMismatch = text
    Log.w(TAG, text)
}

/**
 * 帧的像素形状与 ack 描述的那块桌面不一致（不是矩形的错，是上游两条消息对不上）。
 *
 * 现场（2026-12-05 第三次）：`画面 796×1080` 而 `裁剪 … 906×1080`，两者宽高比差 13.8% ——
 * 这行日志把"到底哪个数在撒谎"直接摆在宿主与解码器责任人面前。矩形已经按帧锁形
 * 上屏（见的 [logGeomMismatch] 之外的 [VideoGeometry.frameRect]），所以这里只记不改。
 */
internal fun MainActivity.logGeomCropMismatch(audit: VideoGeometry.GeomAudit) {
    if (!audit.cropMismatch) return
    val text = "video_geom_mismatch reason=frame_vs_crop ${audit.cageDetail} " +
        "frame=${remoteVideoSize?.width}x${remoteVideoSize?.height} " +
        "ack=${lastAckDesktop?.first}x${lastAckDesktop?.second} see=${lastAckText}"
    if (text == lastGeomMismatch) return
    lastGeomMismatch = text
    Log.w(TAG, text)
}

/**
 * 请求一次可视区上报（手势结束 / 转屏 / 窗口尺寸变化）。
 *
 * 触发点是布局 pass 与手势结束，但**只有几何真的变了才算一次**：布局 pass 也会由
 * 「某个控件重写了一遍文本」引起 —— 收 ack 后重写面板读数正是这样，于是每一轮 ack
 * 都会换回一条上报，形成 3.3Hz 自激（2026-12-02 实测，NYCD-105）。判据因此是
 * [ViewportReportGate] 的"这份几何是新的吗"，不是"布局跑了没有"。
 *
 * 真正发由 [scheduleViewportReport] 按防抖排期：拖动途中每帧发一次等于每帧换一次
 * 编码分辨率，每次一颗 IDR，画面只会更抖。
 */
internal fun MainActivity.requestViewportReport() {
    if (session == null) return
    val report = currentViewportReport() ?: return
    if (!viewportReportGate.accept(report)) {
        // 几何没变（轻点一下也会走到这里）：没有要等的东西，别把这一条取证窗口留着。
        resetSmoothnessWindow()
        return
    }
    scheduleViewportReport()
}

/**
 * 当前该报的那一份：**永远是整块桌面**。
 *
 * 2026-12-19（NYCD-312）删掉了「带宽不足且静止就降级成裁剪」的自动切换。现场证据
 * （`.217` 16:02:21–16:02:27，用户 6 分钟没碰屏幕）是这样的闭环：
 *
 *   被控端自适应把目标码率从 2300 升回 3200 → 主控端判「带宽够了」切回整帧、报
 *   `device=1920×1080` → 被控端把编码宽度升到 1920 → 上一档裁剪的残余帧（1020×1080）
 *   晚到，主控端把它当桌面，报 `device=1020×1080` → 被控端把宽度压到 1020 → 再升回
 *   1920（宿主日志 0.4 秒内三次重配编码器）。
 *
 * 两条根都在「主控端的判据是被控端的输出」上：目标码率是被控端自适应控制器的**输出**，
 * 而它又受主控端的 `device_px` 影响。裁剪省下的带宽被控端的分辨率阶梯本来就在省，
 * 主控端再叠一层只会自己喂自己。所以这条路径整个删掉，不做成开关。
 */
internal fun MainActivity.currentViewportReport(): ViewportReport? {
    if (session == null) return null
    return viewport.report(stage.width.toDouble(), stage.height.toDouble())
}

/**
 * 排一次上报。**不延迟**：所有触发点（手势结束 / 转屏 / 窗口尺寸 / 双击缩放 / 会话建立）
 * 都是离散事件，没有任何一条路径按帧调用它 —— 旧实现的尾沿防抖 300ms 于是变成纯延迟。
 * 同一帧内的重复触发由 [viewportReportRunnable] 去重（一个 runnable 在排队就不再排）。
 */
internal fun MainActivity.scheduleViewportReport() {
    if (viewportReportRunnable != null) return
    val runnable = Runnable {
        viewportReportRunnable = null
        emitViewport()
    }
    viewportReportRunnable = runnable
    viewportHandler.post(runnable)
}

/**
 * 真正发一条 session.viewport。
 *
 * 两个尺寸分开算，因为它们是两件事：
 *   * `left/top/width/height` 是**桌面归一**矩形（被控端据此裁剪）；
 *   * `device_px_*` 是这块可视区在本机设备上有多少像素（被控端据此决定输出多大，
 *     也是"1:1 直出"的判据）。4K 桌面的 1/4 宽是 960 桌面像素，1080p 桌面的 1/4 宽
 *     是 480 —— 只报比例，被控端就不知道该发多少像素。
 */
internal fun MainActivity.emitViewport() {
    val s = session ?: return
    // 发的时候重算一次：上报必须是**当前**几何（排期到执行之间可能又变过）。
    val report = currentViewportReport() ?: return
    // 主线程只负责「读几何 + 入队」；写 socket 的是 SessionClient 的写线程。
    // 发送失败（通道已坏）在这里接住并按断线收场，不让一条 IOException 崩在 UI 线程上。
    if (!sendControl("可视区上报") {
            s.sendViewport(
                left = report.left,
                top = report.top,
                width = report.width,
                height = report.height,
                devicePxWidth = report.devicePxWidth,
                devicePxHeight = report.devicePxHeight,
                scale = report.scale,
            )
        }
    ) {
        // 没发出去就不算报过：撤销去重登记，否则下一次同样的几何会被当成"没变"而永远不发。
        viewportReportGate.reset()
        return
    }
    if (gestureReleaseMs >= 0 && gestureReportMs < 0) {
        gestureReportMs = SystemClock.uptimeMillis()
    }
    // 归一量按 0..1 打（与 2026-12-02 真机那份证据同一口径），wire 值本身是 0..10000。
    val norm = InputMapper.NORM_MAX.toDouble()
    Log.i(
        TAG,
        "viewport_out rect=${fmt4(report.left / norm)},${fmt4(report.top / norm)}" +
            " ${fmt4(report.width / norm)}x${fmt4(report.height / norm)}" +
            " device=${report.devicePxWidth}x${report.devicePxHeight}" +
            " scale=${fmt2(report.scale)}",
    )
}

/**
 * 收到 viewport_ack：**暂存**「下一帧覆盖桌面的哪一块」，等那一帧真的要上屏时再落地。
 *
 * 为什么不能在这里直接改 [RemoteViewport.source]：ack 与它描述的那一帧是两条消息，
 * 帧在后（要等它到达 + 解码）。中间这段窗口里，界面上还是**旧帧**，若先把 source 换成
 * 新矩形，旧帧就会被塞进新矩形里画 —— 放大 2x 时表现为「画面缩成半屏又跳回来」，
 * 也就是用户说的「卡一下再跳」。落地时机见 [onFrameAboutToPresent]。
 *
 * ack 只说明两件事：这一帧覆盖桌面的哪一块、桌面本身多大。**帧的像素尺寸不进几何** ——
 * 它只决定这一帧有多清晰，而画面摆多大由"这一帧覆盖桌面哪一块 × 用户的缩放倍数"决定。
 * 把它喂进 contain/1:1 会在裁剪回来那一刻改写用户的意图（2026-12-02 真机「放大 2x →
 * 双指平移 → 画面缩回 0.5x」，NYCD-102）。
 *
 * 帧的真实尺寸只来自解码器（[onRemoteVideoSize]）：被控端对 out_* 的任何说法都不能替代
 * 实际解开的那一帧，否则没有缩放后端的宿主会把整帧说成裁剪帧（NYCD-105）。
 *
 * 缩放倍数与平移一个字节都不动：它们表达的是用户意图，ack 只回答「帧覆盖哪一块」。
 */
internal fun MainActivity.onViewportAck(ack: ViewportAck) {
    runOnUiThread {
        lastAckText = ack.describe()
        lastAckDesktop = ack.sourceWidth to ack.sourceHeight
        if (gestureReleaseMs >= 0 && gestureAckMs < 0) {
            gestureAckMs = SystemClock.uptimeMillis()
        }
        // 只采纳两件事：这一帧覆盖桌面的哪一块、桌面本身多大。缩放倍数与平移是用户的
        // 意图，ack 不许碰 —— 以前这里会按 outWidth 把倍数拉到 1:1，而 outWidth 是
        // 被控端按（报小了的）设备像素降采样后的帧宽，于是每收一次 ack 画面就缩一档。
        // 整帧时 ack.source 是 FULL，落点自然回到整块桌面（退化路径也是这个语义）。
        // 但先**暂存**：见方法注释，几何必须和它描述的那一帧同拍落地。
        viewport.offerFrame(ack.source, ack.sourceWidth, ack.sourceHeight)
        if (viewport.hasOfferedFrame) {
            // 帧先到时的兜底：最多等 FRAME_OFFER_DEADLINE_MS 就按 ack 落地（见常量说明）。
            viewportHandler.postDelayed({ commitPendingFrameOnUi() }, FRAME_OFFER_DEADLINE_MS)
        }
        // `remoteVideoSize` 只由解码器报的**真实帧尺寸**写（[onRemoteVideoSize]）。
        // 这里以前会拿 ack 的 out_* 覆盖它，而 out_* 是被控端的一面之词：没有缩放后端时
        // 它报的是一个根本没发生的裁剪尺寸（NYCD-105）。画面几何的唯一事实只有解码出来
        // 的那一帧；ack 的 out_* 只配进日志（[lastAckText] 已经带了）。
        planner.reset()
        // 只刷读数，不动画面：几何要等与之配对的那一帧上屏（见 onFrameAboutToPresent）。
        refreshGeometry(relayout = false)
        Log.i(TAG, "viewport_ack crop=${ack.cropped} ${ack.describe()} scale=${fmt2(viewport.scale)}")
    }
}

/**
 * 解码线程在**每一帧上屏之前**调这里：把暂存的几何落地，再让这一帧上屏。
 *
 * 为什么必须同步（阻塞等主线程）：几何是 View 的布局，只有主线程能改；而顺序反过来
 * （先上屏后改布局）就会有一帧按旧矩形摆放新内容。这一跳只在几何真的变了时发生
 * （一次手势 0~2 次），阻塞上限 [FRAME_SYNC_TIMEOUT_MS]，超时就先上屏、下一帧再补 ——
 * 宁可差一帧，也不能把解码线程卡死。
 */
internal fun MainActivity.onFrameAboutToPresent() {
    if (viewport.hasOfferedFrame) {
        val latch = java.util.concurrent.CountDownLatch(1)
        viewportHandler.post {
            try {
                commitPendingFrameOnUi()
            } finally {
                latch.countDown()
            }
        }
        try {
            latch.await(FRAME_SYNC_TIMEOUT_MS, java.util.concurrent.TimeUnit.MILLISECONDS)
        } catch (_: InterruptedException) {
            Thread.currentThread().interrupt()
        }
        return
    }
    // 几何没变（ack 的 Static 分支，或这一帧在 ack 之前就解完了）：只记「首帧到了」。
    if (gestureReleaseMs >= 0 && gestureAckMs >= 0 && gestureFirstFrameMs < 0) {
        gestureFirstFrameMs = SystemClock.uptimeMillis()
        runOnUiThread { logSmoothness() }
    }
}

/**
 * 把暂存的几何落地（UI 线程）。**幂等**：帧钩子与截止兜底都会调，谁先到谁生效。
 */
internal fun MainActivity.commitPendingFrameOnUi() {
    if (!viewport.commitOfferedFrame()) return
    refreshGeometry()
    if (gestureReleaseMs >= 0 && gestureFirstFrameMs < 0) {
        gestureFirstFrameMs = SystemClock.uptimeMillis()
        logSmoothness()
    }
}

/**
 * 一条手势的流畅性取证：`smooth_out role=... release→report/ack/frame local_frames=...`。
 *
 * 三个时间都以**松手那一刻**为 0 点，单位 ms；`local_frames` 是手势期间本地画面真的
 * 重排了几次（L1 在不在跟手的直接证据）。一行一条手势，不刷屏。
 */
internal fun MainActivity.logSmoothness() {
    val release = gestureReleaseMs
    if (release < 0) return
    val report = if (gestureReportMs >= 0) gestureReportMs - release else -1L
    val ack = if (gestureAckMs >= 0) gestureAckMs - release else -1L
    val frame = if (gestureFirstFrameMs >= 0) gestureFirstFrameMs - release else -1L
    val span = if (gestureStartMs > 0 && release > gestureStartMs) release - gestureStartMs else 0L
    val fps = if (span > 0) gestureUiFrames * 1000.0 / span else 0.0
    Log.i(
        TAG,
        "smooth_out role=$gestureRole release_to_report_ms=$report release_to_ack_ms=$ack" +
            " release_to_frame_ms=$frame local_frames=$gestureLocalUpdates" +
            " gesture_ms=$span ui_frames=$gestureUiFrames ui_fps=${String.format(Locale.US, "%.1f", fps)}" +
            " scale=${fmt2(viewport.scale)}",
    )
    gestureReleaseMs = -1L
    gestureReportMs = -1L
    gestureAckMs = -1L
    gestureFirstFrameMs = -1L
    gestureRole = "none"
    gestureLocalUpdates = 0
}

internal fun MainActivity.fmt4(value: Double): String = String.format(Locale.US, "%.4f", value)

internal fun MainActivity.fmt2(value: Double): String = String.format(Locale.US, "%.2f", value)

/** 一键回 1x 并居中（胶囊的点击目标）。 */
internal fun MainActivity.resetZoomToFit() {
    noteLocalTransform("reset")
    viewport.reset()
    planner.reset()
    refreshGeometry()
    finishGesture()
    requestViewportReport()
    Log.i("NYCDESK", "gesture_out=zoom_reset")
}

/**
 * 指尖 (x, y)（输入面像素）处的边缘推力：不在带子里、非鼠标模式、或还没放大到可平移时为零推力。
 *
 * 单指拖动与逐帧驱动共用这一份口径，否则「手指动了」和「手指按住」两条路会算出不同的推力。
 */
internal fun MainActivity.edgePushAt(x: Float, y: Float): EdgeAutoPan.Push {
    if (!viewport.isPannable) {
        return EdgeAutoPan.Push()
    }
    // 按**可见区**（内容 ∩ 控件）算，而不是整个控件：1x 时上下是黑边，
    // 手指在黑边里推不该让画面动；放大后内容顶到屏幕边上，那边就是可见区的边。
    // 键盘弹出时可见区到键盘上沿为止（fit 已含键盘避让的上移量）。
    val fit = viewport.fit(stage.width.toDouble(), stage.height.toDouble())
    val visibleHeight = (viewport.keyboardVisibleHeight ?: stage.height.toDouble()).toFloat()
    return EdgeAutoPan.pushIn(
        x, y,
        EdgeAutoPan.visibleBox(
            stage.width.toFloat(), visibleHeight,
            fit.offsetX.toFloat(), fit.offsetY.toFloat(),
            fit.contentWidth.toFloat(), fit.contentHeight.toFloat(),
        ),
    )
}

/** 绝对语义下把远端光标重新落到指尖（几何变化后调用）。 */
internal fun MainActivity.followCursorToFinger() {
    if (inputMode != PointerMotionPlanner.Mode.Absolute) return
    val pad = inputPad ?: return
    val fit = viewport.fit(pad.width.toDouble(), pad.height.toDouble())
    val point = planner.absolutePosition(fit, lastTrackX, lastTrackY) ?: return
    lastPoint = point
    sendAbsolute(point)
}

internal fun MainActivity.scheduleEdgePan() {
    if (edgePanScheduled) return
    edgePanScheduled = true
    stage.postOnAnimation(edgePanRunnable)
}

/// `pan=(x,y)` 读数：诊断日志里凡是要证明「画面到底挪没挪」都靠它。
internal fun MainActivity.fmtPan(): String = String.format(
    Locale.US, "%.0f,%.0f", viewport.panOffsetX, viewport.panOffsetY,
)

/**
 * 边缘跟随的逐帧证据（诊断开时才打）。
 *
 * 一行里放齐裁决所需的全部数字：推力（方向与深度）、指尖位置、可见区、两轴余量、
 * 本帧位移与「几何到底动了没有」、以及此刻远端光标的归一化落点。
 * 少任何一项，都会出现「推不动」说不清是没余量、方向反了、还是循环停了的情况。
 */
internal fun MainActivity.logEdgePan(dx: Float, dy: Float, moved: Boolean) {
    val w = stage.width.toDouble()
    val h = stage.height.toDouble()
    val (slackX, slackY) = viewport.panSlack(w, h)
    val fit = viewport.fit(w, h)
    val box = EdgeAutoPan.visibleBox(
        w.toFloat(), (viewport.keyboardVisibleHeight ?: h).toFloat(),
        fit.offsetX.toFloat(), fit.offsetY.toFloat(),
        fit.contentWidth.toFloat(), fit.contentHeight.toFloat(),
    )
    val cursor = lastPoint
    Log.i(
        "NYCDESK",
        String.format(
            Locale.US,
            "edge_pan push=%.2f,%.2f finger=%.0f,%.0f box=%.0f,%.0f %.0fx%.0f " +
                "pan=%s slack=%.0f,%.0f step=%.1f,%.1f moved=%b cur=%d,%d scale=%.2f",
            edgePanPush.x, edgePanPush.y, lastTrackX, lastTrackY,
            box.left, box.top, box.width, box.height,
            fmtPan(), slackX, slackY, dx, dy, moved,
            cursor.x, cursor.y, viewport.scale,
        ),
    )
}

internal fun MainActivity.scheduleOverscrollSettle() {
    if (overscrollScheduled) return
    overscrollScheduled = true
    stage.postOnAnimation(overscrollRunnable)
}

/** 当前屏幕方向（只区分两极：锁定与重排都只需要这个）。 */
internal fun MainActivity.currentDirection(): ScreenDirection =
    if (resources.configuration.orientation == Configuration.ORIENTATION_LANDSCAPE) {
        ScreenDirection.LANDSCAPE
    } else {
        ScreenDirection.PORTRAIT
    }

internal fun MainActivity.rotateOrientation() = applyOrientation(orientationState.rotate())

internal fun MainActivity.toggleOrientationLock() = applyOrientation(orientationState.toggleLock())

/**
 * 方向的两行读数（抽屉里「旋转方向」与「锁定方向」）。
 *
 * 为什么要在这里刷：`onConfigurationChanged` 只在**真的转了**的时候来；用户点了而系统
 * 因故没转（例如已经在这一极），读数也必须立刻反映他按到了什么。
 */
internal fun MainActivity.refreshOrientationLabels() {
    refreshSettings()
    setDockRowValue(SessionDock.ROW_ROTATE, orientationState.rotateLabel)
    setDockRowContentDescription(
        SessionDock.ROW_ROTATE,
        "旋转屏幕方向（自动 → 横屏 → 竖屏 循环，当前 " +
            orientationState.choice.label + "）",
    )
    setDockRowValue(SessionDock.ROW_LOCK, orientationState.lockLabel(currentDirection()))
    setDockRowContentDescription(
        SessionDock.ROW_LOCK,
        if (orientationState.locked) {
            "当前方向已锁定，点一下解锁（回到 " + orientationState.choice.label + "）"
        } else {
            "锁定当前屏幕方向"
        },
    )
}

/**
 * 落定方向偏好：按钮文案 + 把期望方向交给系统。刻意不落盘（COL-247）。
 *
 * 为什么文案要在这里刷：`onConfigurationChanged` 只在**真的转了**的时候来；
 * 用户按了按钮而系统因故没转（例如已经在这一极），按钮也必须立刻反映他按到了什么。
 */
internal fun MainActivity.applyOrientation(state: OrientationState) {
    orientationState = state
    // 用户自己按出来的规则永远压过启动那一下的竖屏扳正（见 [snapLaunchToPortrait]）。
    launchSnapPending = false
    refreshOrientationLabels()
    requestedOrientation = activityInfoOrientation(state.requested(currentDirection()))
    Log.i(
        "NYCDESK",
        "orientation choice=" + state.choice + " locked=" + state.locked +
            " requested=" + requestedOrientation,
    )
}

/** 冷启动那一刻把上一次留下的横屏扳回竖屏；只扳一次，落地后由 [releaseLaunchSnap] 交回系统。 */
internal fun MainActivity.snapLaunchToPortrait() {
    val requested = OrientationState.launchRequest(currentDirection())
    if (requested == RequestedOrientation.UNSPECIFIED) return
    launchSnapPending = true
    requestedOrientation = activityInfoOrientation(requested)
    Log.i("NYCDESK", "launch_snap=portrait requested=" + requestedOrientation)
}

/**
 * 撤销启动那一下的竖屏请求，把方向规则交回 [orientationState]（冷启动是「自动」）。
 *
 * 为什么不一直接在 onCreate 里请求 PORTRAIT 了事：那就是「一刀锁死」，会话中把手机横过来
 * 再也不会转 —— 横屏看远程桌面是用户明确要的体验（COL-247）。所以只保住「启动进主界面这一下」。
 */
internal fun MainActivity.releaseLaunchSnap(newConfig: Configuration) {
    if (!launchSnapPending) return
    if (newConfig.orientation != Configuration.ORIENTATION_PORTRAIT) return
    launchSnapPending = false
    requestedOrientation =
        activityInfoOrientation(orientationState.requested(ScreenDirection.PORTRAIT))
    Log.i("NYCDESK", "launch_snap_released requested=" + requestedOrientation)
}

/** 期望方向 → `ActivityInfo` 常量。放这一层是因为 [OrientationState] 是零 `android.*` 的纯状态机。 */
internal fun MainActivity.activityInfoOrientation(requested: RequestedOrientation): Int = when (requested) {
    RequestedOrientation.UNSPECIFIED -> ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED
    RequestedOrientation.LANDSCAPE -> ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE
    RequestedOrientation.PORTRAIT -> ActivityInfo.SCREEN_ORIENTATION_PORTRAIT
}

/** 手势诊断叠加层开关：状态只在输入面上（它是唯一知道判定结果的地方）。 */
/** 持久化的滚轮灵敏度；丢失/损坏时回到默认（配置坏了不该让 App 起不来）。 */
internal fun MainActivity.loadWheelSensitivity(): Float = getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
    .getFloat(KEY_WHEEL_SENSITIVITY, WheelFeel.DEFAULT_WHEEL_SENSITIVITY)

internal fun MainActivity.setWheelSensitivity(value: Float, persist: Boolean = true) {
    wheelSensitivity = value.coerceIn(
        WheelFeel.MIN_WHEEL_SENSITIVITY,
        WheelFeel.MAX_WHEEL_SENSITIVITY,
    )
    wheelBar?.wheelSensitivity = wheelSensitivity
    if (isSensitivityLabelInitialized()) {
        sensitivityLabel.text = String.format(Locale.US, "灵敏度 %.2f×", wheelSensitivity)
    }
    if (isSensitivityBarInitialized()) {
        val progress = ((wheelSensitivity - WheelFeel.MIN_WHEEL_SENSITIVITY) *
            SENSITIVITY_STEPS_PER_UNIT).toInt()
        if (sensitivityBar.progress != progress) sensitivityBar.progress = progress
    }
    refreshSettings()
    if (persist) {
        getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE).edit()
            .putFloat(KEY_WHEEL_SENSITIVITY, wheelSensitivity)
            .apply()
        Log.i("NYCDESK", "wheel_sensitivity=${String.format(Locale.US, "%.2f", wheelSensitivity)}")
    }
}

/** 「更多」面板展开/收起；展开后要重摆工具条（它变高了，贴底时会跑出屏幕）。 */

/** 「100%」：1 远端像素对 1 设备像素（不是 1.0x 的 contain 比例）。 */
internal fun MainActivity.zoomToActualSize() {
    val target = viewport.scaleForActualSize(stage.width.toDouble(), stage.height.toDouble())
    if (target == null) {
        Log.i("NYCDESK", "zoom_actual=skipped reason=unknown_remote_size")
        return
    }
    applyAbsoluteScale(target, "actual")
}

/** 「＋ / −」：以画面中心为锚按档放大缩小。 */
internal fun MainActivity.zoomStep(factor: Double) {
    applyAbsoluteScale(viewport.scale * factor, "step")
}

/**
 * 把倍数设成绝对值：换算成 applyPinch 需要的相对倍数，锚点取画面中心。
 *
 * 为什么不直接改 [RemoteViewport.scale]：那个字段是 private set，而且改倍数必须同时
 * 处理锚点与平移夹取——绕过去就会出现「按 ＋ 画面往左上跑」。
 */
internal fun MainActivity.applyAbsoluteScale(target: Double, reason: String) {
    val w = stage.width.toDouble()
    val h = stage.height.toDouble()
    if (w <= 0.0 || h <= 0.0 || viewport.scale <= 0.0) return
    val factor = target / viewport.scale
    if (factor == 1.0) {
        Log.i("NYCDESK", "zoom_$reason=unchanged scale=${String.format(Locale.US, "%.2f", viewport.scale)}")
        return
    }
    viewport.applyPinch(w, h, w / 2.0, h / 2.0, factor)
    planner.reset()
    refreshGeometry()
    requestViewportReport()
    Log.i(
        "NYCDESK",
        "gesture_out=zoom_set reason=$reason scale=${String.format(Locale.US, "%.2f", viewport.scale)}",
    )
}

/**
 * 重排画面 + 刷新几何读数（帧尺寸与缩放倍数）。
 *
 * [relayout] = false：只刷读数、不动画面。ack 到达时用它 —— 那一刻与之配对的帧
 * 还没上屏，把几何先摆上去就是「卡一下再跳」（见 [onViewportAck]）。
 */
internal fun MainActivity.refreshGeometry(relayout: Boolean = true) {
    if (relayout) applyVideoGeometry()
    inputPad?.invalidate()
    val size = remoteVideoSize?.let { "${it.width}×${it.height}" } ?: "未知（按 16:9 摆放）"
    val render = renderSummary()
    // 面板直接给出「被控端实际裁了哪一块、输出多大、为什么」：用户据此分得清
    // "裁剪生效了（Native）"与"被带宽降了（Bandwidth）"，否则两者都只表现为"有点糊"。
    // 末尾那段是**这一帧画成什么样**（渲染矩形 + 等比与否）：用户口述一句「绘 908×551 等比」
    // 就够定位「是不是被拉变形」，不必再猜是画面、落点还是面板的问题（NYCD-149）。
    // 倍率两位小数：一位小数会把连续变化的 1.51/1.53/1.55 全写成 1.5x/1.5x/1.6x ——
    // 「缩放像固定档位」这个抱怨有一半来自读数本身（2026-12-05 第三次现场）。
    geometryLabel.text = String.format(
        Locale.US, "画面 %s · 缩放 %.2fx%s · %s%s", size, viewport.scale,
        if (viewport.isPanned) " · 已偏移" else "", lastAckText,
        if (render.isEmpty()) "" else " · $render",
    )
    // 倍率读数落在底栏「画面」槽上：.2f 才看得见 1.00x 与 1.40x 的差别（.1f 会把 1.004
    // 显示成 1.0x，而那种「看不见的放大」正是 2026-11-28 双指拖不动事件的放大器）。
    updateDockStates()
    // 双指拖动固定走本端平移（1x 时 applyPan 返回 false）；滚轮灵敏度由滚轮条自己持有，
    // setWheelSensitivity 时同步，这里只更新相对位移增益。
    updatePointerGain()
    // 几何是输入路由的判据之一（双指只做本端平移，1x 时 applyPan 返回 false 无效果）。真机上
    // 面板上看不到这行字时，logcat 里必须有据可查，否则「为什么不发滚轮包」只能靠猜。
    // 四组数必须**同时**出现在一行里（2026-12-05 两条现场读数都卡在"算出来的矩形"
    // 与"实际设置的尺寸"分不开）：帧像素（形状事实）、视口（contain 的盒子）、
    // 算出来的绘制矩形、真正落到 SurfaceView 上的尺寸与缓冲尺寸。
    val fit = if (stage.width > 0 && stage.height > 0) {
        viewport.fit(stage.width.toDouble(), stage.height.toDouble())
    } else {
        null
    }
    val frame = remoteVideoSize?.let { "${it.width}x${it.height}" } ?: "-"
    val draw = fit?.let {
        "${it.contentWidth.roundToInt()}x${it.contentHeight.roundToInt()}" +
            "@${it.offsetX.roundToInt()},${it.offsetY.roundToInt()}"
    } ?: "-"
    val lp = videoSurface.layoutParams as? FrameLayout.LayoutParams
    val surface = if (lp == null) {
        "${videoSurface.width}x${videoSurface.height}"
    } else {
        "${lp.width}x${lp.height}@${lp.leftMargin},${lp.topMargin}"
    }
    val buffer = surfaceBuffer?.let { "${it.first}x${it.second}" } ?: "跟随视图"
    val text = String.format(
        Locale.US,
        "%s|frame=%s|view=%dx%d|draw=%s|surface=%s|buf=%s|pan=%.0f,%.0f|rubber=%.0f,%.0f" +
            "|desktop=%.4f|audit=%s|lift=%.0f|kbvis=%.0f|kbfull=%.0f",
        geometryLabel.text, frame, stage.width, stage.height, draw, surface, buffer,
        viewport.panOffsetX, viewport.panOffsetY,
        viewport.overscrollDisplayX, viewport.overscrollDisplayY,
        viewport.aspectRatio, if (lastGeomAudit.isEmpty()) "-" else lastGeomAudit,
        viewport.keyboardLiftPx,
        viewport.keyboardVisibleHeight ?: 0.0,
        viewport.keyboardFullHeight ?: 0.0,
    )
    if (text != loggedGeometry) {
        loggedGeometry = text
        // 打的是 text 而不是 geometryLabel.text：pan/rubber 只在这一行里，
        // 少了它「画面到底挪没挪」在日志上就只剩一句「已偏移」。
        Log.i("NYCDESK", "geometry=$text gain=${planner.gain}")
    }
}

/** 读数里「这一帧画成什么样」那一段：把当前几何交给 [renderSummaryText] 拼。 */
internal fun MainActivity.renderSummary(): String {
    val boxWidth = stage.width.toDouble()
    val boxHeight = stage.height.toDouble()
    if (boxWidth <= 0.0 || boxHeight <= 0.0) return ""
    val fit = viewport.fit(boxWidth, boxHeight)
    val ack = lastAckDesktop
    return renderSummaryText(
        fit = fit,
        viewportWidth = boxWidth,
        viewportHeight = boxHeight,
        frameWidth = remoteVideoSize?.width,
        frameHeight = remoteVideoSize?.height,
        ackDesktopWidth = ack?.first,
        ackDesktopHeight = ack?.second,
        // 对照值取**帧**反推的桌面宽度，不取 `remoteWidth`：后者现在就是 ack 的声明，
        // 拿它跟 ack 比永远相等，这段诊断（现场 `ack桌面 908×932 ≠ 1216`）会变成哑的。
        derivedDesktopWidth = remoteVideoSize?.let {
            VideoGeometry.desktopWidth(it.width, viewport.source)
        },
        sourceIsFull = viewport.source.isFull,
    )
}

/** 当前会话的 SRP 状态（null 表示未握手/无需握手）。 */
internal fun MainActivity.sig0SrpState(): Boolean? = session?.srpAuthenticated

