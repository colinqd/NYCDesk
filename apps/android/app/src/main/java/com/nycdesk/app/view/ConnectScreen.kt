package com.nycdesk.app.view

/**
 * 连接页的信息架构：角色（主控端/被控端）× 连接方式（直连/信令服务器）。
 *
 * 为什么抽成纯函数：三端要同一套骨架与文案（`docs/ui-ia.md` §3），但每端**今天真的能做什么**
 * 不同 —— 能力由调用方以 [Capability] 传进来（Android 的四条路径见 [Capability.ANDROID]），
 * 界面结构只有一份实现，不会出现「入口画出来了，按下去没人接」的假入口。
 *
 * 零 `android.*`：JVM 单测直接跑，表驱动断言见 [com.nycdesk.app.view.ConnectScreenTest]。
 */
object ConnectScreen {

    /** 本机在这条会话里的角色。文案里两句话解释「我是谁」，不让人靠猜。 */
    enum class Role(val label: String, val tagline: String) {
        CONTROLLER("主控端", "我在控制别人"),
        CONTROLLED("被控端", "允许别人控制我"),
    }

    /**
     * 连接方式。两种方式**不是同一个输入框的不同格式**：直连要对方的地址，信令要服务器。
     * 「不经服务器」与「经服务器」必须在界面上分开，否则用户只能靠「填的是 IP 还是域名」猜。
     */
    enum class Mode(val label: String, val tagline: String) {
        DIRECT("直连", "不经服务器，直接填对方地址"),
        SIGNALING("信令服务器", "经服务器找到对方"),
    }

    /**
     * 从实例状态里取回连接方式：取不到（首次创建、旧版本没存、名字对不上）就用 [fallback]。
     *
     * 为什么需要它：Activity 被系统重建（旋转、深色模式、后台被回收后回来）时，`selectedMode`
     * 这个字段会退回声明时的默认值。不恢复的话「直连模式下旋转一下」就变成信令 —— 与
     * 「重建时又跑一遍 intent 预填」是同一个病：**重建不该改变用户的选择**。
     */
    fun modeFrom(saved: String?, fallback: Mode): Mode =
        Mode.values().firstOrNull { it.name == saved } ?: fallback

    /** 各方式需要的字段。顺序就是界面上的顺序。 */
    enum class Field(val label: String, val hint: String) {
        PEER_ADDRESS("被控端地址", "例如 192.168.1.10"),
        PEER_PORT("端口", "例如 7812"),
        SERVER("服务器", "选择或添加一台信令服务器"),
        PAIRING_CODE("配对码", "例如 ABCD-1234"),
        LOCAL_PORT("本机端口", "例如 7812"),
    }

    /** 状态区只有这四个词（三端共用），细节跟在冒号后面。 */
    enum class Phase(val label: String) {
        IDLE("未连接"),
        CONNECTING("连接中"),
        CONNECTED("已连接"),
        FAILED("失败"),
    }

    /**
     * 一个平台今天的能力表 —— 记录的是**已实现并验证过**的路径，不是路线图。
     *
     * 把「尚未实现」写成 false 是刻意的：这一层宁可让入口灰掉，也不许界面假装能连。
     */
    data class Capability(
        val name: String,
        val controllerDirect: Boolean,
        val controllerSignaling: Boolean,
        val controlledDirect: Boolean,
        val controlledSignaling: Boolean,
        /** 缺口的一句人话解释；同端的各个入口共用，避免三处各说各的。 */
        val summary: String,
    ) {
        fun supports(role: Role, mode: Mode): Boolean = when (role) {
            Role.CONTROLLER ->
                if (mode == Mode.DIRECT) controllerDirect else controllerSignaling
            Role.CONTROLLED ->
                if (mode == Mode.DIRECT) controlledDirect else controlledSignaling
        }

        /** 这个角色在本端有没有任何一条可用路径。整端没做与某方式没做要分开说。 */
        fun supports(role: Role): Boolean =
            supports(role, Mode.DIRECT) || supports(role, Mode.SIGNALING)

        companion object {
            /**
             * Android 今天的事实：可作为主控端，直连被控端**或**经信令服务器连接。
             *
             * 直连在 NYCD-163 之前是 false（当时 Android 只有信令这一条路）。现在两条都能连，
             * 区别只在于「谁告诉你被控端在哪」：直连是用户填的地址，信令是服务器按码 lookup。
             *
             * 被控端（NYCD-191/193）：**直连**（监听端口 + TLS + 配对码 + 前台服务）与**信令**
             * （注册到服务器、由服务器按码 lookup）两条都已实现。这里记的是「客户端存在」，
             * 不保证这一次真的注册成功 —— 注册失败由被控页的状态行如实显示，能力位不跟着来回跳。
             */
            val ANDROID = Capability(
                name = "Android 端",
                controllerDirect = true,
                controllerSignaling = true,
                controlledDirect = true,
                controlledSignaling = true,
                summary = "Android 端可作主控端直连或经信令连接；被控端支持直连（监听端口 + 配对码）与信令注册。",
            )
        }
    }

    /** 本方式不可用时的出路。只指向**同一角色下真的可用**的另一种方式。 */
    data class Alt(val label: String, val mode: Mode)

    /**
     * 一次渲染需要的全部决定。
     *
     * [primaryEnabled] 与 [notice]/[alt] 是联动的：不可用时主操作禁用、必须给一句原因，
     * 并且（当另一方式可用时）给一个能点的出路 —— 禁用按钮而没有下文，等于把人关在死页面里。
     */
    data class Plan(
        val role: Role,
        val mode: Mode,
        val fields: List<Field>,
        val primaryLabel: String,
        val primaryEnabled: Boolean,
        val notice: String?,
        val alt: Alt?,
        /** 「详情」（pin、端点、诊断）只在本方式可用时给：不可用时它没有任何可看的东西。 */
        val details: Boolean,
    )

    private const val UNSUPPORTED = "本端暂不支持"

    fun plan(role: Role, mode: Mode, capability: Capability): Plan {
        val supported = capability.supports(role, mode)
        val other = if (mode == Mode.DIRECT) Mode.SIGNALING else Mode.DIRECT
        val alt = if (!supported && capability.supports(role, other)) {
            Alt("改用" + other.label, other)
        } else {
            null
        }
        // 角色级的缺口优先：Android 被控端整端没做，说「这个方式不支持」会把话说小。
        val notice = when {
            supported -> null
            !capability.supports(role) -> "$UNSUPPORTED${role.label}：${capability.summary}"
            else -> "$UNSUPPORTED${mode.label}：${capability.summary}" +
                if (alt != null) " 本次请${alt.label}。" else ""
        }
        return Plan(
            role = role,
            mode = mode,
            fields = fieldsFor(role, mode),
            primaryLabel = if (supported) primaryLabelFor(role) else UNSUPPORTED,
            primaryEnabled = supported,
            notice = notice,
            alt = alt,
            details = supported,
        )
    }

    /** 每个角色 × 方式只列它真正需要的字段：多列一个就是让用户去理解不存在的概念。 */
    fun fieldsFor(role: Role, mode: Mode): List<Field> = when (role) {
        Role.CONTROLLER -> when (mode) {
            Mode.DIRECT -> listOf(Field.PEER_ADDRESS, Field.PEER_PORT, Field.PAIRING_CODE)
            Mode.SIGNALING -> listOf(Field.SERVER, Field.PAIRING_CODE)
        }
        Role.CONTROLLED -> when (mode) {
            Mode.DIRECT -> listOf(Field.LOCAL_PORT, Field.PAIRING_CODE)
            Mode.SIGNALING -> listOf(Field.SERVER, Field.PAIRING_CODE)
        }
    }

    /** 每屏只有一个主操作，角色决定它的名字。 */
    fun primaryLabelFor(role: Role): String = when (role) {
        Role.CONTROLLER -> "连接"
        Role.CONTROLLED -> "开始允许被控"
    }

    /** 状态区一行字：四个状态词 + 可选的细节（「连接中：正在核实配对码」）。 */
}
