package com.nycdesk.app.session

/**
 * 摄像头 / 麦克风两个开关的状态与文案（纯 Kotlin，零 `android.*` 依赖，JVM 单测钉死）。
 *
 * 用户 2026-12-05 的原话是「整体按钮缩小后，增加开关摄像头和声音的按钮」。两个开关的**行为**
 * 是同一条链：发请求 → 等被控端的 `camera_state` / `audio_state` → 按回执显示。所以它们共用
 * 一个状态机，只在文案与错误码上分开 —— 两份实现迟早出现「摄像头被拒会解释、麦克风被拒只是
 * 变灰」这种不对称。
 *
 * 三条不能退让的纪律：
 *
 *  1. **发了不等于开了。** 点一下只进 [MediaPhase.STARTING]；只有回执说 `Streaming` 才是开着。
 *     网络上一秒的延迟里，界面写着「已开」就是骗人。
 *  2. **被拒不是失败。** `Denied` 的下一步是去被控端开授权（`--allow-camera` / `--allow-audio`），
 *     重试一万次也不会变；`Error` 的下一步取决于错误码（没设备 / 被占用 / 内部错误）。
 *     合成一句「打开失败」会把用户推到一条永远走不通的路上。
 *  3. **迟到的回执不许复活已经停掉的流。** 停流之后收到的 `Streaming`（通道乱序、对端重复推送）
 *     一律忽略，否则用户点「关」之后画面又回来了。
 *
 * 发送端为什么是个接口（[MediaLink]）：这一层的判据要能被单测逐条驱动，而真实发送在
 * `SessionClient`（只在会话线程上碰通道）。接口也让「这一版还没有麦克风控制消息」这件事
 * 变成一个**明确返回值**，而不是让按钮静默不响。
 */

/** 一路媒体开关的状态。UNSUPPORTED = 这一版根本没有对应的协议消息（不是失败，是能力缺失）。 */
enum class MediaPhase { OFF, STARTING, ON, DENIED, ERROR, UNSUPPORTED }

enum class MediaKind { CAMERA, AUDIO }

/**
 * 摄像头 / 麦克风控制消息的发送端。返回 null = 已发出；返回字符串 = 发不出去的那一句原因。
 *
 * 为什么用「返回原因」而不是抛异常：调用点就在点击回调里，抛异常会把「还没连上」这种
 * 常规情况变成崩溃现场；而原因本身就是要显示给用户的那句话。
 */
interface MediaLink {
    fun startCamera(): String?

    fun stopCamera(cameraId: String): String?

    fun startAudio(): String?

    fun stopAudio(audioId: String): String?
}

/** 一路开关的状态机。迁移只有：OFF → STARTING → ON / DENIED / ERROR / UNSUPPORTED → OFF。 */
class MediaSwitch(val kind: MediaKind) {

    var phase: MediaPhase = MediaPhase.OFF
        private set

    /** 被控端回执里实际在用的那台设备（停流时要原样带回去）。 */
    var deviceId: String = ""
        private set

    var errorCode: String = ""
        private set

    var message: String = ""
        private set

    /** 实测帧率（摄像头）/ 每秒包数（麦克风）：由调用方按秒喂进来，用来证明「真的在来」。 */
    var rate: Int = 0
        private set

    /** 最近一次发送失败/超时的原因，或「开着但没有数据」的那一句（显示给用户）。 */
    var lastProblem: String = ""
        private set

    /**
     * 被控端**自己的**授权（`camera_list.allowed`）：null = 还没收到（旧被控端 / 本会话没推）。
     *
     * 为什么单独存一个：`Denied` 有两种成因 —— 它没给授权，或它给了授权但系统/机器策略
     * 把设备挡住了。协议里两者都是 CAMERA_DENIED，只有这条如实上报能分开它们；
     * 分不开时文案只能猜，而猜错的那一次（2026-12-21）让用户去开一个本来就开着的开关。
     */
    var hostAllowed: Boolean? = null
        private set

    /**
     * 被控端推来的授权表（`session.camera_list`）。只影响**拒绝文案的归因**，不改状态机。
     * null = 忘掉（新会话还没收到这条）。
     */
    fun onHostAuthorization(allowed: Boolean?) {
        hostAllowed = allowed
    }

    val isOn: Boolean get() = phase == MediaPhase.ON

    fun setRate(perSecond: Int) {
        rate = perSecond.coerceAtLeast(0)
    }

    /** 用户点了「开」：先落到 STARTING，再由发送结果决定是继续等还是当场失败。 */
    fun beginStart() {
        reset()
        phase = MediaPhase.STARTING
    }

    /** 用户点了「关」：立刻算关（停流是本地决定，不需要对端同意）。 */
    fun beginStop() {
        phase = MediaPhase.OFF
        errorCode = ""
        message = ""
        lastProblem = ""
    }

    /**
     * 发送本身失败（没有会话、通道已断、这一版没有对应消息）：不许停在 STARTING，否则按钮
     * 永远转圈。[unsupported] = 这是能力缺失而不是失败 —— 用户该看到「等版本」，不是「重试」。
     */
    fun onSendRefused(reason: String, unsupported: Boolean = false) {
        phase = if (unsupported) MediaPhase.UNSUPPORTED else MediaPhase.ERROR
        lastProblem = reason
        errorCode = ""
        message = reason
    }

    /**
     * 「已经开着，但这一路没有数据」。
     *
     * 为什么要在 `ON` 上再挂一句：`Streaming` 只说明**被控端答应了**，不说明帧/包真的到了
     * 主控端。用户 2026-12-09 报的「点了没画面、没声音」正是这一种 —— 状态是 ON，屏幕上
     * 却什么都没有，于是「已开」这句话本身就是骗人的。这里不改相位（流确实还开着，
     * 断流是另一件事），只把那句原因挂到 [hint] 上；原因消失时传空串清掉。
     */
    fun noteProblem(reason: String) {
        lastProblem = reason
    }

    /**
     * 收到 `camera_state` / `audio_state`。
     *
     * 返回 true = 这条回执改了这一路的状态（调用方据此刷新界面）。
     */
    fun onState(state: String, deviceId: String, errorCode: String, message: String): Boolean {
        val next = when (state) {
            STATE_STARTING -> MediaPhase.STARTING
            STATE_STREAMING -> MediaPhase.ON
            STATE_STOPPED -> MediaPhase.OFF
            STATE_DENIED -> MediaPhase.DENIED
            STATE_ERROR -> MediaPhase.ERROR
            else -> return false
        }
        // 已经停掉的流，迟到的 Streaming/Starting 一概不认（对端重复推送或通道乱序）。
        if (phase == MediaPhase.OFF && (next == MediaPhase.ON || next == MediaPhase.STARTING)) {
            return false
        }
        if (phase == next && next == MediaPhase.ON && deviceId == this.deviceId) return false
        phase = next
        if (deviceId.isNotEmpty()) this.deviceId = deviceId
        this.errorCode = if (next == MediaPhase.ON || next == MediaPhase.OFF) "" else errorCode
        this.message = message
        if (next == MediaPhase.ON || next == MediaPhase.OFF) lastProblem = ""
        return true
    }

    /** 图标下面的小字：三态各不相同，开着的时候带上实测帧率（证明真的在来）。 */
    fun label(): String {
        val noun = if (kind == MediaKind.CAMERA) "相机" else "声音"
        return when (phase) {
            MediaPhase.STARTING -> "$noun…"
            MediaPhase.ON -> if (rate > 0) "$noun $rate/s" else "$noun 已开"
            else -> noun
        }
    }

    /** 点的时候（或不可用时）给用户看的那一句：每一句都要能照着做。 */
    fun hint(): String {
        val noun = if (kind == MediaKind.CAMERA) "摄像头" else "麦克风"
        return when (phase) {
            MediaPhase.OFF -> "点一下打开被控端的$noun"
            MediaPhase.STARTING -> "正在打开被控端的$noun…"
            // 开着也可能没数据（对端答应了但帧/包没到）：那一句比「已开」有用得多。
            MediaPhase.ON -> if (lastProblem.isNotEmpty()) lastProblem else onHint()
            MediaPhase.DENIED -> deniedHint()
            MediaPhase.UNSUPPORTED -> unsupportedHint()
            MediaPhase.ERROR -> if (lastProblem.isNotEmpty()) {
                lastProblem
            } else {
                errorHint()
            }
        }
    }

    private fun onHint(): String {
        val noun = if (kind == MediaKind.CAMERA) "摄像头" else "麦克风"
        return if (kind == MediaKind.CAMERA) {
            // 读数位跟着画布走：摄像头画面在**控制页**「通道」卡的最后一行下面（NYCD-263），
            // 这里再说「右上角的小窗」就是指着已经删掉的那块面。
            val rate = if (rate > 0) " · " + rate + " 帧/秒" else ""
            "被控端" + noun + "正在推送（画面在控制页「通道」卡下面" + rate + "）"
        } else {
            "被控端" + noun + "正在播放"
        }
    }

    // 拒绝的下一步在**电脑端界面上**，不是命令行参数：用户手里只有手机，看不到宿主参数。
    // 路径必须是**真实存在的那一处**（设置 → 通用 → 媒体支持）：改前写的是「被控端 → 直连」，
    // 那个位置根本没有开关（被控端页只有一张只读的「媒体授权」卡），照着找的用户只会更迷路。
    // 第二句同样不能省：开关只在下一次「允许被控」时生效，正在跑的宿主仍按启动时的授权执行 ——
    // 少了它，用户改完开关立刻重试，看到的还是同一个拒绝。
    //
    // 归因（F3）：`Denied` 不等于「被控端没允许」。被控端已经允许（`camera_list.allowed=true`）
    // 却还是 Denied，只可能是它那一侧的系统挡住了 —— 2026-12-21 现场就是 Windows 机器级隐私
    // 策略（ConsentStore 的 webcam=Deny），而文案让用户去电脑端开一个本来就开着的开关。
    // 两种成因的下一步动作完全不同（改本产品开关 / 改那台电脑的系统设置），所以必须分开说。
    private fun deniedHint(): String = if (kind == MediaKind.CAMERA) {
        if (hostAllowed == true) {
            "被控端已允许摄像头，但它的系统拒绝了访问：在那台电脑上检查 Windows 隐私设置里的" +
                "「相机」权限（或机器策略），打开后重新点一次"
        } else {
            "被控端未允许摄像头：请在电脑端『设置 → 通用 → 媒体支持』打开「允许主控端查看本机摄像头」，" +
                "然后重新点一次「允许被控」（正在运行的被控端仍按启动时的授权执行）"
        }
    } else {
        "被控端未允许麦克风：请在电脑端『设置 → 通用 → 媒体支持』打开「允许主控端听本机麦克风」，" +
            "然后重新点一次「允许被控」（正在运行的被控端仍按启动时的授权执行）"
    }

    private fun unsupportedHint(): String = if (kind == MediaKind.CAMERA) {
        "被控端版本不支持摄像头（需要 schema_rev 21）"
    } else {
        "这一版主控端没有麦克风控制消息（等 NYCD-154 的 schema_rev 24 落地后可用）"
    }

    private fun errorHint(): String = when (errorCode) {
        "CAMERA_NO_DEVICE" -> "被控端没有可用摄像头（或设备已被拔掉）"
        "CAMERA_BUSY" -> "被控端的摄像头被别的程序占用，请关掉它再试"
        "CAMERA_DENIED" -> deniedHint()
        "AUDIO_NO_DEVICE" -> "被控端没有可用的麦克风（或设备已被拔掉）"
        "AUDIO_BUSY" -> "被控端的麦克风被别的程序独占，请关掉它再试"
        "AUDIO_DENIED" -> deniedHint()
        else -> if (message.isNotEmpty()) message else "打开" + kindLabel() + "失败（" + errorCode + "）"
    }

    private fun kindLabel() = if (kind == MediaKind.CAMERA) "摄像头" else "麦克风"

    /**
     * 新会话从零开始：上一场被拒/出错的那一路不能把 DENIED/ERROR 带进下一场
     * （COL-267：控制页第一次出现就已经是灰的，而用户这次什么都还没点）。
     */
    fun reset() {
        phase = MediaPhase.OFF
        deviceId = ""
        errorCode = ""
        message = ""
        lastProblem = ""
        rate = 0
        // 授权表**不**在这里清：它是这一场会话的事实，而 reset() 每次点开关都会走一遍
        // （beginStart 先 reset）。清在这里会让「被控端已允许」在点下去的一瞬间丢掉，
        // 拒绝文案又退回「它没允许」。会话级清理在 [MediaSwitches.reset]。
    }

    companion object {
        const val STATE_STARTING = "Starting"
        const val STATE_STREAMING = "Streaming"
        const val STATE_STOPPED = "Stopped"
        const val STATE_DENIED = "Denied"
        const val STATE_ERROR = "Error"
    }
}

/**
 * 两个开关的协调：点谁发谁、会话结束时把两条都停掉。
 *
 * 为什么「停」要两条都发：摄像头/麦克风是**被控端的设备**。会话断了而设备还开着，等于
 * 别人的机器上有一支摄像头一直亮着 —— 这不是「省一条消息」能换的。
 */
class MediaSwitches {

    val camera = MediaSwitch(MediaKind.CAMERA)
    val audio = MediaSwitch(MediaKind.AUDIO)

    /** 用户点了摄像头：返回 null = 消息已发出；否则是要显示给用户的那句话。 */
    fun toggleCamera(link: MediaLink?): String? = toggle(camera, link, camera = true)

    fun toggleAudio(link: MediaLink?): String? = toggle(audio, link, camera = false)

    private fun toggle(sw: MediaSwitch, link: MediaLink?, camera: Boolean): String? {
        if (link == null) return NOT_CONNECTED
        val stopping = sw.isOn || sw.phase == MediaPhase.STARTING
        val reason = if (stopping) {
            if (camera) link.stopCamera(sw.deviceId) else link.stopAudio(sw.deviceId)
        } else {
            sw.beginStart()
            if (camera) link.startCamera() else link.startAudio()
        }
        if (reason == null) {
            if (stopping) sw.beginStop()
            return null
        }
        sw.onSendRefused(reason, unsupported = reason == AUDIO_UNSUPPORTED)
        // 能力缺失时把**那个常量**原样交回：调用方（与单测）要能按同一个值判断「等版本」，
        // 而不是去比对一段文案。文案在 [MediaSwitch.hint] 里。
        return if (reason == AUDIO_UNSUPPORTED) AUDIO_UNSUPPORTED else sw.hint()
    }

    /** 被控端推来的摄像头授权表（`session.camera_list`）：只用来给拒绝文案归因。 */
    fun onCameraList(allowed: Boolean) {
        camera.onHostAuthorization(allowed)
    }

    /** 回执落到对应那一路；不是这两条流的消息返回 false。 */
    fun onState(
        kind: MediaKind,
        deviceId: String,
        state: String,
        errorCode: String,
        message: String,
    ): Boolean = when (kind) {
        MediaKind.CAMERA -> camera.onState(state, deviceId, errorCode, message)
        MediaKind.AUDIO -> audio.onState(state, deviceId, errorCode, message)
    }

    /**
     * 新会话的起点：两条都回到 OFF，不发任何消息。
     *
     * 与 [stopAll] 分开：那条会往**上一场**的被控端发 stop，这一条是在新会话里什么都没开过，
     * 发消息反而是在没人听的时候写通道。
     */
    fun reset() {
        camera.reset()
        audio.reset()
    }

    /**
     * 会话结束：忘掉被控端的摄像头授权。
     *
     * 为什么不在 [reset]（会话**开始**）里清：`camera_list` 与 `camera_state` 走同一条有序通道，
     * 而前者是会话建立时推的 —— 在开始那一刻清，可能把刚收到的真值抹掉（时序取决于
     * onSessionReady 与读循环谁先跑），F3 的归因就会在这一场里静默失效。会话结束是唯一
     * 没有歧义的时点：下一场要么重新收到 camera_list，要么（旧被控端）回到「未允许」的保守说法。
     */
    fun forgetHostAuthorization() {
        camera.onHostAuthorization(null)
    }

    /** 会话结束/断开：两条都停（能发就发，发不出去也不改本地状态）。 */
    fun stopAll(link: MediaLink?) {
        if (camera.isOn || camera.phase == MediaPhase.STARTING) {
            link?.stopCamera(camera.deviceId)
            camera.beginStop()
        }
        if (audio.isOn || audio.phase == MediaPhase.STARTING) {
            link?.stopAudio(audio.deviceId)
            audio.beginStop()
        }
    }

    companion object {
        /** 「还没连上」：不是失败，是当下的事实。 */
        const val NOT_CONNECTED = "尚未连接，无法开关摄像头或麦克风"

        /**
         * 这一版主控端没有麦克风控制消息（`session.audio_*` 属于 schema_rev 24，NYCD-154）。
         * 发送端用这个值告诉界面「是能力缺失，不是对端拒绝」。
         */
        const val AUDIO_UNSUPPORTED = "这一版主控端没有麦克风控制消息（等 NYCD-154 落地）"
    }
}
