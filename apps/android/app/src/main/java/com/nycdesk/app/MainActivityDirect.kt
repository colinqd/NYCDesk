package com.nycdesk.app

import android.content.Context
import android.text.Editable
import android.text.InputType
import android.text.Spanned
import android.text.TextWatcher
import android.util.Log
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.view.inputmethod.EditorInfo
import android.view.inputmethod.InputMethodManager
import android.widget.EditText
import android.widget.FrameLayout
import com.nycdesk.app.input.DirectImeBridge
import com.nycdesk.app.input.KeyboardComposer
import com.nycdesk.app.input.ModifierState
import com.nycdesk.app.session.state.SessionOverlay
import com.nycdesk.app.view.ModifierBarView

// ---------- 直连文本输入（C 融合第二步，缺省输入方式）----------
//
// 点远端画面弹系统 IME，隐形输入框承接，「已上屏文本」的差分实时发往被控端；键盘面板
// 降级为缓冲模式（暂存 + 发送语义不动）。差分在 [DirectImeBridge]（纯逻辑，单测钉死）；
// 这一层只做四件事：建控件、把输入框变化投进输入线程、模式开合、日志。

/**
 * 隐形输入落点 + 修饰键条建进会话 stage（[buildSessionPane] 调一次）。
 *
 * 落点对齐桌面 `ImeTextForwarder` 的 1x1 透明做法：极小但**仍在布局与焦点树里** ——
 * GONE/INVISIBLE 会让输入法随焦点一起失效。1dp 见方放在左上角，输入面铺满 stage 盖着它，
 * 画面触控照常走输入面（passthrough 用例钉住）；输入类型与缓冲输入框同一套
 * （NYCD-455：密码变体会杀死中文组词，这里绝不再犯）。
 */
internal fun MainActivity.buildDirectIme() {
    // 缺省直连（用户 2026-12-30 批准：系统输入法直发更好用）；显式切回缓冲面板的用户
    // 已落盘 false，这里原样尊重。
    keyboardDirect = prefs().getBoolean(KEY_KEYBOARD_DIRECT, true)
    val initial = if (keyboardDirect) View.VISIBLE else View.GONE
    val field = EditText(this)
    // afterTextChanged 是「变化已完全落定」的那一拍：组词区间此时才是终态（onTextChanged
    // 可能在 span 应用之前回调，读到的组词区间会滞后一拍）。
    field.addTextChangedListener(object : TextWatcher {
        override fun beforeTextChanged(s: CharSequence?, a: Int, b: Int, c: Int) = Unit
        override fun onTextChanged(s: CharSequence?, a: Int, b: Int, c: Int) = Unit
        override fun afterTextChanged(s: Editable?) = onDirectInputChanged()
    })
    field.inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_MULTI_LINE or
        InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
    field.imeOptions = EditorInfo.IME_FLAG_NO_ENTER_ACTION
    field.isSingleLine = false
    // 注意不许关 focusableInTouchMode：触屏窗口处于 touch mode，requestFocus 只认
    // focusableInTouchMode 的视图 —— 关了它落点永远拿不到焦点，IME 永远挂不上
    // （2026-12-29 真机：shown=false focus=0 钉到这一行）。1dp 见方 + 输入面盖着它，
    // 用户的触摸永远先落到输入面，不会误触这个落点。
    field.alpha = 0f
    field.isCursorVisible = false
    field.importantForAutofill = View.IMPORTANT_FOR_AUTOFILL_NO
    field.contentDescription = "直连输入落点：系统键盘打字实时发往被控端"
    field.layoutParams = FrameLayout.LayoutParams(dp(1), dp(1))
    field.visibility = initial
    directImeField = field
    val bar = ModifierBarView(this).apply {
        // 锁存键与常驻特殊键走同一条回调：与缓冲面板 onActionKey 同一分流（toggle vs 单次击键）。
        onKey = { key -> if (key.toggle) toggleModifierKey(key) else sendSpecialKey(key) }
        // 键条标签是模式开关的另一头：回缓冲面板（dock「键盘」槽在直连态只管拉起 IME）。
        onSwitchBack = {
            exitDirectMode("bar_switch")
            applyOverlay(SessionOverlay(keyboard = true), "bar_switch")
        }
        visibility = initial
        layoutParams = FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply { gravity = Gravity.BOTTOM }
    }
    directBar = bar
    stage.addView(field)
    stage.addView(bar)
}

/**
 * 输入框变化（UI 线程）：取全文 + 组词区间（SPAN_COMPOSING），投进输入线程算差分并
 * 按序投递 —— 计划与投递都在输入线程，与鼠标/特殊键同一份顺序保证；基准
 * （[DirectImeBridge.sent]）也只在输入线程推进，没有跨线程竞争。
 */
@Suppress("TooGenericExceptionCaught") // 投递失败只影响这一拍，转成读数提示不让一次输入崩掉界面。
internal fun MainActivity.onDirectInputChanged() {
    // 程序化清空（断开/切模式）静音，避免又回灌一次差分。
    if (directMuted) return
    val field = directImeField ?: return
    val text = field.text?.toString() ?: return
    val spanned = field.text as? Spanned
    // 组词区间取第一段（桌面端同口径：IME 组词是一个区间）；区间越界当没有组词，不吞字。
    val span = spanned?.getSpans(0, spanned.length, Any::class.java)
        ?.firstOrNull { spanned.getSpanFlags(it) and Spanned.SPAN_COMPOSING != 0 }
    // 组词区间与文本必须**同一拍**取：输入线程只收现成数字。若拖到输入线程再去读活的
    // Editable，IME 在这两步之间又改了文本，区间位置对不上文本快照 —— 组词字被当正文
    // 发出，或定稿字被当组词吞掉。afterTextChanged 回调时区间已是终态，此处读无竞争。
    val composingStart = span?.let { spanned.getSpanStart(it) } ?: -1
    val composingEnd = span?.let { spanned.getSpanEnd(it) } ?: -1
    // 锁存修饰键快照与组词区间同一拍在 UI 线程取：ModifierState 只在 UI 线程改（点键条），
    // 输入线程只收现成的不可变集合。
    val locked = modifierState.lockedScanCodes
    inputExecutor.execute {
        val plan = directIme.plan(text, composingStart, composingEnd, locked)
        if (plan.actions.isEmpty()) return@execute
        try {
            deliverKeyboardChunk(session, KeyboardComposer.Chunk(0, plan.committed.length, plan.actions))
        } catch (e: Exception) {
            // 基准不推进：下一条输入从「远端已有」重新差分（可能重发失败前已送出的部分 ——
            // 通道已不可信，这是唯一能做的）；提示进读数，输入框内容不动。
            runOnUiThread { coordReadout.text = "直连输入发送失败：" + (e.message ?: "通道异常") }
            return@execute
        }
        directIme.ack(plan.committed)
        // 一次投递带完锁存修饰键就松开（与 sendSpecialKey 的 releaseAfterStroke 同口径）：
        // 不释放的话 Ctrl+C 之后每个字都会变成 Ctrl+X 快捷键。投递失败不释放（不 ack）。
        if (locked.isNotEmpty()) {
            runOnUiThread {
                modifierState.releaseAfterStroke()
                refreshLatchedKeys()
            }
        }
        // 「sent」在投递成功之后落：失败时基准不动、读数已有报错，日志不再提前抢答。
        Log.i(
            "NYCDESK",
            "direct_ime=sent chars=" + plan.committed.length + " actions=" + plan.actions.size +
                " mods=" + ModifierState.maskOf(locked),
        )
    }
}

/** 进直连模式：缓冲面板同刻收起（同一时刻一块面板），修饰键条升起，弹系统 IME。 */
internal fun MainActivity.enterDirectMode(reason: String) {
    keyboardDirect = true
    prefs().edit().putBoolean(KEY_KEYBOARD_DIRECT, true).apply()
    directImeField?.visibility = View.VISIBLE
    directBar?.visibility = View.VISIBLE
    placeDirectBar()
    applyOverlay(SessionOverlay.NONE, "enter_direct")
    Log.i("NYCDESK", "direct_mode=on reason=" + reason)
    // IME 弹出放到下一帧并失败重试一次：applyOverlay 的收键盘（hide）与这里的弹键盘（show）
    // 都走同一个 IMM，同帧连发时序不保 —— 一轮真机（457）怀疑正是这里把输入法吞了。
    directImeField?.post { showDirectIme(reason, retry = true) }
    coordReadout.text = "直连输入已开：点远端画面弹键盘，上屏一个字发一个字；回缓冲点键条上的「直连」"
}

/** 退直连模式（缓冲/直连开关的另一头，在底栏键盘槽）：收 IME、清落点、藏键条。 */
internal fun MainActivity.exitDirectMode(reason: String) {
    if (!keyboardDirect) return
    keyboardDirect = false
    prefs().edit().putBoolean(KEY_KEYBOARD_DIRECT, false).apply()
    hideIme()
    directImeField?.visibility = View.GONE
    clearDirectField()
    directBar?.visibility = View.GONE
    Log.i("NYCDESK", "direct_mode=off reason=" + reason)
}

/**
 * 弹系统 IME（直连开模式 / 点远端画面）：焦点给隐形落点，键盘随之弹出。
 *
 * 焦点探测（对齐桌面 #219 claimFocus 的思路）：直连打字去哪取决于被控端焦点，本会话
 * 还没点过画面就是「焦点未知」—— 提示先点目标窗口，不拦着打字（提示本身也是判据：
 * 真机复验读这一行就知道探测有没有生效）。
 */
internal fun MainActivity.showDirectIme(reason: String, retry: Boolean = true) {
    val field = directImeField?.apply { requestFocus() } ?: return
    val imm = getSystemService(Context.INPUT_METHOD_SERVICE) as? InputMethodManager ?: return
    val shown = imm.showSoftInput(field, InputMethodManager.SHOW_IMPLICIT)
    Log.i(
        "NYCDESK",
        "direct_ime=show reason=" + reason + " shown=" + shown +
            " focus=" + (if (field.hasFocus()) 1 else 0) +
            " retry=" + retry + " focus_known=" + directFocusKnown,
    )
    if (shown || !retry) {
        if (!directFocusKnown) coordReadout.text = "先点一下远端的目标窗口，再开始打字（字会落在最后点中的窗口里）"
        return
    }
    // shown=false = IMM 还在伺候旧视图（典型：缓冲面板刚收起、焦点刚搬过来）：
    // restartInput 把伺候对象重指到落点，再补一发 SHOW_IMPLICIT（真机 2026-12-29：加不加
    // restartInput 就是 IME 挂没挂上的分界）。
    imm.restartInput(field)
    field.postDelayed({
        val again = imm.showSoftInput(field, InputMethodManager.SHOW_IMPLICIT)
        Log.i(
            "NYCDESK",
            "direct_ime=show reason=" + reason + " retry2 shown=" + again +
                " focus=" + (if (field.hasFocus()) 1 else 0),
        )
    }, 150)
    if (!directFocusKnown) coordReadout.text = "先点一下远端的目标窗口，再开始打字（字会落在最后点中的窗口里）"
}

/**
 * 修饰键条贴在「底栏（含折叠钮）与系统输入法浮层」两者中较高那一个的上方：
 * stage 每次重摆（弹收 IME / 转屏 / 折叠第二行）与 IME 高度落定时都按当下形状夹一次。
 * 沉浸式下 IME 浮在 stage 上，只躲底栏会让整条组合键藏进系统键盘后面（NYCD-513）。
 */
internal fun MainActivity.placeDirectBar() {
    val bar = directBar ?: return
    val lp = bar.layoutParams as? FrameLayout.LayoutParams ?: return
    val bottom = keyboardBottomInsetPx()
    if (lp.bottomMargin == bottom) return
    bar.layoutParams = lp.apply { bottomMargin = bottom }
    Log.i(
        "NYCDESK",
        "direct_bar bottom=" + bottom + " ime=" + imeOverlapPx() +
            " stage=" + stage.width + "x" + stage.height + " h=" + bar.height,
    )
}

/** 清空直连落点（静音）：直连的草稿按差分已经发出去了，留着只会让差分从旧文本起步。 */
internal fun MainActivity.clearDirectField() {
    val field = directImeField ?: return
    directMuted = true
    try { field.setText("") } finally { directMuted = false }
    directIme.reset()
}
