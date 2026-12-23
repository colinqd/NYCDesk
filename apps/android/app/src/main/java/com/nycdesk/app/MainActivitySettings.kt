@file:Suppress("TooManyFunctions") // 拆分自 MainActivity 的扩展函数文件；按内聚切分后仍超过单文件 11 个函数的上限。

package com.nycdesk.app

import android.content.*
import android.content.ClipboardManager
import android.os.*
import android.util.Log
import android.view.*
import android.widget.*
import com.nycdesk.app.crypto.*
import com.nycdesk.app.net.*
import com.nycdesk.app.session.*
import com.nycdesk.app.view.*
import com.nycdesk.app.view.LocalAddresses
import java.net.*
import java.util.*

/** 切连接方式。两个方式看到的是两套字段，切换时不需要保住另一套的输入。 */
internal fun MainActivity.switchMode(mode: ConnectScreen.Mode) {
    if (selectedMode == mode) return
    selectedMode = mode
    errorText.visibility = View.GONE
    Log.i("NYCDESK", "mode=" + mode.name)
    renderScreen()
    renderState()
}

/**
 * 按「角色 × 方式」摆控件。
 *
 * 判断全部交给 [ConnectScreen.plan]（纯 Kotlin，有表驱动单测）；这里只执行它的结论。
 * 为什么不在界面代码里再写一遍 if：三端要同一套结构，判断散在界面里就必然各自漂移。
 */
/**
 * 按「方式」摆主控页的控件。
 *
 * 判断全部交给 [ConnectScreen.plan]（纯 Kotlin，有表驱动单测）；这里只执行它的结论。
 * 被控端那一页也在这里刷，因为它同样要按「方式」解释「为什么这一种也不行」。
 */
internal fun MainActivity.renderScreen() {
    val plan = ConnectScreen.plan(
        ConnectScreen.Role.CONTROLLER,
        selectedMode,
        ConnectScreen.Capability.ANDROID,
    )
    modeSegmented.select(if (plan.mode == ConnectScreen.Mode.DIRECT) 0 else 1)
    // 直连没有「地址/端口输入框」可以填了：没选中一台的话，按钮是灰的，理由就写在这一行
    // （灰按钮不写为什么等于让用户自己猜）。
    val directMissingReason = if (plan.mode == ConnectScreen.Mode.DIRECT && directBook.selectedTarget() == null) {
        if (directBook.targets.isEmpty()) DirectTargetListModel.NEED_SAVED else DirectTargetListModel.NEED_SELECTED
    } else {
        null
    }
    modeTagline.text =
        if (directMissingReason == null) plan.mode.tagline else "${plan.mode.tagline} · $directMissingReason"
    directGroup.visibility =
        if (plan.mode == ConnectScreen.Mode.DIRECT) View.VISIBLE else View.GONE
    signalingGroup.visibility =
        if (plan.mode == ConnectScreen.Mode.SIGNALING) View.VISIBLE else View.GONE

    capabilityNotice.text = plan.notice ?: ""
    capabilityNotice.visibility = if (plan.notice == null) View.GONE else View.VISIBLE

    connectButton.text = plan.primaryLabel
    connectButton.isEnabled = plan.primaryEnabled && !busy && !connected && directMissingReason == null
    altButton.text = plan.alt?.label ?: ""
    altButton.visibility = if (plan.alt == null) View.GONE else View.VISIBLE

    if (isControlledSegmentedInitialized()) {
        controlledSegmented.select(if (controlledMode == ConnectScreen.Mode.DIRECT) 0 else 1)
        controlledDirectGroup.visibility =
            if (controlledMode == ConnectScreen.Mode.DIRECT) View.VISIBLE else View.GONE
        controlledSignalingGroup.visibility =
            if (controlledMode == ConnectScreen.Mode.SIGNALING) View.VISIBLE else View.GONE
        // 信令模式的通知/按钮可用性由 renderControlled 统一给（它知道注册状态与服务器 pin）：
        // 两者都在这里再写一次会让「能力已支持」与「这次注册失败」两个结论互相覆盖。
        // 直连这一条的文案/可用性由状态机给（renderControlled 是唯一出口）。
        renderControlled()
    }
    // 详情里的会话 pin 状态、设置页的当前值都从同一份状态推：切页时一起刷，不留旧字。
    refreshSettings()
    renderStatus()
}

/**
 * 底部状态条：**连接 <词> · 被控 <词> · 版本**（与桌面端同口径）。
 *
 * 三段都是全局事实，所以任何页面都同时显示两件事：主控这条会话连没连上、本机有没有
 * 在被人控。改前这里是「按页面切换语义」——被控页把左段换成被控词、中段再写一遍
 * 同一句话（`hostStatusShort()`），于是一行里出现两个「等待连接」，而顶栏徽标与页内
 * 徽标又是第三、第四个（2026-12-13 用户：「同一个连接状态标识在三处重复」）。
 */
@Suppress("CyclomaticComplexMethod") // 状态条三段要按页面/连接/被控状态一起映射，分支集中在一处才能保证口径一致。
internal fun MainActivity.renderStatus() {
    val phase = when (lifecycle.phase) {
        SessionLifecycle.Phase.CONNECTING -> ConnectScreen.Phase.CONNECTING
        SessionLifecycle.Phase.LIVE -> ConnectScreen.Phase.CONNECTED
        SessionLifecycle.Phase.DROPPED -> ConnectScreen.Phase.FAILED
        SessionLifecycle.Phase.IDLE ->
            if (isErrorTextInitialized() && errorText.visibility == View.VISIBLE) {
                ConnectScreen.Phase.FAILED
            } else {
                ConnectScreen.Phase.IDLE
            }
    }
    val tone = AppShell.toneFor(phase)
    if (isStatusLeftInitialized()) {
        statusLeft.text = AppShell.connectLabel(phase)
        statusLeft.setTextColor(toneColor(tone))
    }
    if (isStatusMiddleInitialized()) {
        val (word, hostTone) = hostBadgeState()
        statusMiddle.text = AppShell.controlledLabel(word)
        statusMiddle.setTextColor(toneColor(hostTone))
    }
    if (isStatusRightInitialized()) statusRight.text = appVersion
}

/** 语气 → 颜色令牌。徽标、状态条、卡片状态行共用这一处映射。 */
internal fun MainActivity.toneColor(tone: AppShell.Tone): Int = ui.color(
    when (tone) {
        AppShell.Tone.NEUTRAL -> R.color.nyc_text_muted
        AppShell.Tone.PRIMARY -> R.color.nyc_primary
        AppShell.Tone.SUCCESS -> R.color.nyc_success
        AppShell.Tone.DANGER -> R.color.nyc_danger
    },
)

internal fun MainActivity.renderState() {
    renderScreen()
    // 断线后仍停在会话页（浮层给出原因与出口）：不能因为 connected=false 就把人踢回
    // 连接页，那样「画面突然消失」正是这次要修的那类体验。
    if (!connected && lifecycle.phase != SessionLifecycle.Phase.DROPPED &&
        isSessionPaneInitialized()
    ) {
        sessionPane.visibility = View.GONE
        // 控制页同理：它描述的是**这条会话**，会话没了就不该继续占着屏幕。
        if (isControlPaneInitialized()) controlPane.visibility = View.GONE
    }
}

// ---------- ycdesk 页面用到的数据装配 ----------

/** 日志的一行：连接路径、失败原文、设置动作都走这里，界面只按 [ConnectLog] 的结论落字。 */
/** 连接日志（文件管理页的说明也进这一条时间线）。 */
internal fun MainActivity.note(text: String) {
    val add = {
        connectLog.add(text)
        refreshLog()
    }
    // 连接线程也会写日志（阶段、握手失败），界面只能在主线程落字。
    if (Looper.myLooper() == Looper.getMainLooper()) add() else runOnUiThread(add)
}

internal fun MainActivity.refreshLog() {
    val text = connectLog.text()
    // 日志盒只放最近两行（NYCD-196）：「刚刚发生了什么」一眼看到，全程走「查看全部」。
    for (box in logBoxes) box.setText(connectLog.tailText(LogBoxActions.PREVIEW_LINES))
    if (isFullLogTextInitialized()) fullLogText.text = text
}

/**
 * 日志盒标题行的「清除」：一键清空界面缓冲。
 *
 * 因为日志本来就不落盘，这里没有二次确认（它不是不可恢复的数据）；边界写在按钮下面的
 * 那一行说明里（[LogBoxActions.CLEAR_NOTE]）。
 */
internal fun MainActivity.clearConnectLog() {
    LogBoxActions.clear(connectLog)
    refreshLog()
    Toast.makeText(this, "已清空日志缓冲", Toast.LENGTH_SHORT).show()
}

/** 设置页的当前值：只读状态，不改变任何东西（见 [SettingsCatalog]）。 */
internal fun MainActivity.refreshSettings() {
    if (!isSettingsValuesInitialized()) return
    settingsValues[SettingsCatalog.GENERAL_ORIENTATION]?.text =
        orientationState.rotateLabel + " · " + orientationState.lockLabel(currentDirection())
    settingsValues[SettingsCatalog.GENERAL_WHEEL]?.text =
        String.format(Locale.US, "%.2f×", wheelSensitivity)
    settingsValues[SettingsCatalog.GENERAL_DIAG]?.text = if (diagReadout.on) "开" else "关"
    settingsValues[SettingsCatalog.GENERAL_VERSION]?.text = appVersion
    settingsValues[SettingsCatalog.GENERAL_BUILD]?.text = buildType()
    if (isSettingsWheelLabelInitialized()) {
        settingsWheelLabel.text = String.format(Locale.US, "当前 %.2f×", wheelSensitivity)
    }
}

/** debug / release：AGP 8 默认不生成 BuildConfig，所以读 applicationInfo 的 debuggable 位。 */
internal fun MainActivity.buildType(): String =
    if ((applicationInfo.flags and android.content.pm.ApplicationInfo.FLAG_DEBUGGABLE) != 0) {
        "debug"
    } else {
        "release"
    }

/** 主控端直连的默认端口（设置 → 主控端 → 默认端口）。 */
internal fun MainActivity.loadDefaultPort(): Int = getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
    .getInt(KEY_DEFAULT_PORT, DEFAULT_DIRECT_PORT)

/** 设备身份在后台线程读：首次会生成 P-256 密钥，不该拿它卡首帧。 */
@Suppress("TooGenericExceptionCaught") // Keystore 读取失败要落成可见原因，异常统一转成「读取失败」状态。
internal fun MainActivity.loadDeviceIdentity() {
    Thread {
        val state = try {
            KeystoreIdentityProvider().loadOrCreate()
        } catch (e: Exception) {
            IdentityState.Absent(e.javaClass.simpleName + ": " + (e.message ?: "无详情"))
        }
        runOnUiThread {
            when (state) {
                is IdentityState.Ready -> {
                    deviceIdentity = state.identity
                    deviceIdentityReason = "不可用"
                }
                is IdentityState.Absent -> {
                    deviceIdentity = null
                    deviceIdentityReason = "不可用：" + state.reason
                }
            }
            applyDeviceIdentity()
        }
    }.start()
}

internal fun MainActivity.applyDeviceIdentity() {
    // 设备 ID / 指纹只在设置页出现一次（NYCD-186）：主控页与被控页不再各有一张同样的卡。
    renderDeviceInfo()
    refreshSettings()
}

/** 本机网络地址：被控端页折叠区里的那一行（IPv4、非回环、网卡已启用）。 */
@Suppress("TooGenericExceptionCaught", "SwallowedException") // 枚举本机地址失败时显示空列表，网络接口异常没有比「读不到」更多的信息。
internal fun MainActivity.loadLocalAddresses() {
    Thread {
        val entries = try {
            NetworkInterface.getNetworkInterfaces().toList().flatMap { iface ->
                iface.inetAddresses.toList().mapNotNull { addr ->
                    val host = addr.hostAddress ?: return@mapNotNull null
                    if (LocalAddresses.usable(iface.name, host, iface.isUp, addr.isLoopbackAddress)) {
                        LocalAddresses.Entry(iface.name, host)
                    } else {
                        null
                    }
                }
            }
        } catch (e: Exception) {
            emptyList()
        }
        runOnUiThread {
            if (isLocalNetworkTextInitialized()) {
                localNetworkText.text = LocalAddresses.format(entries)
            }
        }
    }.start()
}

internal fun MainActivity.copyText(label: String, value: String) {
    val clipboard = getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
    clipboard.setPrimaryClip(ClipData.newPlainText(label, value))
    Toast.makeText(this, "已复制" + label, Toast.LENGTH_SHORT).show()
}

/** 清除信令服务器的身份记录：下一次连接重新走首次信任（与直连身份分开）。 */
@Suppress("TooGenericExceptionCaught", "SwallowedException") // 清除 TOFU 是用户显式操作，失败只记日志并保留原记录，异常里没有更多信息。
internal fun MainActivity.clearTofu() {
    val count = tofu.size
    val cleared = getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE).edit()
        .remove(KEY_TOFU_CORRUPT_BACKUP)
        .putString(KEY_TOFU, TofuStore.encode(emptyMap()))
        .commit()
    if (!cleared) {
        showError("无法持久清除服务器身份记录；为避免重新信任，连接仍保持锁定。")
        return
    }
    tofu = emptyMap()
    tofuStoreCorrupted = false
    Toast.makeText(
        this,
        if (count == 0) "本来就没有记住任何服务器身份" else "已清除 " + count + " 台服务器的身份记录",
        Toast.LENGTH_SHORT,
    ).show()
    note("已清除 " + count + " 台服务器的身份记录")
    renderServerRow()
}

