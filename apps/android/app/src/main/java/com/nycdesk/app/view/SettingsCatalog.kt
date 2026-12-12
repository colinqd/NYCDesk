package com.nycdesk.app.view

/**
 * 设置页的清单（规格 `nycd-settings-ia-spec.md`）：**按角色 × 模式分类，每个设置只有一个可编辑处**。
 *
 * 2026-12-08（NYCD-186）用户把这张页再收一轮：**信令服务器 / 被控端 / 主控端三张卡整张删掉**，
 * 只留「通用」。管理入口与连接历史都回到了各自的页面就地（角色页只做当前动作），
 * 设备信息也只有一处（通用组的第一张卡）。删掉的 id 记在 [REMOVED_DUPLICATES]，
 * 由 [SettingsCatalogTest] 钉住，谁想加回来会先撞断言。
 *
 * 纯 Kotlin，零 `android.*`。
 */
object SettingsCatalog {

    /** 分组卡。只剩「通用」：角色卡的内容已经搬到角色页。 */
    enum class Group(val title: String) {
        GENERAL("通用"),
    }

    val GROUPS: List<Group> = listOf(Group.GENERAL)

    /** 组内小节标题。空字符串表示这一行直接挂在分组卡里，不另起小节。 */
    const val IDENTITY = "安全与身份"
    const val MEDIA = "媒体支持"
    const val UNLOCK = "远程解锁服务"
    const val LOOK = "外观与操作"
    const val DIAG = "诊断"
    const val ABOUT = "关于"

    /** 「通用」卡里的小节顺序（规格 §1 的树）。 */
    val GENERAL_SECTIONS: List<String> = listOf(IDENTITY, MEDIA, UNLOCK, LOOK, DIAG, ABOUT)

    /**
     * 一行设置。
     *
     * [editable] 是这份清单存在的理由：**同一个设置项只允许有一行 editable = true**。
     * 只读行（设备信息、状态、版本）可以出现在多处，因为它们改不了任何东西。
     */
    data class Item(
        val id: String,
        val title: String,
        val note: String,
        val group: Group,
        val section: String = "",
        val editable: Boolean = false,
    )

    // ---- 设备信息（通用组的第一张卡，独立于 [ITEMS] 的若干行之外整体渲染） ----
    /** 与 [DeviceInfoModel.CARD_ID] 同一个值：设置页里必须能找到这张卡。 */
    const val GENERAL_DEVICE_INFO = DeviceInfoModel.CARD_ID

    // ---- 通用 ----
    const val GENERAL_SESSION_PIN = "general_session_pin"
    const val GENERAL_CLEAR_SESSION_PIN = "general_clear_session_pin"
    const val GENERAL_CLEAR_DIRECT = "general_clear_direct"
    const val GENERAL_CLEAR_TOFU = "general_clear_servers"
    const val GENERAL_MEDIA_CAMERA = "general_media_camera"
    const val GENERAL_MEDIA_MICROPHONE = "general_media_microphone"
    const val GENERAL_UNLOCK = "general_unlock_service"
    const val GENERAL_UNLOCK_REMEMBER = "general_unlock_remember_password"
    const val GENERAL_ORIENTATION = "general_orientation"
    const val GENERAL_WHEEL = "general_wheel_sensitivity"
    const val GENERAL_DIAG = "general_diag_readout"
    const val GENERAL_VERSION = "general_about_version"
    const val GENERAL_BUILD = "general_about_build"
    const val GENERAL_LICENSE = "general_about_license"

    val ITEMS: List<Item> = listOf(
        // 设备信息卡排在最前（通用组的第一张卡）。
        Item(
            GENERAL_DEVICE_INFO, "设备信息",
            "设备 ID 与指纹（点击复制）；私钥在 AndroidKeyStore 里，永不导出",
            Group.GENERAL,
        ),
        Item(
            GENERAL_SESSION_PIN, "会话 pin",
            "被控端证书 SPKI SHA-256；留空回落到端点配置与 lookup 下发的身份",
            Group.GENERAL, IDENTITY, editable = true,
        ),
        Item(
            GENERAL_CLEAR_SESSION_PIN, "清除会话 pin",
            "会话通道缺少身份时不会降级为明文",
            Group.GENERAL, IDENTITY,
        ),
        Item(
            GENERAL_CLEAR_DIRECT, "清除直连身份",
            "只清直连被控端的记录，不动信令服务器与直连目标列表",
            Group.GENERAL, IDENTITY,
        ),
        Item(
            GENERAL_CLEAR_TOFU, "清除服务器身份",
            "下次连接重新走首次信任，不是静默重新信任",
            Group.GENERAL, IDENTITY,
        ),
        Item(
            GENERAL_MEDIA_CAMERA, "允许主控端查看本机摄像头",
            "默认关闭；关闭时对方请求会被明确拒绝，改完要重启被控才生效",
            Group.GENERAL, MEDIA,
        ),
        Item(
            GENERAL_MEDIA_MICROPHONE, "允许主控端听本机麦克风",
            "默认关闭；关闭时对方请求会被明确拒绝，改完要重启被控才生效",
            Group.GENERAL, MEDIA,
        ),
        Item(
            GENERAL_UNLOCK, "远程解锁",
            "由被控端提供服务：本端只发送解锁请求，不安装服务",
            Group.GENERAL, UNLOCK,
        ),
        Item(
            GENERAL_UNLOCK_REMEMBER,
            com.nycdesk.app.session.UnlockSecretSettings.TITLE,
            com.nycdesk.app.session.UnlockSecretSettings.NOTE,
            Group.GENERAL, UNLOCK,
        ),
        Item(
            GENERAL_ORIENTATION, "屏幕方向",
            "自动 / 锁定，每次启动回到竖屏",
            Group.GENERAL, LOOK,
        ),
        Item(
            GENERAL_WHEEL, "滚轮灵敏度",
            "会话里一指滑动折算成滚轮的格数",
            Group.GENERAL, LOOK, editable = true,
        ),
        Item(
            GENERAL_DIAG, "诊断读数",
            "会话画面上方的实时读数（fps / 码率 / 丢弃）",
            Group.GENERAL, DIAG,
        ),
        Item(
            GENERAL_VERSION, "版本",
            "与仓库根 VERSION 同源",
            Group.GENERAL, ABOUT,
        ),
        Item(
            GENERAL_BUILD, "构建",
            "debug / release；协议与桌面端同一份 schema 生成物",
            Group.GENERAL, ABOUT,
        ),
        Item(
            GENERAL_LICENSE, "许可",
            "仓库根 LICENSE",
            Group.GENERAL, ABOUT,
        ),
    )

    /**
     * 被删掉的入口 → 它现在的唯一位置。
     *
     * 值是**一个 id 或一句界面位置**（以「主控页」「被控端页」开头）。这样断言既能钉住
     * 「旧 id 不在了」，也能钉住「它去的地方说得出来」。
     */
    val REMOVED_DUPLICATES: Map<String, String> = mapOf(
        "settings_listen_port" to "被控端页的本机端口",
        "settings_allow_input" to "被控端页的媒体授权卡",
        "settings_allow_camera" to "被控端页的媒体授权卡",
        "settings_allow_audio" to "被控端页的媒体授权卡",
        "settings_endpoint_section" to "主控页的信令服务器下拉",
        "controller_pane_pairing_code_field" to "主控页的配对码输入框",
        "controller_pane_session_pin_field" to GENERAL_SESSION_PIN,
        "controller_direct_default_port" to "主控页的直连端口输入框",
        "controller_direct_history" to "主控页的连接历史",
        "controller_signaling_server" to "主控页的信令服务器下拉",
        // NYCD-186：三张角色卡整张删除（不是折叠、不是灰掉）。
        "settings_controlled_card" to "被控端页",
        "settings_controller_card" to "主控页",
        "settings_signaling_card" to "主控页的信令服务器下拉",
    )

    fun items(group: Group): List<Item> = ITEMS.filter { it.group == group }

    fun item(id: String): Item? = ITEMS.firstOrNull { it.id == id }

    /** 这一组里的小节，按第一次出现的顺序（界面据此排子标题）。 */
    fun sections(group: Group): List<String> =
        items(group).map { it.section }.filter { it.isNotEmpty() }.distinct()
}
