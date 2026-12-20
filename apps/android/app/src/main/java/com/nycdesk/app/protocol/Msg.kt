package com.nycdesk.app.protocol

import com.nycdesk.app.input.InputMapper
import com.nycdesk.app.input.NormalizedPoint

/**
 * 协议消息口径（纯 Kotlin）。
 *
 * MsgID / 字段名 / 枚举 wire 值全部来自 protocol/schema/protocol.toml（schema_rev 3），
 * 与服务端 internal/protocol 下的生成代码、native protocol_gen.hpp 对齐。这里只放主控端
 * 实际用到的少量消息；严禁在这里发明新字段或改归一化口径。
 */
object Msg {
    // ---- MsgID（schema_rev 4，全局唯一；session 1..12 / signaling 101..112）----
    const val HELLO: Int = 1
    const val INPUT: Int = 6
    const val TEXT: Int = 12

    /**
     * session.video_feedback（id=25，schema_rev 18）。会话消息线上是**裸 JSON**（无 envelope），
     * 对端按「有 recv_bytes + interval_ms」判别，所以这里的键集合就是判据的一部分，
     * 少一个键对端就认不出来（它会当未知消息忽略，表现为"自适应一直不启用"）。
     */
    const val VIDEO_FEEDBACK: Int = 25
    const val SIGNALING_REGISTER: Int = 101
    const val SIGNALING_LOOKUP: Int = 102
    const val SIGNALING_CONNECT: Int = 103
    const val SIGNALING_RELAY: Int = 105
    const val SIGNALING_PING: Int = 106
    const val SIGNALING_ERROR: Int = 107
    const val SIGNALING_REGISTER_REPLY: Int = 108
    const val SIGNALING_LOOKUP_REPLY: Int = 109
    const val SIGNALING_CONNECT_REPLY: Int = 110
    const val SIGNALING_PING_REPLY: Int = 112
    const val SIGNALING_PUNCH_OFFER: Int = 113
    const val SIGNALING_PUNCH_REPLY: Int = 114

    // ---- InputKind wire 值（schema [enums].InputKind）----
    const val KIND_MOUSE_MOVE: String = "MouseMove"
    const val KIND_MOUSE_BUTTON: String = "MouseButton"
    const val KIND_MOUSE_WHEEL: String = "MouseWheel"
    const val KIND_KEY: String = "Key"
    const val KIND_RELEASE_ALL: String = "ReleaseAll"

    // ---- session.start 的枚举 wire 值（[enums].Role / [enums].ProfileId）----
    // 大小写照 schema 原样（`RoleName` / `ProfileIdName` 生成物就是 "Client" / "Office"）：
    // 写成小写会被被控端的 DecodeStart 判为枚举取值不符，整条 START 静默丢弃——
    // 表现是「切了屏但采集目标没换」，而且两条日志都正常。
    const val ROLE_CLIENT: String = "Client"
    const val PROFILE_OFFICE: String = "Office"

    // ---- MouseButton wire 值（schema [enums].MouseButton）----
    const val BUTTON_NONE: String = "None"
    const val BUTTON_LEFT: String = "Left"
    const val BUTTON_RIGHT: String = "Right"
    const val BUTTON_MIDDLE: String = "Middle"
    const val BUTTON_X1: String = "X1"
    const val BUTTON_X2: String = "X2"

    // ---- KeyframeReason wire 值（[enums].KeyframeReason）----
    // Android 主控端用其中两个，**宿主按它们决定要不要退避**（native 的 idr_gate.hpp）：
    //   * Recovery —— 本端解码器没有参考帧（新建/重置过，或一个 IDR 都还没到）。只有 IDR 能救。
    //   * Gap      —— 只丢了一帧、解码器还活着。这条该受雪崩退避约束。
    // 把两者混用会让其中一个语义失效：全都发 Recovery = 宿主的退避再也不会生效；
    // 全都发 Gap = 换过解码器之后等不到 IDR（COL-264 现场）。
    const val KEYFRAME_REASON_RECOVERY: String = "Recovery"
    const val KEYFRAME_REASON_GAP: String = "Gap"

    /** 包一层 `{id, body}`，与 app.Envelope 一致（NDJSON 一行一条）。 */
    fun envelope(id: Int, body: Map<String, Any?>): String =
        Json.stringify(Json.obj("id" to id, "body" to body))

    /**
     * 打洞端点交换（schema_rev 23 的 punch_offer 113）。
     *
     * 为什么两端都要发：服务器只撮合、不解包 —— 没有自己的 endpoint 报上去，对端就不知道
     * 往哪个公网地址打。"不支持"必须用 `supports=false` 表达而不是**不发**：不发等于让对端
     * 死等一个永远不会到的 offer（见 protocol.toml 的 113 段）。
     */
    fun punchOffer(sessionId: String, endpoint: PunchEndpoint): String =
        envelope(
            SIGNALING_PUNCH_OFFER,
            Json.obj("session_id" to sessionId, "endpoint" to endpoint.toJson()),
        )

    /** 信令 ping：回显 nonce 用于确认「对端真的按协议回了」。 */
    fun ping(nonce: Long, sentAtMs: Long): String =
        envelope(
            SIGNALING_PING,
            Json.obj("nonce" to nonce, "sent_at_ms" to sentAtMs),
        )

    /** 凭配对码查被控端（一次性，10 分钟过期）。 */
    fun lookup(code: String, requesterAddr: String = ""): String =
        envelope(
            SIGNALING_LOOKUP,
            Json.obj("code" to code, "requester_addr" to requesterAddr),
        )

    /**
     * 申请/声明身份：向信令服务注册**本机**设备。
     *
     * 为什么主控端也要 register：服务端的 TOFU 判定是「connect 带 pub_key ⟹ 这条连接上
     * 已注册的公钥必须逐字节相同」（`server/signaling/internal/registry/peer.go`），
     * 未注册的请求方带公钥一律 `AUTH_FAILED`。不先注册，pub_key 就只能继续缺席。
     *
     * @param pubKey []byte 字段在线上是 **base64**（Go 的 `[]byte` 编码），装的是 DER SPKI；
     *   为 null 时不写该键——但 `register.pub_key` 在 schema 里是 required，服务端会拒绝，
     *   所以身份不可用时**根本不调用本函数**，而不是发一个假的公钥。
     */
    fun register(deviceId: String, pubKey: ByteArray? = null): String =
        envelope(SIGNALING_REGISTER, registerBody(deviceId, pubKey))

    /** 建会话，同时声明请求方公钥（可空；同 [register] 的 base64 口径）。 */
    fun connect(sessionId: String, deviceId: String, pubKey: ByteArray? = null): String {
        val body = LinkedHashMap<String, Any?>()
        body["session_id"] = sessionId
        body["device_id"] = deviceId
        if (pubKey != null) body["pub_key"] = Base64.encode(pubKey)
        return envelope(SIGNALING_CONNECT, body)
    }

    /**
     * 申请中继授权（`signaling.relay`，id 105，方向 both）。
     *
     * 只发 session_id：addr / port / token / expires_at_ms 全部由服务器填，而且**没有独立
     * reply** —— 授权是推送语义，服务器按会话两端各签一张票后把填满的 105 推回同一条连接。
     * 所以调用方要在信令连接上等那条 105 回来（见 SignalingClient.requestRelay）。
     */
    fun relayRequest(sessionId: String): String =
        envelope(SIGNALING_RELAY, Json.obj("session_id" to sessionId))

    /** register 的线格式（public 以便单测直接断言键集合）。 */
    fun registerBody(deviceId: String, pubKey: ByteArray?): Map<String, Any?> {
        val body = LinkedHashMap<String, Any?>()
        body["device_id"] = deviceId
        if (pubKey != null) body["pub_key"] = Base64.encode(pubKey)
        return body
    }

    /**
     * 会话输入帧：`session.input` 走**裸 JSON**（无 {id,body} 信封），
     * 这与 native codec 的 EncodeInput/DecodeInput 逐字段对齐（见 protocol_codec_gen.hpp）。
     *
     * 第一版曾错误地用 envelope 包了一层 id/body——被控端 HandleJson 只看顶层 kind，
     * envelope 帧被丢弃，回环永远只有 release_all 兜底。本版修正为裸 JSON。
     *
     * 字段全集固定（与 EncodeInput 一致，缺字段会被对端 DecodeInput 拒收）：
     * kind / seq / x_norm / y_norm / x / y / dx / dy / button / down / wheel / hwheel /
     * scan_code / modifiers / display_id。物理像素 x/y 按 schema DEPRECATED，恒写 0。
     *
     * hwheel 是 schema_rev 11 新增的**横向滚轮**：与 wheel 同口径（正 = 内容右移 / 下移），
     * 一帧只表达一个轴。写 0 等于「没有横向滚动」，老宿主解码忽略未知键，行为不变。
     *
     * @param kind InputKind wire 名；@param seq 单调序号；坐标 xNorm/yNorm 0..10000 来自 InputMapper。
     */
    fun inputFrame(
        seq: Long,
        kind: String,
        xNorm: Int = 0,
        yNorm: Int = 0,
        dx: Int = 0,
        dy: Int = 0,
        button: String = BUTTON_NONE,
        down: Boolean = false,
        wheel: Int = 0,
        hwheel: Int = 0,
        scanCode: Int = 0,
        modifiers: Int = 0,
        displayId: Int = 0,
    ): String {
        val fields = linkedMapOf<String, Any?>(
            "kind" to kind,
            "seq" to seq,
        )
        fields.apply {
            this["x_norm"] = xNorm
            this["y_norm"] = yNorm
            this["x"] = 0
            this["y"] = 0
            this["dx"] = dx
            this["dy"] = dy
            this["button"] = button
            this["down"] = down
            this["wheel"] = wheel
            this["hwheel"] = hwheel
            this["scan_code"] = scanCode
            this["modifiers"] = modifiers
            this["display_id"] = displayId
        }
        return Json.stringify(fields)
    }

    /**
     * 绝对坐标 MouseMove（x_norm/y_norm 已归一化；button 语义为移动时不带按键，写 None）。
     *
     * [displayId] 是这块归一坐标**属于哪块屏**：0 = 主屏（也是「屏表为空」时唯一的合法值）。
     * 少了它，多屏主机上的点击会按主屏解释——用户选的是副屏，光标落在主屏。
     */
    fun mouseMove(seq: Long, point: NormalizedPoint, displayId: Int = 0): String =
        inputFrame(
            seq, KIND_MOUSE_MOVE, xNorm = point.x, yNorm = point.y, button = BUTTON_NONE,
            displayId = displayId,
        )

    /** 鼠标按键按下/抬起；坐标随附当前指针位置；button 取 BUTTON_LEFT/RIGHT/MIDDLE/X1/X2。 */
    fun mouseButton(
        seq: Long,
        point: NormalizedPoint,
        button: String,
        down: Boolean,
        displayId: Int = 0,
    ): String =
        inputFrame(
            seq, KIND_MOUSE_BUTTON, xNorm = point.x, yNorm = point.y,
            button = button, down = down, displayId = displayId,
        )

    /** 纵向滚轮：wheel 为 120 的整数倍（schema 口径），正 = 内容下移。 */
    fun mouseWheel(seq: Long, wheel: Int, point: NormalizedPoint? = null, displayId: Int = 0): String =
        inputFrame(
            seq, KIND_MOUSE_WHEEL,
            xNorm = point?.x ?: InputMapper.NORM_MIN,
            yNorm = point?.y ?: InputMapper.NORM_MIN,
            wheel = wheel, displayId = displayId,
        )

    /**
     * 横向滚轮（schema_rev 11）：hwheel 为 120 的整数倍，正 = 内容右移。
     *
     * 与 [mouseWheel] 分成两条而不是加个 axis 参数：协议里就是两个字段，
     * 而且宿主对「两轴同时非零」按非法帧拒收 —— 接口上分开就没人能写出那种帧。
     */
    fun mouseHWheel(seq: Long, hwheel: Int, point: NormalizedPoint? = null, displayId: Int = 0): String =
        inputFrame(
            seq, KIND_MOUSE_WHEEL,
            xNorm = point?.x ?: InputMapper.NORM_MIN,
            yNorm = point?.y ?: InputMapper.NORM_MIN,
            hwheel = hwheel, displayId = displayId,
        )

    /**
     * `session.start`：请求把被控端的采集目标换到 [displayId]。
     *
     * 为什么切屏必须同时发这条：只改 `session.input.display_id` 会把点击投到一块**画面里
     * 看不见**的屏上——用户看不到自己点到哪，比不切更糟。协议里 display_id 的承载就是这条
     * START（`session.start.display_id`），被控端据此重建采集。
     *
     * 走**裸 JSON**（无信封）：与 session.input 同一条会话通道，被控端按顶层字段判别消息类型
     * （session_id + role → START）。
     */
    fun start(sessionId: String, displayId: Int): String =
        Json.stringify(
            linkedMapOf<String, Any?>(
                "session_id" to sessionId,
                "role" to ROLE_CLIENT,
                "profile" to PROFILE_OFFICE,
                "display_id" to displayId,
            ),
        )

    /**
     * `session.keyframe_request`：请求宿主立刻发一个关键帧（裸 JSON，无信封）。
     *
     * 只在「新解码器刚起来、必须重同步」的时机用：Surface 重建后喂进去的第一帧必须是 IDR，
     * 而宿主 GOP 最长 2s（[com.nycdesk.app.media.KeyframeGate] 会把之前的 delta 全丢掉）。
     * 宿主不认识这条消息时按未知消息忽略，不会断会话。
     *
     * reason 取 [enums].KeyframeReason 的 wire 名：Start / Gap / Nack / UserRequest / Recovery。
     */
    fun keyframeRequest(
        reason: String = KEYFRAME_REASON_RECOVERY,
        frameId: Long = 0,
        streamId: Int = 0,
    ): String =
        Json.stringify(
            linkedMapOf<String, Any?>(
                "reason" to reason,
                "frame_id" to frameId,
                "stream_id" to streamId,
            ),
        )

    /**
     * 接收端每秒上报「本区间实收」（`session.video_feedback`，id=25，schema_rev 18）。
     *
     * 全部是区间增量而不是累计值：被控端只关心"这一段链路上过去了多少"，累计值在重连后
     * 无法区分"真的多收了"和"计数器被重建了"。
     *
     * `interval_ms` 必须是**真实时长**且不得为 0 —— schema 明文规定 0 是非法样本、被控端
     * 必须忽略；用固定 1000 会把"本端慢"算成"链路带宽低"，于是被控端降得比实际更低。
     */
    /**
     * 上报可视区（`session.viewport`，id=32，schema_rev 22）。
     *
     * 只发在**手势结束 / 窗口尺寸变化 / 转屏**之后：拖动途中每帧换一次分辨率会让编码器
     * 反复重配（每次一颗 IDR），画面只会更抖。
     *
     * 归一化用 Q16 整数（0..65535 = 0..1）：三端算出的裁剪矩形必须逐像素一致，浮点在
     * 边界上会差一格，而差一格的表现是"裁剪模式下点击偏一像素"。
     *
     * @param left/top/width/height 可视区的桌面归一矩形，刻度是 **0..10000**（与 x_norm 同），
     *   这里负责换成 wire 的 Q16 刻度。
     * @param devicePxWidth 可视区在**本机设备上**的像素宽：被控端据此决定输出分辨率，
     *   也是"1:1 直出"的判据（输出尺寸 == 它时本端零缩放）。
     * @param scale 本端缩放倍数，仅诊断用（被控端不用它做决定）。
     */
    fun viewport(
        seq: Long,
        left: Int,
        top: Int,
        width: Int,
        height: Int,
        devicePxWidth: Int,
        devicePxHeight: Int,
        scale: Double,
    ): String =
        Json.stringify(
            linkedMapOf<String, Any?>(
                "seq" to seq.coerceAtLeast(0L),
                "left" to q16(left),
                "top" to q16(top),
                "width" to q16(width),
                "height" to q16(height),
                "device_px_width" to devicePxWidth.coerceIn(0, 65535),
                "device_px_height" to devicePxHeight.coerceIn(0, 65535),
                "scale" to scale,
            ),
        )

    /**
     * 归一比例 → Q16（0..65535）。入参已经是 0..10000 的协议归一值，这里只换刻度。
     *
     * 为什么不在 Kotlin 侧用 Double 归一值相乘：两端各写一遍换算就会出现
     * "本端按 10000 刻度、被控端按 65535 刻度"的错位，差出来的正是几百像素的裁剪偏移。
     */
    private fun q16(normTenThousand: Int): Int {
        val bounded = normTenThousand.coerceIn(0, InputMapper.NORM_MAX)
        return (bounded * 65535 + InputMapper.NORM_MAX / 2) / InputMapper.NORM_MAX
    }

    fun videoFeedback(
        recvBytes: Long,
        intervalMs: Long,
        recvFrames: Long,
        lostFrames: Long,
        rttMs: Int = 0,
        streamId: Int = 0,
        idleMs: Long = 0,
        partialFrameDrops: Long = 0,
        lateDropped: Long = 0,
    ): String =
        Json.stringify(
            linkedMapOf<String, Any?>(
                "recv_bytes" to recvBytes.coerceAtLeast(0L),
                "interval_ms" to intervalMs.coerceAtLeast(1L),
                "recv_frames" to recvFrames.coerceAtLeast(0L),
                // lost_frames 的口径（schema_rev 20 修正）：只算"已经开始但没收完"
                // （组帧超时 + 分片错配）。空闲与在飞预算溢出都不是链路丢包。
                "lost_frames" to lostFrames.coerceAtLeast(0L),
                "rtt_ms" to rttMs.coerceAtLeast(0),
                "stream_id" to streamId.coerceIn(0, 255),
                "idle_ms" to idleMs.coerceAtLeast(0L),
                "partial_frame_drops" to partialFrameDrops.coerceAtLeast(0L),
                "late_dropped" to lateDropped.coerceAtLeast(0L),
            ),
        )

    // ---- 会话控制（schema_rev 12）：lock_screen / privacy_screen ----
    //
    // 这两条是**新增消息**，不是给既有消息加字段。老宿主收到它们会落进「认不出的消息」
    // 分支回一条 VERSION_UNSUPPORTED —— 界面据此显示「远端版本不支持」，而不是让用户
    // 对着一个没反应的按钮猜。
    //
    // 为什么带 action：会话消息线上没有 id（与 session.input 同一条通道、同一条裸 JSON），
    // 被控端只能按「有哪些键」判别。lock_screen 一个业务参数都没有，不带 action 时线上
    // 就是 `{}`，与任何未来的空参数消息无法区分。
    // 为什么带 seq：这是**有应答**的请求。没有序号时「ack 来晚了」与「点了没反应」在
    // 界面上长得一模一样，而这正是本功能最容易出的误判（用户会以为断线了）。
    const val CONTROL_LOCK_SCREEN: String = "LockScreen"
    const val CONTROL_PRIVACY_SCREEN: String = "PrivacyScreen"
    // schema_rev 13：被控端 → 主控端的单向推送。本端只解析、不构造（没有对应出站函数）。
    const val CONTROL_LOCK_STATE: String = "LockState"
    // schema_rev 32：锁屏画面共享的状态与失败原因。同样只有被控端 → 主控端一个方向
    // （起共享由被控端的锁屏事件触发，主控端从没发过请求）。
    const val CONTROL_LOCK_SHARE_STATE: String = "LockShareState"
    // schema_rev 14：远程解锁（口令随请求走会话通道；通道本身是 TLS 1.3 + pin）与
    // 「远程解锁服务」的启停（真值是 SCM，不是本地记忆值）。
    const val CONTROL_UNLOCK: String = "Unlock"
    const val CONTROL_UNLOCK_SERVICE_GET: String = "UnlockServiceGet"
    const val CONTROL_UNLOCK_SERVICE_SET: String = "UnlockServiceSet"
    const val CONTROL_UNLOCK_SERVICE_STATE: String = "UnlockServiceState"
    const val LOCK_STATE_LOCKED: String = "Locked"
    const val LOCK_STATE_UNLOCKED: String = "Unlocked"

    // schema_rev 21：被控端摄像头。start/stop 是本端要发的两条；state 只解析、不构造。
    const val CAMERA_START_DEFAULT_WIDTH: Int = 640
    const val CAMERA_START_DEFAULT_HEIGHT: Int = 480
    const val CAMERA_START_DEFAULT_FPS: Int = 15
    const val CAMERA_START_DEFAULT_KBPS: Int = 800

    /**
     * `session.camera_start`（id=33，schema_rev 21）：请被控端开始推某台摄像头的画面。
     *
     * 判别键是 **width + height 同现**（`protocol_dispatch.hpp:IsCameraStartJson`），所以这两
     * 个键**不许省**；反过来，session_id / role / profile / left / top 一个都不能有 ——
     * 带上它们这条就会被认成 `session.start` 或 `viewport`，宿主那边表现为「收到了却又不是
     * 任何消息」。空 [cameraId] = 任选第一台：生成器对空串会省略该键，这里照做（它是可选键，
     * 不参与判别；写个空串进去反而让「任选」变成「一台叫空串的设备」）。
     */
    fun cameraStart(
        cameraId: String = "",
        width: Int = CAMERA_START_DEFAULT_WIDTH,
        height: Int = CAMERA_START_DEFAULT_HEIGHT,
        fps: Int = CAMERA_START_DEFAULT_FPS,
        kbps: Int = CAMERA_START_DEFAULT_KBPS,
    ): String {
        val body = linkedMapOf<String, Any?>(
            "width" to width,
            "height" to height,
            "fps" to fps,
            "kbps" to kbps,
        )
        if (cameraId.isNotEmpty()) body["camera_id"] = cameraId
        return Json.stringify(body)
    }

    /**
     * `session.camera_stop`（id=34）：停止摄像头推流。
     *
     * [cameraId] 必填非空（它是这一条与 start 的分界：stop 有 camera_id 而没有 width/height）。
     * 原因字段叫 `detail` 而**不能**叫 `reason`：带 reason 的一条会被宿主当 BYE，会话直接被关掉
     * —— 用户点「关摄像头」，整条连接断了。
     */
    fun cameraStop(cameraId: String, detail: String = ""): String {
        val body = linkedMapOf<String, Any?>("camera_id" to cameraId)
        if (detail.isNotEmpty()) body["detail"] = detail
        return Json.stringify(body)
    }

    /** `session.lock_screen`（裸 JSON，无信封）。[seq] 由状态机分配，ack 原样回显。 */
    fun lockScreen(seq: Long): String =
        Json.stringify(
            linkedMapOf<String, Any?>(
                "action" to CONTROL_LOCK_SCREEN,
                "seq" to seq,
            ),
        )

    /**
     * `session.privacy_screen`（裸 JSON，无信封）：enabled=true 让被控端盖一层黑，
     * false 撤掉。被控端显示遮罩的同时会把它从**捕获**里排除，所以远端画面不受影响。
     */
    fun privacyScreen(seq: Long, enabled: Boolean): String =
        Json.stringify(
            linkedMapOf<String, Any?>(
                "action" to CONTROL_PRIVACY_SCREEN,
                "seq" to seq,
                "enabled" to enabled,
            ),
        )

    /**
     * `session.unlock`（id=20，schema_rev 14）：用远端口令解锁被控端会话。
     *
     * 口令只存在于这条 JSON 里：会话通道是 TLS 1.3 + pin 校验（明文通道在客户端侧被直接拒绝），
     * 所以不另叠一层自研加密。**不落盘、不进日志**：任何调用点都不许把 password 拼进异常
     * 消息或诊断串（这条约束在三端各有一处注释，见 protocol.toml 的同名字段）。
     */
    fun unlock(seq: Long, password: String): String =
        Json.stringify(
            linkedMapOf<String, Any?>(
                "action" to CONTROL_UNLOCK,
                "seq" to seq,
                "password" to password,
            ),
        )

    /** `session.unlock_service_get`（id=22）：查被控端服务的真状态（SCM 实查）。 */
    fun unlockServiceGet(seq: Long): String =
        Json.stringify(
            linkedMapOf<String, Any?>(
                "action" to CONTROL_UNLOCK_SERVICE_GET,
                "seq" to seq,
            ),
        )

    /** `session.unlock_service_set`（id=23）：启停被控端的远程解锁服务。 */
    fun unlockServiceSet(seq: Long, enabled: Boolean): String =
        Json.stringify(
            linkedMapOf<String, Any?>(
                "action" to CONTROL_UNLOCK_SERVICE_SET,
                "seq" to seq,
                "enabled" to enabled,
            ),
        )

    /**
     * 一次点击**按下**时要发的两帧，**顺序即语义**：先绝对 `MouseMove` 声明落点，再 `MouseButton`。
     * （抬起只发按键帧，不发定位帧 —— 见 `SessionClient.sendClick`；双击的第二下同理。）
     *
     * 为什么第一帧不是冗余：宿主从不读按钮帧里的坐标（见 `docs/contracts.md` §4.1.1 与
     * `native/common/src/input/input_pipeline.cpp:113-126`），它只把「上一条 MouseMove」
     * 落地再按键。少了这一帧，点击就落在远端光标的**旧位置**——人手一动鼠标，下一次点击
     * 就落在人手那一点，表现是「点了没落在我点的地方」（2026-11-28 真机报的那个现象）。
     *
     * 为什么在这里而不是调用点各拼一次：两个调用点（手势点击 / 面板锁存点击）各写一遍，
     * 迟早有一个漏掉；而这条顺序正是本功能唯一容易被「优化掉」的地方。
     */
    fun clickFrames(
        seq: Long,
        point: NormalizedPoint,
        button: String,
        down: Boolean,
        displayId: Int = 0,
    ): List<String> = listOf(
        mouseMove(seq, point, displayId),
        mouseButton(seq + 1, point, button, down, displayId),
    )

    /** 相对移动：dx/dy 为相对位移，绝对坐标字段写 0（InputMode.Relative 语义）。 */
    fun mouseRelative(seq: Long, dx: Int, dy: Int): String =
        inputFrame(seq, KIND_MOUSE_MOVE, dx = dx, dy = dy)

    /** 抬起/释放所有按键；x_norm/y_norm 仍按必填口径补齐 0。 */
    fun releaseAll(seq: Long): String = inputFrame(seq, KIND_RELEASE_ALL)

    /**
     * 按键按下/抬起（`session.input` kind=Key）。
     *
     * [scanCode] 是 PC/AT Set-1 扫描码，方向键等 E0 前缀键必须带 bit8（0x0100），
     * 漏掉会被注入成小键盘数字（见 ScanCodes）。
     */
    fun key(seq: Long, scanCode: Int, down: Boolean, modifiers: Int = 0): String =
        inputFrame(seq, KIND_KEY, scanCode = scanCode, down = down, modifiers = modifiers)

    /**
     * 文本注入（`session.text`，裸 JSON，与 `protocol_codec_gen.hpp` 的 EncodeText 对齐）。
     *
     * 为什么不复用 [inputFrame]：文本是**独立消息**（id=12），字段集完全不同，
     * 且 seq 与 session.input **各自独立编号**——共用一个序列会让文本把输入的 seq
     * 窗口推高，后续输入被判 stale 丢弃。
     *
     * @param replaceLen 从已注入文本末尾删除的 UTF-16 码元数（0=纯追加，输入法回改用）
     */
    fun text(seq: Long, text: String, replaceLen: Int = 0): String {
        val fields = linkedMapOf<String, Any?>(
            "text" to text,
            "seq" to seq,
        )
        // replace_len 是可选字段：只在非 0 时写，保持与「缺省=纯追加」一致的线上形态。
        if (replaceLen != 0) fields["replace_len"] = replaceLen
        return Json.stringify(fields)
    }

    /**
     * 兼容旧调用点：point 非空=MouseMove，为 null=ReleaseAll。
     * 新代码应直接用 mouseMove/mouseButton/mouseWheel/mouseRelative/releaseAll。
     */
    fun input(seq: Long, point: NormalizedPoint?): String =
        if (point == null) releaseAll(seq) else mouseMove(seq, point)
}

/** 解析入站信封（NDJSON 一行）。 */
data class Envelope(val id: Long, val body: Map<*, *>?) {
    companion object {
        fun parse(text: String): Envelope {
            val root = Json.parse(text) as? Map<*, *> ?: error("信封不是 JSON 对象")
            val id = root.long("id") ?: error("信封缺少 id")
            return Envelope(id, root.obj("body"))
        }
    }
}

/**
 * 被控端显示器（lookup_reply.device.displays[]）。
 *
 * id 是 host 分配的**真实** id（从 1 起），不是数组下标：主控端要把它原样写进
 * session.input.display_id 与 session.start.display_id，下标会在枚举顺序变化时漂移。
 * 0 在协议里是「主屏」别名，与 [isPrimary] 那项的 id 等价。
 */
data class RemoteDisplay(
    val id: Int,
    val x: Int,
    val y: Int,
    val width: Int,
    val height: Int,
    /** DPI 缩放倍率（1.0 = 96dpi）；0 视为未上报 → 按 1.0 显示。 */
    val scale: Double,
) {
    /** 主屏判定：虚拟桌面原点恒属主屏（Windows 口径；主屏 rcMonitor 从 (0,0) 起）。 */
    val isPrimary: Boolean get() = x == 0 && y == 0

    /** 紧凑标签：手机一行只放得下这么多（主屏 / 尺寸 / 非 100% 时才写缩放）。 */
    fun compactLabel(): String {
        val name = if (isPrimary) "主屏" else "屏$id"
        val ratio = if (scale > 0.0) (scale * 100.0).toInt() else 100
        val zoom = if (ratio != 100) " · $ratio%" else ""
        return "$name $width×$height$zoom"
    }
}

/** 被控端候选（lookup_reply.candidates[]）。 */
data class Candidate(
    val addr: String,
    val port: Int,
    val proto: String,
    val kind: String,
    val priority: Long,
)

/**
 * 本端/对端的打洞端点（`struct.PunchEndpoint`，schema_rev 23）。
 *
 * `observed` 是 STUN 报告的公网映射，`localPort` 是本机 UDP 监听端口：两个都试是刻意的 ——
 * 家宽里两台机器在同一个 NAT 后面时，只有本机那条路能通（互相的公网映射是同一个 IP 的不同端口）。
 * `ticket` 只由**主控端**生成，被控端回填（0 = 还没看到主控端的 offer）。
 */
data class PunchEndpoint(
    val observedAddr: String = "",
    val observedPort: Int = 0,
    /** 本机地址（schema_rev 25）。空串 = 对端是 rev 24 或没上报 → 只用 observed。 */
    val localAddr: String = "",
    val localPort: Int = 0,
    val supports: Boolean = false,
    val mapping: String = "Unknown",
    val ticket: Long = 0,
) {
    fun toJson(): Map<String, Any?> = mapOf(
        "observed_addr" to observedAddr,
        "observed_port" to observedPort,
        "local_addr" to localAddr,
        "local_port" to localPort,
        "supports" to supports,
        "mapping" to mapping,
        "ticket" to ticket,
    )

    companion object {
        fun fromJson(body: Map<*, *>?): PunchEndpoint? {
            if (body == null) return null
            return PunchEndpoint(
                observedAddr = body.str("observed_addr") ?: "",
                observedPort = (body.long("observed_port") ?: 0L).toInt(),
                localAddr = body.str("local_addr") ?: "",
                localPort = (body.long("local_port") ?: 0L).toInt(),
                supports = when (val flag = body["supports"]) {
                    is Boolean -> flag
                    is Number -> flag.toDouble() != 0.0
                    else -> false
                },
                mapping = body.str("mapping") ?: "Unknown",
                ticket = body.long("ticket") ?: 0L,
            )
        }
    }
}

/** 已解析的服务端应答。 */
sealed class Reply {
    data class Ping(
        val nonce: Long,
        val sentAtMs: Long,
        val serverAtMs: Long,
    ) : Reply()

    data class Lookup(
        val deviceId: String,
        val candidates: List<Candidate>,
        val expiresAtMs: Long,
        /** 屏表（schema_rev 6）。空 = 旧版被控端未上报 = 单屏，界面不得给出选择入口。 */
        val displays: List<RemoteDisplay> = emptyList(),
        /**
         * 被控端会话证书的 SPKI pin（schema_rev 15）。空 = 旧版被控端未上报。
         *
         * 这条是「让用户只输 6 位码」的全部关键：会话 pin 是**每台被控端各自的证书**，
         * 全局默认塞不进去，只能跟着配对码这条路过来。安全边界：这条回包走的是已 pin
         * **信令 CA** 的 TLS 通道，所以传输可信；但**信令服务器本身能替换它**——它能借此
         * 把客户端引到另一台机器上。这是「服务器可信」模型，不信任服务器就得走签名 manifest。
         */
        val sessionPin: String = "",
    ) : Reply()

    /**
     * 注册应答（schema_rev 19）：只有 device_id。
     *
     * 配对码不再由服务器下发 —— 它是被控端自己设的，服务器既不生成也不回传。
     * 留着这个字段就会让上层再次出现"码可能是服务器给的"这条歧义路径。
     */
    data class Register(val deviceId: String) : Reply()

    /** 建会话应答。 */
    data class Connect(val sessionId: String, val deviceId: String) : Reply()

    /**
     * 中继授权（`signaling.relay` 105 的推送形态，schema_rev 8 起方向为 both）。
     *
     * 与请求的区别只在"字段是否填满"：申请时只有 session_id，推送时服务器把
     * addr / port / token / expires_at_ms 全部填上。`token` 是一次性凭据，**不进日志、
     * 不进界面**；过期判定见 [com.nycdesk.app.net.RelayEndpoint.isExpired]。
     */
    data class Relay(
        val sessionId: String,
        val addr: String,
        val port: Int,
        val token: String,
        val expiresAtMs: Long,
    ) : Reply()

    /** 对端打洞端点（`punch_offer` 113，服务器把同一条消息转给会话另一端）。 */
    data class Punch(val sessionId: String, val endpoint: PunchEndpoint?) : Reply()

    /** `punch_reply` 114：回执，并顺带服务器手上现有的对端 endpoint（matched=false 时为空）。 */
    data class PunchReply(
        val sessionId: String,
        val matched: Boolean,
        val peer: PunchEndpoint?,
    ) : Reply()

    data class Error(
        val code: String,
        val message: String,
        val retryAfterMs: Long,
    ) : Reply()

    data class Unknown(val id: Long) : Reply()

    companion object {
        fun parse(text: String): Reply {
            val env = Envelope.parse(text)
            val body = env.body ?: return Unknown(env.id)
            return when (env.id) {
                Msg.SIGNALING_PING_REPLY.toLong() -> Ping(
                    nonce = body.long("nonce") ?: 0L,
                    sentAtMs = body.long("sent_at_ms") ?: 0L,
                    serverAtMs = body.long("server_at_ms") ?: 0L,
                )

                Msg.SIGNALING_LOOKUP_REPLY.toLong() -> {
                    val device = body.obj("device")
                    Lookup(
                        deviceId = device?.str("device_id") ?: "",
                        candidates = body.objList("candidates").map { c ->
                            Candidate(
                                addr = c.str("addr") ?: "",
                                port = (c.long("port") ?: 0L).toInt(),
                                proto = c.str("proto") ?: "",
                                kind = c.str("kind") ?: "",
                                priority = c.long("priority") ?: 0L,
                            )
                        },
                        expiresAtMs = body.long("expires_at_ms") ?: 0L,
                        // 屏表挂在 device 里（signaling.register 上报，lookup_reply 原样回传）。
                        displays = device?.objList("displays")?.map { d ->
                            RemoteDisplay(
                                id = (d.long("id") ?: 0L).toInt(),
                                x = (d.long("x") ?: 0L).toInt(),
                                y = (d.long("y") ?: 0L).toInt(),
                                width = (d.long("width") ?: 0L).toInt(),
                                height = (d.long("height") ?: 0L).toInt(),
                                // 缺省按 1.0：旧 host 不报 scale，不能因此显示成 0%。
                                scale = d.dbl("scale") ?: 1.0,
                            )
                        } ?: emptyList(),
                        // 会话通道身份（schema_rev 15）：宿主自报、服务器原样转发。
                        sessionPin = device?.str("session_pin") ?: "",
                    )
                }

                Msg.SIGNALING_REGISTER_REPLY.toLong() -> Register(
                    deviceId = body.str("device_id") ?: "",
                )

                Msg.SIGNALING_PUNCH_OFFER.toLong() -> Punch(
                    sessionId = body.str("session_id") ?: "",
                    endpoint = PunchEndpoint.fromJson(body.obj("endpoint")),
                )

                Msg.SIGNALING_PUNCH_REPLY.toLong() -> PunchReply(
                    sessionId = body.str("session_id") ?: "",
                    // `matched` 允许是 bool 或 0/1：三端各用各的 JSON 实现，按 bool 硬取会把
                    // "服务器说对端还没 offer" 读成"匹配了但 peer 为空"。
                    matched = when (val flag = body["matched"]) {
                        is Boolean -> flag
                        is Number -> flag.toDouble() != 0.0
                        else -> false
                    },
                    peer = PunchEndpoint.fromJson(body.obj("peer")),
                )

                Msg.SIGNALING_RELAY.toLong() -> Relay(
                    sessionId = body.str("session_id") ?: "",
                    addr = body.str("addr") ?: "",
                    port = (body.long("port") ?: 0L).toInt(),
                    token = body.str("token") ?: "",
                    expiresAtMs = body.long("expires_at_ms") ?: 0L,
                )

                Msg.SIGNALING_CONNECT_REPLY.toLong() -> Connect(
                    sessionId = body.str("session_id") ?: "",
                    deviceId = body.str("device_id") ?: "",
                )

                Msg.SIGNALING_ERROR.toLong() -> Error(
                    code = body.str("code") ?: "INTERNAL",
                    message = body.str("message") ?: "",
                    retryAfterMs = body.long("retry_after_ms") ?: 0L,
                )

                else -> Unknown(env.id)
            }
        }
    }
}
