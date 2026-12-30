package com.nycdesk.app

import android.content.Context
import android.content.SharedPreferences
import com.nycdesk.app.view.ToolbarAnchor

internal const val TAG = "NycDeskMain"

/**
 * 等主线程把几何落地的最长时间。
 *
 * 解码线程在上屏前同步等这一下（见 `onFrameAboutToPresent`），为的是「新帧与新矩形同一帧
 * 生效」。等不到就先上屏、下一帧再补：宁可差一帧，也不许把解码线程卡住。
 */
internal const val FRAME_SYNC_TIMEOUT_MS = 20L

/**
 * ack 暂存的几何最多等多久的帧。
 *
 * 为什么需要这条兜底：`viewport_ack` 与它描述的那一帧在**同一条 TCP 流**上，而帧是先生成的
 * （宿主先编码、主循环随后发 ack），所以到达顺序不保证 —— 实测 5 次平移里 2 次是帧先到。
 * 帧先到时没有画面能和 ack 配对，几何只能等下一帧；若桌面恰好静止，下一帧可能一秒才来。
 * 40ms ≈ 1.2 帧（30fps）：等到就是一帧内的无缝替换，等不到就按 ack 落地（最多差一帧画面）。
 */
internal const val FRAME_OFFER_DEADLINE_MS = 40L

/** 松手后最多等这么久把 smooth_out 打出来（缺的段写 -1，便于区分「慢」与「没发生」）。 */
internal const val SMOOTHNESS_REPORT_GRACE_MS = 700L

/** 摘剪贴板轮询线程时最多等它退出多久：它每 200ms 一拍，interrupt 后立刻退出。 */
internal const val CLIPBOARD_POLLER_JOIN_MS = 500L


internal const val AUTO_RECONNECT_MAX = 3

/** 同一波触发（回前台 + 网络监听注册补发）的去重窗口：窗口内只有第一条排进退避链。 */
internal const val RECONNECT_DEDUP_MS = 2000L

/// 控制页通道行的高度：与系统设置里的开关行同高（Material 开关行 48dp + 一点留白），
/// 手指点得准，五行也放得下。
internal const val LANE_ROW_DP = 56

/// 远程解锁等待上限：被控端给助手进程 30s（输入 + 等 WTS 判定），这里留 5s 余量。
/// 比远端预算短会把「其实解锁成功了」报成超时，而超时的处置里包含「已用掉一次机会」。
internal const val UNLOCK_TIMEOUT_MS = 35_000L

/// 服务启停的回包上限：SCM 换状态最长等 10s，再留 2s。
internal const val SERVICE_TIMEOUT_MS = 12_000L

/// PARTIAL 占位诊断读数的刷新间隔：一秒一次，够用户念，也不每帧折腾 UI。
internal const val VIDEO_DIAG_TICK_MS = 1_000L

/// 光标读数（`cursor_rx`）的打点间隔：一秒一行，验收按它读"每秒条数"。
internal const val CURSOR_LOG_INTERVAL_MS = 1_000L

/// 本应用自己的 SharedPreferences（服务器列表、会话 pin、TOFU 记录都在这里）。
internal const val PREFS_NAME = "nycdesk"

/** 本 App 唯一的持久化 store：三十来处 getSharedPreferences(PREFS_NAME, MODE_PRIVATE) 的公共段。 */
internal fun MainActivity.prefs(): SharedPreferences =
    getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)

/// 用户手填的会话通道 pin（空 = 用端点配置的 session_pins）。
internal const val KEY_SESSION_PIN = "session_pin"

/**
 * 实例状态（`Bundle`，不是 SharedPreferences）：重建时保住用户选的连接方式。
 *
 * 与上面那些 `KEY_*` 分开命名，是因为它们活在一次 Activity 生命周期里，退出应用就该忘掉
 * —— 存进 prefs 会让「上次切到直连」变成下次启动的默认值，那是另一条产品决定。
 */
internal const val STATE_MODE = "state_mode"
internal const val STATE_CONTROLLED_MODE = "state_controlled_mode"

/**
 * 直连身份（每 `host:port` 一条 pin，TOFU + 变了就拒绝）。
 *
 * 与 [KEY_TOFU] 分开：那是「这台信令服务器是谁」，这是「这台被控端是谁」；
 * 两类记录的处置相反（前者可继续、后者必须拒绝），存在一起就会被一个清空动作一起抹掉。
 */
internal const val KEY_DIRECT_PIN = "direct_pins"

/// 上面那条 pin 属于哪个端点（host:port）。换被控端必须换 pin，对账靠它。
internal const val KEY_SESSION_PIN_ADDR = "session_pin_addr"

/**
 * 信令模式上次**成功**使用的配对码（CON-05 信任持久化）：退出重进后预填连接框，
 * 用户点一次连接即可，不再要求重新配对。宿主侧的配对码是持久设置（desktop
 * settings 的 controlled.pairCode），记住的码跨会话仍有效；用户在宿主上改码后
 * 这里会得到「配对码没对上」，重输一次即更新 —— 与换 pin 的处置一致。
 * 直连模式不落这里：它有自己的 pin 簿（KEY_DIRECT_PIN，按 host:port 对账）。
 */
internal const val KEY_LAST_PAIR_CODE = "last_pair_code"

/// 橡皮筋每帧回收比例（9 帧 ≈ 150ms 收干净）。
internal const val OVERSCROLL_SETTLE_STEP = 0.35

/** 诊断读数（顶上调试条 + 详情里的连接详情块）的开关，跨会话记住。 */
internal const val KEY_DIAG_READOUT = "diag_readout"
internal const val KEY_CAMERA_WINDOW_X = "camera_window_x"
internal const val KEY_CAMERA_WINDOW_Y = "camera_window_y"
internal const val KEY_CAMERA_WINDOW_W = "camera_window_w"

/**
 * 四块面板想要的**内容高度**（dp）。真实高度还要被 `SessionDockLayout.sheet` 夹一次：
 * 竖屏最多占画面 55%、横屏最多占可用宽度的 90% —— 抽屉打开时画面还得看得见。
 */
internal const val MORE_SHEET_HEIGHT_DP = 420
internal const val DETAIL_SHEET_HEIGHT_DP = 380
internal const val FILE_SHEET_HEIGHT_DP = 340

/** SAF 选文件的活动结果码（只在本 Activity 内用，取一个不会与系统请求撞的值）。 */

/// 屏幕录制授权（被控端；MediaProjection 的系统对话框）。
internal const val REQ_MEDIA_PROJECTION = 0x4A22

// 1 秒一次：读数要「现在」的值，比这更快只是在刷屏（没有帧时也不会更新，因为
// 帧率本来就来自帧）。
internal const val INFO_REFRESH_MS = 1000L


/// 保存的服务器列表 + 上次选中的那台（JSON；[ServerBook] 是格式的唯一权威）。

/// 保存的直连目标 + 上次选中的那台（JSON；[DirectTargetBook] 是格式的唯一权威）。

/// 连接历史（JSON；[ConnectionHistory] 是格式的唯一权威，最多 50 条）。
internal const val KEY_CONNECTION_HISTORY = "connection_history"

/// 被用户忽略的建议值地址（端点配置还在给，但不再显示、不再兜底）。
internal const val KEY_IGNORED_SUGGESTION = "ignored_suggested_addr"

/// 服务器身份（TOFU）记录（JSON；[TofuStore] 是格式的唯一权威）。
internal const val KEY_TOFU = "tofu_identities"
internal const val KEY_TOFU_CORRUPT_BACKUP = "tofu_identities_corrupt_backup"

/// 连接页「详情」是否展开（默认收起：pin / 端点 / 诊断不占主界面）。

/// 没有服务器可连时的提示：必须同时给出两条能照着做的路。
internal const val NO_SERVER_HINT = "还没有可用的服务器：粘贴「配对码@主机:端口」，或点上面「服务器」添加一台"

/// 滚轮灵敏度（Float，0.5–3.0）。
internal const val KEY_WHEEL_SENSITIVITY = "wheel_sensitivity"

/** 主控端直连的默认端口（设置 → 主控端 → 默认端口）。 */
internal const val KEY_DEFAULT_PORT = "default_port"
internal const val DEFAULT_DIRECT_PORT = 7812

/// 灵敏度滑杆每一单位对应几档（0.05 一档：0.5–3.0 是 50 档，手指够分）。
internal const val SENSITIVITY_STEPS_PER_UNIT = 20f

/// 缩放按钮每一档的倍数（＋ / −）。
internal const val ZOOM_STEP_FACTOR = 1.25

/// 松手时离边缘多近才吸边（dp）：只有「真的到边了」才吸，其余按放手的位置停。
internal const val TOOLBAR_SNAP_DP = 8

/// 鼠标面板的拖动判定阈值：小于它算轻点（轻点交给面板自己的热区）。
internal const val DRAG_SLOP_DP = 8

/// 鼠标面板的位置与展开态（与工具条同一套归一化格式）。
internal const val KEY_MOUSE_PANEL_ANCHOR = "mouse_panel_anchor"

/// 键盘面板的位置（COL-265，同一套归一化格式）。「复位」把它写回默认值。
internal const val KEY_KEYBOARD_PANEL_ANCHOR = "keyboard_panel_anchor"

/// 键盘输入模式（C 融合第二步）：true = 直连（默认，系统键盘直发），false = 缓冲面板（用户显式切回时记住）。
internal const val KEY_KEYBOARD_DIRECT = "keyboard_direct"

/// 底栏的位置（归一化）。默认右下角 = 改前「贴底 / 贴右」的同一个位置，
/// 所以老用户升级后看到的还是那条贴着边缘的底栏，只是现在可以拖走（用户 2026-12-05）。
internal const val KEY_DOCK_ANCHOR = "dock_anchor"

/// 底栏第二行快捷动作是否展开（默认展开；用户 2026-12-30 拍板可折叠，状态记在 prefs）。
internal const val KEY_DOCK_QUICK_EXPANDED = "dock_quick_expanded"

internal val DOCK_ANCHOR_DEFAULT = ToolbarAnchor(1.0, 1.0)

/**
 * 面板默认落在右侧中下、**收起**：它盖住画面的面积比工具条大得多，
 * 用户第一次进会话该看到的是画面，而不是一块挡在中间的控制块。
 */
internal val PANEL_ANCHOR_DEFAULT = ToolbarAnchor(1.0, 0.62, collapsed = true)

/// 绝对定位语义的按钮文案（默认档）：手指落在画面哪一点，远端光标就去哪一点。
internal const val MODE_ABSOLUTE_LABEL = "绝对定位"

/// 相对位移语义的按钮文案（精修档）：手指走多少，光标走多少。
internal const val MODE_RELATIVE_LABEL = "触摸板"

/// 相对位移意图：手指扫过整幅画面 ≈ 光标扫过远端画面的这一比例。
internal const val TOUCHPAD_HALF_SCREEN = 0.5

/// 通知权限请求码（API 33+）。结果不影响会话：拒绝也能开会话，只是保活差一档。
internal const val REQUEST_NOTIFICATIONS = 0x4E59

/// 增益下限：再低就"推不动"，手要拖出屏幕才到屏幕边。
internal const val MIN_POINTER_GAIN = 0.25

/// 增益上限：再高就"太飘"，1px 手抖光标跳十几个像素，点不中。
internal const val MAX_POINTER_GAIN = 8.0
