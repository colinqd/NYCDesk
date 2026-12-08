package com.nycdesk.app.view

/**
 * 设置页的清单（规格 `nycd-settings-ia-spec.md`）：**按角色 × 模式分类，每个设置只有一个可编辑处**。
 *
 * 为什么是"清单 + 断言"而不是直接写布局：上一版把同一件事摆在了两处（灵敏度/方向/诊断在会话抽屉、
 * 又在设置；地址/pin 在连接页详情、又在服务器表单）。两处都能改同一个值时，界面看不出哪一处生效，
 * 出事时也查不出是谁改的。这一份清单把「哪一行属于哪一组、能不能编辑」变成可断言的数据
 * （[SettingsCatalogTest]），界面只按它摆。
 *
 * 纯 Kotlin，零 `android.*`。
 */
object SettingsCatalog {

    /** 四个分组卡，顺序固定（规格 §1）。 */
    enum class Group(val title: String) {
        CONTROLLED("被控端"),
        CONTROLLER("主控端"),
        SERVERS("信令服务器"),
        GENERAL("通用"),
    }

    val GROUPS: List<Group> = Group.entries.toList()

    /** 组内小节标题。空字符串表示这一行直接挂在分组卡里，不另起小节。 */
    const val DIRECT = "直连模式"
    const val SIGNALING = "信令服务器模式"
    const val STARTUP = "启动"
    const val IDENTITY = "安全与身份"
    const val UNLOCK = "远程解锁服务"
    const val LOOK = "外观与操作"
    const val DIAG = "诊断"
    const val ABOUT = "关于"

    /** 「通用」卡里的小节顺序（规格 §1 的树）。 */
    val GENERAL_SECTIONS: List<String> = listOf(STARTUP, IDENTITY, UNLOCK, LOOK, DIAG, ABOUT)

    /**
     * 一行设置。
     *
     * [editable] 是这份清单存在的理由：**同一个设置项只允许有一行 editable = true**。
     * 只读行（角色无关的状态、本端未实现的说明）可以出现在多处，因为它们改不了任何东西。
     */
    data class Item(
        val id: String,
        val title: String,
        val note: String,
        val group: Group,
        val section: String = "",
        val editable: Boolean = false,
    )

    // ---- 被控端（Android 本端未实现：只放配对码与只读说明，不造功能页） ----
    const val CONTROLLED_CODE = "controlled_pair_code"
    const val CONTROLLED_DIRECT = "controlled_direct_mode"
    const val CONTROLLED_SIGNALING = "controlled_signaling_mode"

    // ---- 主控端 ----
    const val CONTROLLER_DEFAULT_PORT = "controller_direct_default_port"
    const val CONTROLLER_HISTORY = "controller_direct_history"
    const val CONTROLLER_SERVER = "controller_signaling_server"

    // ---- 信令服务器（唯一的管理面板） ----
    const val SERVERS_MANAGE = "servers_manage"

    // ---- 通用 ----
    const val GENERAL_STARTUP = "general_startup"
    const val GENERAL_FINGERPRINT = "general_identity_fingerprint"
    const val GENERAL_SESSION_PIN = "general_session_pin"
    const val GENERAL_CLEAR_SESSION_PIN = "general_clear_session_pin"
    const val GENERAL_CLEAR_DIRECT = "general_clear_direct"
    const val GENERAL_CLEAR_TOFU = "general_clear_servers"
    const val GENERAL_UNLOCK = "general_unlock_service"
    const val GENERAL_ORIENTATION = "general_orientation"
    const val GENERAL_WHEEL = "general_wheel_sensitivity"
    const val GENERAL_DIAG = "general_diag_readout"
    const val GENERAL_VERSION = "general_about_version"
    const val GENERAL_BUILD = "general_about_build"
    const val GENERAL_LICENSE = "general_about_license"

    val ITEMS: List<Item> = listOf(
        // 被控端：配对码是唯一进门凭证，但它由**被控端**生成；本端暂不支持被控端，所以只读。
        Item(
            CONTROLLED_CODE, "配对码",
            "唯一进门凭证：由被控端生成并显示；本端暂不支持被控端",
            Group.CONTROLLED,
        ),
        Item(
            CONTROLLED_DIRECT, "直连",
            "监听端口由被控端页负责；本端还没有被控端实现",
            Group.CONTROLLED, DIRECT,
        ),
        Item(
            CONTROLLED_SIGNALING, "信令服务器",
            "注册状态由被控端页显示；本端不会向服务器登记自己",
            Group.CONTROLLED, SIGNALING,
        ),

        // 主控端：直连的默认端口与历史连接属于"配置"，只在这里；连接页只选服务器、填配对码。
        Item(
            CONTROLLER_DEFAULT_PORT, "默认端口",
            "主控页直连时预填的端口；被控端不是这个端口时逐次改",
            Group.CONTROLLER, DIRECT, editable = true,
        ),
        Item(
            CONTROLLER_HISTORY, "历史连接",
            "记住的被控端（每台一条身份）；可从主控页直连卡里填入",
            Group.CONTROLLER, DIRECT,
        ),
        Item(
            CONTROLLER_SERVER, "信令服务器",
            "连接时用哪一台；添加 / 编辑 / 删除在「信令服务器」卡里",
            Group.CONTROLLER, SIGNALING,
        ),

        // 信令服务器：全 App 唯一的管理面板。
        Item(
            SERVERS_MANAGE, "服务器列表",
            "添加 / 编辑 / 删除 / 设为当前；缺 pin 的服务器不能选中",
            Group.SERVERS, editable = true,
        ),

        Item(
            GENERAL_STARTUP, "启动",
            "打开后停在角色选择页；Android 端没有开机自启与托盘",
            Group.GENERAL, STARTUP,
        ),
        Item(
            GENERAL_FINGERPRINT, "本机设备 ID 与指纹",
            "被控端用它认出这台手机；私钥在 AndroidKeyStore 里，永不导出",
            Group.GENERAL, IDENTITY,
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
            "只清直连被控端的记录，不动信令服务器",
            Group.GENERAL, IDENTITY,
        ),
        Item(
            GENERAL_CLEAR_TOFU, "清除服务器身份",
            "下次连接重新走首次信任，不是静默重新信任",
            Group.GENERAL, IDENTITY,
        ),
        Item(
            GENERAL_UNLOCK, "远程解锁",
            "由被控端提供服务：本端只发送解锁请求，不安装服务",
            Group.GENERAL, UNLOCK,
        ),
        Item(
            GENERAL_ORIENTATION, "屏幕方向",
            "自动 / 锁定，跨启动记住",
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
     * 被删掉的重复入口 → 它现在的唯一位置。
     *
     * 这五条是规格 §2 表里的桌面键；Android 侧同构地删掉了「连接页详情里的配对码/会话 pin 可编辑框」
     * 与「连接页里的服务器管理动作」，它们现在的唯一位置写在 [REMOVED_DUPLICATES] 的值上。
     * 断言见 [SettingsCatalogTest.deletedDuplicatesStayDeleted]。
     */
    val REMOVED_DUPLICATES: Map<String, String> = mapOf(
        "settings_listen_port" to CONTROLLED_DIRECT,
        "settings_allow_input" to "被控端页的媒体授权卡",
        "settings_allow_camera" to "被控端页的媒体授权卡",
        "settings_allow_audio" to "被控端页的媒体授权卡",
        "settings_endpoint_section" to SERVERS_MANAGE,
        "controller_pane_pairing_code_field" to CONTROLLER_SERVER,
        "controller_pane_session_pin_field" to GENERAL_SESSION_PIN,
    )

    fun items(group: Group): List<Item> = ITEMS.filter { it.group == group }

    fun item(id: String): Item? = ITEMS.firstOrNull { it.id == id }

    /** 这一组里的小节，按第一次出现的顺序（界面据此排子标题）。 */
    fun sections(group: Group): List<String> =
        items(group).map { it.section }.filter { it.isNotEmpty() }.distinct()
}
