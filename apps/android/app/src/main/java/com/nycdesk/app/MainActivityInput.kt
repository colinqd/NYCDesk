@file:Suppress("TooManyFunctions") // 拆分自 MainActivity 的扩展函数文件；按内聚切分后仍超过单文件 11 个函数的上限。

package com.nycdesk.app

import android.util.Log
import android.view.*
import android.widget.*
import com.nycdesk.app.input.*
import com.nycdesk.app.net.*
import com.nycdesk.app.protocol.*
import com.nycdesk.app.view.*
import java.util.*

/**
 * 锁存键的唯一入口（工具条「按住左键 / 按住中键」，以及浮动面板上的左/中/右）。
 *
 * 状态只在 [mouseButtons] 里，这里只做三件事：把状态机算出的帧**按序**发出去、
 * 刷新两个界面、以及在没有会话时拒绝改状态 —— 否则界面会显示「已按住」而远端
 * 什么都没收到，用户下一次点击就会变成拖拽。
 *
 * 互斥（先松开另一个键）由 [ButtonLatch.toggle] 负责：界面不该自己判断顺序。
 */
internal fun MainActivity.toggleMouseButton(button: String) {
    val s = session
    if (s == null) {
        coordReadout.text = MouseButtons.shortLabel(button) + "锁存：未连接（未发包）"
        return
    }
    val changes = mouseButtons.toggle(button)
    refreshMouseButtons()
    sendButtonChanges(changes, "toggle")
    coordReadout.text = if (mouseButtons.isHeld(button)) {
        MouseButtons.shortLabel(button) + "已按住（在画面上滑动即为拖动）"
    } else {
        MouseButtons.shortLabel(button) + "已松开"
    }
}

/**
 * 安全释放：断开 / 断线 / 切后台 / 进导航模式 / 换输入语义 / 页面销毁都走这里。
 *
 * 顺序是「先落状态、再发 up」：up 可能发不出去（socket 已经没了），但本地状态绝不能
 * 停在「按住」—— 下次会话一开始远端就会带着一个按下的键，用户看到的是「一点就变成拖」。
 * 宿主侧 ReleaseAll 是兜底，不依赖它。
 */
internal fun MainActivity.releaseMouseButtons(reason: String) {
    val changes = mouseButtons.release()
    refreshMouseButtons()
    if (changes.isNotEmpty()) sendButtonChanges(changes, reason)
}

/** 按序发出状态机算出的帧；一个 runnable 发完整串，顺序不靠线程调度保证。 */
@Suppress("TooGenericExceptionCaught", "SwallowedException") // 按键帧发送失败只影响这一次按键，异常里没有比原因码更多的信息。
internal fun MainActivity.sendButtonChanges(changes: List<ButtonChange>, reason: String) {
    if (changes.isEmpty()) return
    val s = session ?: return
    val absolute = inputMode == PointerMotionPlanner.Mode.Absolute
    try {
        inputExecutor.execute {
            try {
                for (change in changes) {
                    if (absolute) {
                        // 绝对模式：落点先声明，再按键（不要依赖移动流的同级抑制）。
                        s.sendClick(lastPoint, change.button, change.down)
                    } else {
                        s.sendButtonPreservingCursor(change.button, change.down)
                    }
                    // 真机验收要「host 收到的 down 数 = up 数」，两侧各自的留痕缺一不可。
                    Log.i(
                        "NYCDESK",
                        "latch button=" + change.button + " down=" + change.down + " reason=" + reason,
                    )
                }
                val sent = s.sentCount
                val echo = s.echoCount
                runOnUiThread {
                    coordReadout.text =
                        "坐标：(" + lastPoint.x + ", " + lastPoint.y + ")  ·  " +
                            MouseButtons.statusLine(mouseButtons.held) + "  ·  已发送 " + sent +
                            " / 回显 " + echo
                }
            } catch (e: Exception) {
                runOnUiThread {
                    // 发不出去就不能假装按住了：状态一并释放，并如实报错。
                    mouseButtons.release()
                    refreshMouseButtons()
                    coordReadout.text = "按键发送失败：" + e.message
                }
            }
        }
    } catch (e: java.util.concurrent.RejectedExecutionException) {
        // 输入线程已关（正在退出/销毁）：状态已经清过了，这里只需要留痕。
        Log.w(TAG, "latch 发送跳过：输入线程已关闭 reason=" + reason)
    }
}

/**
 * 两个界面的刷新只有这一处。
 *
 * 工具条的两颗锁存键与面板的三颗按钮都从 [mouseButtons.held] 推出自己的亮灭 ——
 * 各写一份布尔就会出现「面板说按住了、工具条说松开了」，而那正是用户最先看到的矛盾。
 */
internal fun MainActivity.refreshMouseButtons() {
    val left = MouseButtons.toolbarVisual(MouseButtons.LEFT, mouseButtons.held)
    val middle = MouseButtons.toolbarVisual(MouseButtons.MIDDLE, mouseButtons.held)
    setDockRowValue(SessionDock.ROW_LATCH_LEFT, if (left.latched) "按着" else "松开")
    setDockRowValue(SessionDock.ROW_LATCH_MIDDLE, if (middle.latched) "按着" else "松开")
    setDockRowContentDescription(
        SessionDock.ROW_LATCH_LEFT,
        if (left.latched) "左键锁存中（点一下松开）" else "按住左键（点一下锁存）",
    )
    setDockRowContentDescription(
        SessionDock.ROW_LATCH_MIDDLE,
        if (middle.latched) "中键锁存中（点一下松开）" else "按住中键（点一下锁存）",
    )
    // 面板上的亮灭与中缝指示只从同一个 held 投影出来（视图里没有第二份状态）。
    mousePanel?.renderLatched(mouseButtons.held)
    // 锁存状态同时喂给输入面：按住时在指尖画环，用户才看得见「现在滑动就是拖动」。
    inputPad?.latchedButton = mouseButtons.held
    // 底栏「鼠标」槽在锁存时点亮：用户不用打开面板就知道「现在还按着」。
    setSlotActive(SessionDock.MOUSE, overlay.mouse || mouseButtons.held != null)
    // 真机验收要的是「面板与底栏显示一致」的**现场**：两边都从同一个 held 推出来，
    // 日志里并排摆着，读的人不必信代码。
    Log.i(
        "NYCDESK",
        "latch_state held=" + mouseButtons.held +
            " dock_left=" + (dockRowValues[SessionDock.ROW_LATCH_LEFT]?.text ?: "-") +
            " dock_middle=" + (dockRowValues[SessionDock.ROW_LATCH_MIDDLE]?.text ?: "-") +
            " panel_left_lit=" + MouseButtons.panelVisual(MouseButtons.LEFT, mouseButtons.held).latched +
            " panel_middle_lit=" + MouseButtons.panelVisual(MouseButtons.MIDDLE, mouseButtons.held).latched +
            " panel_right_lit=" + MouseButtons.panelVisual(MouseButtons.RIGHT, mouseButtons.held).latched +
            " status=" + MouseButtons.statusLine(mouseButtons.held),
    )
}

// ---------- 目标屏（多屏） ----------

/**
 * 用 lookup_reply 带回的屏表重建选择器。
 *
 * 屏表为空（旧版被控端）或只有一块屏时**整行隐藏**并复位到主屏：这是绝大多数用户的
 * 场景，多给一个「只能选唯一一项」的下拉只会增加负担。此时下方所有输入都带
 * display_id=0，与被控端按主屏注入的既有行为完全一致。
 */
internal fun MainActivity.applyDisplays(list: List<RemoteDisplay>) {
    displays = list
    if (selectedDisplayId != 0 && list.none { it.id == selectedDisplayId }) {
        // 上次选中的屏不在了（拔了副屏/换了主机）：如实回到主屏，而不是继续发一个
        // 已不存在的 id（那会让被控端每条输入都回退主屏并刷日志）。
        selectedDisplayId = 0
    }
    refreshDisplayPicker()
}

/** 重建芯片；屏表 ≤1 时整行收起。 */
internal fun MainActivity.refreshDisplayPicker() {
    val row = displayRow ?: return
    val chipRow = displayChipRow ?: return
    chipRow.removeAllViews()
    displayChips.clear()
    if (displays.size <= 1) {
        row.visibility = View.GONE
        return
    }
    row.visibility = View.VISIBLE
    for (display in displays) {
        // 0 是「主屏」别名：芯片上的真实 id 与主屏等价时，选中值统一记 0，
        // 这样「没选过」与「选了主屏」是同一种状态，不会出现两个都亮的情况。
        val value = if (display.isPrimary) 0 else display.id
        val chip = Button(this@refreshDisplayPicker).apply {
            text = display.compactLabel()
            textSize = 12f
            isAllCaps = false
            minHeight = 0
            minimumHeight = 0
            setPadding(dp(10), dp(2), dp(10), dp(2))
            alpha = if (value == selectedDisplayId) 1.0f else 0.55f
            setOnClickListener { selectDisplay(value) }
        }
        displayChips[value] = chip
        chipRow.addView(chip, LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT
        ).apply { setMargins(0, 0, dp(6), 0) })
    }
}

/**
 * 切换目标屏：改本端的输入 display_id，并让被控端把采集目标换过去。
 *
 * 两件事必须一起做。只改 display_id 会把点击投到一块**画面里看不见**的屏上；
 * 只换采集又会让坐标落在旧屏（用户看到的与点到的不是同一块）。
 */
internal fun MainActivity.selectDisplay(id: Int) {
    if (id == selectedDisplayId) return
    selectedDisplayId = id
    for ((chipId, chip) in displayChips) {
        chip.alpha = if (chipId == id) 1.0f else 0.55f
    }
    val label = displays.firstOrNull { (if (it.isPrimary) 0 else it.id) == id }?.compactLabel()
        ?: "主屏"
    // 会话没起来时只记下选择（连上之后 enterRealSession 会把它下发）。
    session?.let { s -> sendControl("切目标屏") { s.requestDisplay(id) } }
    coordReadout.text = "坐标：—  ·  目标屏切换为 $label  ·  已发送 ${session?.sentCount ?: 0} / 回显 ${session?.echoCount ?: 0}"
}

/**
 * 切换输入语义（绝对定位 ⇄ 相对位移）。
 *
 * 这个开关改动的是**输入语义**，不只是 UI：
 *   * 绝对定位：指尖位置直接映射成远端落点，光标跟着手指走；
 *   * 相对位移：手指位移乘增益换成远端物理像素，远端光标位置由远端维护。
 *
 * 切换时必须清掉上一模式的残留状态（左键锁存、进行中的手势、亚像素余量、去重基准），
 * 否则会出现「绝对定位里按下左键 → 切到相对位移 → 远端左键永远粘住」，或者
 * 第一帧带着上一段的半像素余量突然多走一行。
 */
internal fun MainActivity.applyInputMode(mode: PointerMotionPlanner.Mode) {
    if (inputMode == mode) return
    inputMode = mode
    // 换输入语义 = 换按键帧的落点口径，此刻按着的键继续按着只会在新口径下点错地方。
    releaseMouseButtons("input_mode")
    inputPad?.let { pad ->
        pad.cancelGesture()
        pad.invalidate()
    }
    planner.reset()
    updatePointerGain()
    refreshModeLabel()
    Log.i("NYCDESK", "input_mode=${if (mode == PointerMotionPlanner.Mode.Absolute) "absolute" else "incremental"}")
    // 切到触摸板必须当场说清语义（NYCD-488）：轻点只发按键、不动光标，落点永远是远端光标
    // 当前所在处。没有这条提示时，误触「指针模式」的人只会看到「鼠标失灵」——而模式不落盘，
    // 杀 App 又「自己好了」，正是 12-28 与 12-30 两次复发的形态（入口已收进「更多」抽屉）。
    val notice = if (mode == PointerMotionPlanner.Mode.Absolute) {
        "指针模式：绝对定位（点画面哪儿，光标到哪儿）"
    } else {
        "指针模式：触摸板（滑动移光标，轻点=左键；在「更多」抽屉点「指针模式」切回绝对定位）"
    }
    coordReadout.text = notice
    Toast.makeText(this, notice, Toast.LENGTH_LONG).show()
}

internal fun MainActivity.refreshModeLabel() {
    val absolute = inputMode == PointerMotionPlanner.Mode.Absolute
    val label = if (absolute) MODE_ABSOLUTE_LABEL else MODE_RELATIVE_LABEL
    setDockRowValue(SessionDock.ROW_MODE, label)
    // 稳定可读标识留在描述末尾（沿用改造前的 mode:direct / mode:touchpad 词表）：
    // E2E 断言模式状态时不依赖文案，脚本不用跟着改。
    setDockRowContentDescription(
        SessionDock.ROW_MODE,
        "指针模式：当前" + label + "，点一下切换到" +
            (if (absolute) MODE_RELATIVE_LABEL else MODE_ABSOLUTE_LABEL) +
            "（mode:" + (if (absolute) "direct" else "touchpad") + "）",
    )
}

/**
 * 按输入面尺寸与远端桌面尺寸反算相对位移的增益。
 *
 * 口径：手指扫过整块输入面（= 整幅可见画面），远端光标走过远端桌面宽度的
 * [PointerMotionPlanner.TOUCHPAD_SCREEN_RATIO] —— 半幅而不是整幅，是为了留出两倍余量：
 * 想点最右边的东西时不必把手指顶到屏幕边缘。
 *
 * 桌面物理宽优先取 [RemoteViewport.remoteWidth]（ack/帧反推的桌面宽），没有时退回
 * 「帧宽 ÷ source.width」：宿主自适应降分辨率时帧会变小，但相对位移注入的是桌面像素，
 * 用帧宽算会让灵敏度跟着宿主的输出档位漂移。
 *
 * 无远端尺寸时退回 [PointerMotionPlanner.DEFAULT_GAIN]，至少不会突然要么太飘要么推不动。
 */
internal fun MainActivity.updatePointerGain() {
    val pad = inputPad ?: return
    val padWidth = pad.width
    if (padWidth <= 0 || pad.height <= 0) {
        planner.gain = PointerMotionPlanner.DEFAULT_GAIN
        return
    }
    val fit = viewport.fit(padWidth.toDouble(), pad.height.toDouble())
    if (fit.isEmpty || fit.source.width <= 0.0) {
        planner.gain = PointerMotionPlanner.DEFAULT_GAIN
        return
    }
    val frame = remoteVideoSize
    val desktopWidth = viewport.remoteWidth?.takeIf { it > 0 }?.toDouble()
        ?: (frame?.width?.toDouble() ?: 0.0) / fit.source.width
    // 这一帧只覆盖 source.width 比例的桌面：整块桌面在输入面里占的像素宽要除回去。
    val visibleDesktopWidth = fit.contentWidth / fit.source.width
    planner.gain = PointerMotionPlanner.gainFor(desktopWidth, visibleDesktopWidth)
}

/**
 * 发一帧绝对落点。
 *
 * 不更新 coordReadout：移动帧最高 120Hz，每帧往 UI 线程投一次文本会让合成器跟着抖。
 * 读数只在离散事件（按键/滚轮/缩放）上更新，够用。
 */
@Suppress("TooGenericExceptionCaught") // 输入发送失败只记日志并提示，不让一次点击崩掉界面。
internal fun MainActivity.sendAbsolute(point: NormalizedPoint) {
    val s = session ?: return
    inputExecutor.execute {
        try {
            s.sendPoint(point)
        } catch (e: Exception) {
            runOnUiThread { coordReadout.text = "落点发送失败：${e.message}" }
        }
    }
}

/** 发一帧相对位移（已由误差扩散换算成整数远端像素，两个分量都非 0 或其中之一非 0）。 */
@Suppress("TooGenericExceptionCaught") // 同 sendAbsolute：一次位移失败不崩界面。
internal fun MainActivity.sendRelative(dx: Int, dy: Int) {
    val s = session ?: return
    inputExecutor.execute {
        try {
            s.sendRelative(dx, dy)
        } catch (e: Exception) {
            runOnUiThread { coordReadout.text = "相对移动发送失败：${e.message}" }
        }
    }
}

// ---------- 交互 ----------

/**
 * 发送一次完整击键（锁存修饰键 down → 键 down/up → 修饰键逆序 up）。
 *
 * 为什么同一个 executor 排队：与「发送」那份文本共用单线程，保证「先打字后按回车」
 * 的顺序。若回车走别的线程，可能抢在最后一个字符前面到达远端。
 *
 * 动作序列在 UI 线程算好再入队：用户点按钮那一刻看到的锁存状态，就是他期望发出的
 * 状态。放进 executor 里算，可能已经被后来的点击改掉了。
 */
@Suppress("TooGenericExceptionCaught") // 键盘发送失败只影响这一次击键，异常统一转成可见提示。
internal fun MainActivity.sendSpecialKey(key: KeyboardPad.Key) {
    val s = session
    if (s == null) {
        coordReadout.text = "键盘：${key.label}（未连接，未发包）"
        return
    }
    // needsShift：字符键自己带着「要不要 Shift」（`!` 这类），由 strokeActions 在这一次
    // 击键里临时按下/抬起 Shift —— 与粘滞锁存互不干扰（锁存的修饰键照旧生效）。
    val keys = TextDiffPlanner.strokeActions(
        key.scanCode,
        modifierState.lockedScanCodes,
        needsShift = key.needsShift,
    )
    Log.i(
        "NYCDESK",
        "kb_stroke key=${key.scanCode} label=${key.label} needsShift=${key.needsShift} " +
            "actions=${keys.size} latched=${modifierState.lockedScanCodes}",
    )
    // 这一击已经把锁存的修饰键展开成 down→键→up 了一整组，锁存随之作废（见
    // ModifierState.releaseAfterStroke）：留着的话，接下来每个字都会带上 Ctrl。
    modifierState.releaseAfterStroke()
    refreshLatchedKeys()
    inputExecutor.execute {
        try {
            for (action in keys) {
                s.sendKey(action.scanCode, down = action.down, modifiers = action.modifiers)
                remoteKeys.note(action.scanCode, action.down)
            }
        } catch (e: Exception) {
            runOnUiThread { coordReadout.text = "按键 ${key.label} 发送失败：${e.message}" }
            releaseAllKeys("key_send_failed")
        }
    }
}

/**
 * 粘滞修饰键开关：按一下锁存、再按一下释放。
 *
 * 锁存状态只影响后续击键，本身不发包——所以断线时点它也不会有「未发包」的假失败，
 * 锁存与否是纯本地状态，重连后立刻生效。
 */
internal fun MainActivity.toggleModifierKey(key: KeyboardPad.Key) {
    val locked = modifierState.toggle(key.scanCode)
    // 真机 Win+D 失败取证（2026-12-28）：锁存是纯本地状态，先钉住「用户按下的那一刻
    // 到底锁没锁上」，现场才知道断在锁存这一跳还是后面的发送。
    Log.i(
        "NYCDESK",
        "kb_toggle key=${key.scanCode} label=${key.label} locked=$locked " +
            "latched=${modifierState.lockedScanCodes}",
    )
    refreshLatchedKeys()
    coordReadout.text = if (locked) {
        "键盘：${key.label} 已锁存（接下来每次发送都带 ${key.label}，整段文字也会变成快捷键）"
    } else {
        "键盘：${key.label} 已释放"
    }
}

/** 锁存可视化：面板上的 Ctrl/Alt 填充强调色，未锁存时是常态底（一眼看得出谁按着）。 */
internal fun MainActivity.refreshLatchedKeys() {
    keyboardPanel?.pad?.refreshLatches(modifierState.lockedScanCodes)
    directBar?.refreshLatches(modifierState.lockedScanCodes)
}

/** 断开/重连时清掉锁存：跨会话残留会让下一个被控端莫名其妙收到带 Ctrl 的按键。 */
internal fun MainActivity.resetModifierLatch() {
    modifierState.releaseAll()
    refreshLatchedKeys()
}

/**
 * 投递一块文本：动作由 [TextDiffPlanner] 算好（含锁存修饰键的展开），这里只按顺序写 socket。
 *
 * 异常原样抛给 [KeyboardComposer.send]：它才知道这一块算不算发出去了。会话不在时抛
 * 而不是静默返回，是为了让「未连接」也走失败提示那条路（用户点发送后必须有回音）。
 */
@Suppress("TooGenericExceptionCaught") // 先释放所有按键再把异常原样抛给 KeyboardComposer，宽捕获是为了保证任何失败都走松键收尾。
internal fun MainActivity.deliverKeyboardChunk(s: SessionClient?, chunk: KeyboardComposer.Chunk) {
    val client = s ?: throw IllegalStateException("会话未连接")
    try {
        for (action in chunk.actions) {
            when (action) {
                is TextDiffPlanner.Action.Key -> {
                    client.sendKey(action.scanCode, down = action.down, modifiers = action.modifiers)
                    remoteKeys.note(action.scanCode, action.down)
                }
                is TextDiffPlanner.Action.Text -> client.sendText(action.text, action.replaceLen)
            }
        }
    } catch (e: Exception) {
        // 一条发不出去就说明通道不可信：这条 down 可能已经到了一半，远端会开始无限重复。
        releaseAllKeys("kb_send_failed")
        throw e
    }
}

/**
 * 滚轮发送器：纵向与横向只差「走哪个字段」和日志里的方向文案。
 *
 * 抽出来是因为两条路的其余部分（写 socket、读 sent/echo 计数、失败提示）完全相同，
 * 各写一份就是复制块，也会让「横向忘了捕捉异常」这种漏项悄悄活下来。
 */
@Suppress("TooGenericExceptionCaught") // 滚轮发送失败只影响这一拍，异常统一转成可见提示。
internal fun MainActivity.wheelHandler(horizontal: Boolean): (delta: Int, x: Int, y: Int) -> Unit =
    { delta, x, y ->
        val s = session
        val direction = when {
            horizontal && delta > 0 -> "右滚"
            horizontal -> "左滚"
            delta > 0 -> "上滚"
            else -> "下滚"
        }
        val label = if (horizontal) "横向滚轮" else "滚轮"
        // 定性结果的落点必须可查：真机上「这一划被判成滚动还是缩放」只有控件自己知道，
        // 而它正是用户唯一能感知的判据（双侧画面都在动，光看截图分不清）。
        // 落点也要能查：验收要的是「格数 + 落在远端的哪一点」，只报格数说不清滚的是哪块内容。
        Log.i(
            "NYCDESK",
            "gesture_out=wheel axis=${if (horizontal) "h" else "v"} delta=$delta at=$x,$y",
        )
        if (s == null) {
            coordReadout.text = "坐标：($x, $y)  ·  $label $delta（$direction，模拟预览）"
        } else {
            inputExecutor.execute {
                try {
                    if (horizontal) {
                        s.sendHWheel(delta, NormalizedPoint(x, y))
                    } else {
                        s.sendWheel(delta, NormalizedPoint(x, y))
                    }
                    val sent = s.sentCount
                    val echo = s.echoCount
                    runOnUiThread {
                        coordReadout.text =
                            "坐标：($x, $y)  ·  $label $delta（$direction）·  已发送 $sent / 回显 $echo"
                    }
                } catch (e: Exception) {
                    runOnUiThread {
                        coordReadout.text = "坐标：($x, $y)  ·  $label 发送失败：${e.message}"
                    }
                }
            }
        }
    }

/** 浮动控制面板落位：与工具条、鼠标面板同一套 place（归一化中心 + 承边夹取）。 */
/**
 * 抬起远端所有按键（COL-86）。
 *
 * 为什么要有这一个出口，而不是在各处「补发一条 up」：远端被按着的键会按系统自动重复
 * 速率一直出字符（用户报的「连续 aaaa…」）。补 up 的做法要求每条中断路径都记得自己
 * 漏了哪一条 up —— 漏掉一条就是无限重复。这里改成「什么都不问，全部抬起」：
 * 失焦、面板收起/关闭、Activity 暂停、发送异常，全部走这里。
 *
 * 代价是这些时刻会顺带清掉远端锁存的修饰键与鼠标按键；那是**正确**的方向：
 * 用户看不见面板时，任何「仍按着」的状态都只会在后端打字。
 */
@Suppress("TooGenericExceptionCaught") // 松键是收尾路径，任何异常都不能阻止其余键继续释放。
internal fun MainActivity.releaseAllKeys(reason: String) {
    val s = session
    val hadKeys = remoteKeys.anyHeld()
    remoteKeys.clear()
    if (s == null) return
    inputExecutor.execute {
        try {
            s.sendRelease()
            Log.i("NYCDESK", "kb_release_all reason=" + reason + " had_keys=" + hadKeys)
        } catch (e: Exception) {
            Log.i("NYCDESK", "kb_release_all reason=" + reason + " failed=" + (e.message ?: "?"))
        }
    }
    // 远端已经全抬了，本地的锁存显示必须跟着清，否则界面在骗人。
    modifierState.releaseAll()
    refreshLatchedKeys()
    refreshMouseButtons()
}

