package com.nycdesk.app.view

import com.nycdesk.app.net.SessionRoute
import com.nycdesk.app.net.SessionRouteKind

/**
 * 信息面板的文案拼装（纯逻辑，零 `android.*`）。
 *
 * 用户的原话是「我没有看到你需要的信息，控制面板里面没有」——所以这里的每一行都按
 * **他想知道什么**排，不按内部字段名排：
 *   1. 画面：分辨率 / 帧率 / 码率 / 已收完整帧数；
 *   2. 链路：传输方式（TLS 版本）/ 是否分流成功 / pin 是否校验通过；
 *   3. 丢弃：超时 / 错片 / 流 / 溢出 —— **全 0 也要显示**，因为「没丢」本身就是用户要的答案；
 *   4. 目标屏与被控端设备短指纹。
 *
 * 「未连接」与「连了但没数据」必须长得不一样：前者说「没连」，后者把 0 如实印出来，
 * 混在一起就会变成「看不出到底卡在哪」。
 */
data class SessionInfoState(
    val connected: Boolean,
    /** 目标屏分辨率；0 表示还没拿到屏表。 */
    val width: Int = 0,
    val height: Int = 0,
    /** 帧率×10：纯函数里不用浮点，免得单测为 0.1 的表示差抖动。 */
    val fpsTenths: Int = 0,
    val kbps: Int = 0,
    val frames: Int = 0,
    /** 协商到的 TLS 版本（"TLSv1.3" 或 "TLSv1.2"）；null = 明文或未连接。 */
    val tls: String? = null,
    /**
     * 这条连接走上的路由（分流 / 直连 / 中继 / 未设标识），由 `SessionRoute.classify` 判定。
     *
     * 为什么不是一个 `alpnHit: Boolean`：那条判据读的是**协商回来的** ALPN，而我们的 muxd
     * 不回选（只窥探 ClientHello 后原样转发），于是它恒为 false，用户在隧道里也会看到
     * 「未分流」。状态有四种，用一个布尔表达必然至少说错一种。
     */
    val route: SessionRouteKind = SessionRouteKind.NO_META,
    /**
     * 选路那一步的事实（「直连 192.168.110.228:7812 不通 → 中继」）；null = 没发生回落。
     *
     * 与 [route] 并排显示：只有「中继」两个字时，用户分不清是自己选错了、还是探测判错了
     * （NYCD-157 现场面板只写「中继」，而同一次连接里探测明明报过"可直连"）。
     */
    val pathNote: String? = null,
    /** 会话 pin 是否校验通过。 */
    val pinVerified: Boolean = false,
    val dropTimeout: Int = 0,
    val dropMismatch: Int = 0,
    val dropStream: Int = 0,
    val dropOverflow: Int = 0,
    /** 待取回包队列因超上限丢掉的最旧消息条数（F-13）。 */
    val dropPending: Int = 0,
    /** 目标屏的展示名（"主屏" / "屏 1"）；null = 屏表还没到。 */
    val displayLabel: String? = null,
    /** 被控端设备 id（完整）；面板只显示短指纹。 */
    val deviceId: String? = null,
    /**
     * 被控端的自适应目标（`session.stats` 的 target_*，schema_rev 18）。
     *
     * 默认全 0 = **未启用**。这个 0 不许说成"目标码率 0 kbps"：那是"对方打算发零字节"，
     * 与"没有自适应"是两件事，用户看到前者会以为链路彻底坏了。
     */
    val target: com.nycdesk.app.net.SessionTargets = com.nycdesk.app.net.SessionTargets(),
    /**
     * 被控端上报的 QoS 五类计数（schema_rev 20）。[com.nycdesk.app.net.SessionQos.reported]
     * 为 false = 老被控端没这些字段，面板写「未上报」，不写 0。
     */
    val qos: com.nycdesk.app.net.SessionQos = com.nycdesk.app.net.SessionQos(),
)

object SessionInfoText {

    /** 设备 id 的短指纹：前 6 位 + 后 4 位，够区分两台机器又不占一整行。 */
    fun shortDeviceId(deviceId: String?): String? {
        if (deviceId.isNullOrBlank()) return null
        if (deviceId.length <= 12) return deviceId
        return deviceId.substring(0, 6) + "…" + deviceId.substring(deviceId.length - 4)
    }

    /**
     * 拼成面板正文（逐行）。未连接时只回一行「未连接」：把一堆 0 印出来会让人以为
     * 「连上了但画面是 0」，那是另一种误判。
     */
    fun compose(state: SessionInfoState): String {
        if (!state.connected) {
            return "未连接\n连上之后这里会显示画面、链路与丢弃的真实数字。"
        }
        val lines = ArrayList<String>(8)

        val resolution = if (state.width > 0 && state.height > 0) {
            state.width.toString() + "×" + state.height
        } else {
            "未知"
        }
        val fps = state.fpsTenths / 10.0
        val fpsText = String.format(java.util.Locale.US, "%.1f", fps)
        lines.add("画面：" + resolution + " · " + fpsText + " fps · " + state.kbps + " kbps")
        lines.add("已收完整帧：" + state.frames)

        // 自适应三项（schema_rev 18）：目标码率 / 实测接收 / 目标分辨率。
        // 「目标」是被控端的状态、「实测」是本端数出来的，两者并排放才看得出降档有没有生效：
        // 目标从 8000 掉到 512 而实测仍贴着 8000，说明反馈没送到；反之实测跟着掉才是正常降档。
        val target = state.target
        if (target.active) {
            // 码率停在地板上时要明说「为什么不再降」：用户看到「1200 kbps」分不清是链路好了
            // 还是被挡住，而两者的处置完全不同（后者要降分辨率或换 --max-width）。
            val atFloor = target.floorKbps > 0 && target.kbps <= target.floorKbps
            val floorNote = if (atFloor) "（已到 " + target.floorKbps + " kbps 地板，不再降码率）" else ""
            lines.add("目标码率：" + target.kbps + " kbps · 目标 " + target.fps + " fps" + floorNote)
        } else {
            lines.add("目标码率：未启用（被控端未做自适应，按固定码率发）")
        }
        lines.add("实测接收：" + state.kbps + " kbps")
        if (target.width > 0 && target.height > 0) {
            lines.add("目标分辨率：" + target.width + "×" + target.height)
        } else {
            lines.add("目标分辨率：未缩放（按源分辨率 " + resolution + " 发）")
        }

        val tls = state.tls ?: "明文/未知"
        // 这一段只陈述本端确实知道的事实，措辞见 SessionRoute.label 的头注释：
        // 说「未分流」会让用户以为分流坏了，而真正的判据（对端回选 ALPN）在我们这套
        // 架构里根本不会发生。
        val route = SessionRoute.label(state.route)
        val pin = if (state.pinVerified) "pin 已校验" else "pin 未校验"
        // 回落事实跟在路由后面：读「中继」的人紧接着就能读到「为什么不是直连」。
        val note = state.pathNote?.let { " · " + it }.orEmpty()
        lines.add("链路：" + tls + " · " + route + note + " · " + pin)

        lines.add(
            "丢弃：超时 " + state.dropTimeout + " · 错片 " + state.dropMismatch +
                " · 流 " + state.dropStream + " · 溢出 " + state.dropOverflow +
                " · 回显队列 " + state.dropPending,
        )

        // QoS 五类（schema_rev 20，用户评审第 2 条）：把「我们没发」「编码跟不上」「链路丢了」
        // 「本端丢了」并排写开。合成一个 dropped 的时候，画面糊了根本判断不了是谁的问题。
        val qos = state.qos
        if (qos.reported) {
            lines.add(
                "被控端发送：采集 " + qos.captureFps + " fps · 编码 " + qos.encoderSubmitFps +
                    " fps · 编码耗时 p95 " + qos.encodeLatencyP95Ms + " ms · 队列 " +
                    qos.encoderQueueDepth + " 帧 · 发出 " + qos.encodedKbps + " kbps",
            )
            lines.add(
                "计数：累计发出 " + qos.txFrames + " 帧 · 静止跳过 " + qos.contentSkip +
                    " 帧 · 本端残帧 " + qos.partialFrameDrops + " · 空闲 " + qos.idleMs + " ms",
            )
        } else {
            lines.add("被控端 QoS：未上报（老被控端不发这些字段）")
        }

        val display = state.displayLabel ?: "未知"
        val device = shortDeviceId(state.deviceId) ?: "未知"
        lines.add("目标屏：" + display + " · 被控端：" + device)
        return lines.joinToString("\n")
    }
}
