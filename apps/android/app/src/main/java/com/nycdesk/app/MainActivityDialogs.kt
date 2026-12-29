@file:Suppress("TooManyFunctions") // 拆分自 MainActivity 的扩展函数文件；按内聚切分后仍超过单文件 11 个函数的上限。

package com.nycdesk.app

import android.app.*
import android.content.*
import android.os.*
import android.util.Log
import android.util.TypedValue
import android.view.*
import android.widget.*
import android.window.*
import com.nycdesk.app.connect.DialogImeGuard
import com.nycdesk.app.net.*
import com.nycdesk.app.session.*
import com.nycdesk.app.session.state.*
import com.nycdesk.app.view.*
import java.util.concurrent.*
import java.util.concurrent.atomic.*

/** 选中之后的界面收尾在 [ConnectFormController]；这里只转发。 */
internal fun MainActivity.selectServer(book: ServerBook.Book, persist: Boolean) {
    connectForm.selectServer(book, persist)
}

/**
 * 当前生效的服务器：保存过的选择优先，其次是端点配置给的那台。
 *
 * 后者是**建议值**而不是写死的默认：它来自随包/运维下发的端点配置，用户一旦选了别的，
 * 保存的选择就盖过它（方案约束「不内置唯一服务器」）。
 */
internal fun MainActivity.currentServer(): ConnectCode.Server? = currentEntry()?.asServer()

internal fun MainActivity.currentEntry(): ServerBook.Entry? =
    serverBook.selectedServer()
        ?: suggestedServer()?.let { ServerBook.Entry(it.host, it.port, pin = identityPin(it.addr)) }

/**
 * 端点配置给的建议值（没配端点、或这个地址已被用户忽略时为 null）。
 *
 * 「忽略」是这一批补的：建议值**不在服务器列表里**，以前删掉列表里同地址的那台之后它又出现，
 * 用户看到的是「默认服务器删不掉」。忽略状态按地址记，换配置照常出现。
 */
internal fun MainActivity.suggestedServer(): ConnectCode.Server? =
    ServerListModel.visibleSuggestion(
        endpoint?.endpoint?.let { ConnectCode.Server(it.host, it.port) },
        ignoredSuggestedAddr,
    )

/**
 * 这个地址有没有可信身份（信令这一跳只认它）。
 *
 * 两个来源，都必须是**为这个地址**给出的：列表里那一条自带的 pin，或签名 manifest 为同一个
 * 地址签的那条。这就是旧实现最贵的那个坑的反面——拿配置里**任意一台**的 pin 去校验你实际
 * 要连的那台，报出来的却是 `TLS_PIN_MISMATCH`（现场 NYCD-143）。
 *
 * **不读 endpoint.json 的 `pins`**：那份文件没有签名，身份只能来自列表（用户显式给出）
 * 或验签通过的 manifest（`docs/pin-manifest.md` 的口径），否则「下发一个地址」就顺带
 * 「下发了一个身份」。
 */
internal fun MainActivity.identityPin(addr: String): String? =
    serverBook.entry(addr)?.pin ?: trust?.pinsFor(addr)?.firstOrNull()

/**
 * 内置配置为这个**地址**给出的身份（签名 manifest）。
 *
 * 与 [identityPin] 的差别：这里**不看**列表里那一条。新建/改地址时判断「能不能自动带上 pin」
 * 只能问配置层 —— 列表里那条属于旧地址，带过来就是 NYCD-143 那个坑。
 */
internal fun MainActivity.configPinFor(addr: String): String? = trust?.pinsFor(addr)?.firstOrNull()

/**
 * 在 UI 线程弹一个二选一确认框，并阻塞等用户作答（调用方在握手线程上）。
 *
 * 信令首次连接与直连首次连接是同一个交互，只有标题/正文/确认文案不同；
 * 「锁屏走开 2 分钟算取消」的等待纪律只该有一份。
 */
internal fun MainActivity.confirmOnUiThread(
    title: String,
    message: String,
    positiveLabel: String,
    onAccept: () -> Unit,
): Boolean {
    if (isFinishing || isDestroyed) return false
    val answered = CountDownLatch(1)
    val accepted = AtomicBoolean(false)
    runOnUiThread {
        if (isFinishing || isDestroyed) {
            answered.countDown()
            return@runOnUiThread
        }
        AlertDialog.Builder(this)
            .setTitle(title)
            .setMessage(message)
            .setPositiveButton(positiveLabel) { _, _ ->
                onAccept()
                accepted.set(true)
                answered.countDown()
            }
            .setNegativeButton("取消") { _, _ -> answered.countDown() }
            .setOnCancelListener { answered.countDown() }
            .show()
    }
    // 用户可能锁屏走开：等太久就当取消 —— 握手线程不能永远挂着。
    answered.await(2, TimeUnit.MINUTES)
    return accepted.get()
}

/**
 * 首次连接的确认（在 TLS 握手线程上调用，所以要阻塞等主线程的答案）。
 *
 * 确认之后**当场**在主线程把 pin 写进列表（表里没有就新增一条）并记进 TOFU ——
 * 先落盘再放行，否则「确认了但没记住」会让下一次又弹一遍。
 * 用户取消/超时 → 不落盘，握手被中止（[ServerPinPolicy.firstUse] 抛 [FirstUseDeclinedException]），
 * 条目仍是未确认身份。
 */
internal fun MainActivity.askFirstUseConfirmation(server: ConnectCode.Server, pin: String): Boolean =
    confirmOnUiThread(
        title = ServerPinPolicy.FIRST_USE_TITLE,
        message = ServerPinPolicy.firstUseMessage(server.addr, pin),
        positiveLabel = "确认并记住",
    ) { rememberConfirmedIdentity(server, pin) }

/** 确认过的身份写进列表那一条（没有就先加一条）+ TOFU。必须在主线程调用。 */
internal fun MainActivity.rememberConfirmedIdentity(server: ConnectCode.Server, pin: String) {
    recordTofu(server.addr, pin)
    selectServer(
        ServerBook.withConfirmedPin(serverBook, server, pin, System.currentTimeMillis()),
        persist = true,
    )
    showServerNotice("已确认并记住身份：${server.addr}")
    note("identity.confirmed addr=${server.addr}")
}

/**
 * 主控页「信令服务器」下拉：一项一台，缺 pin 的可见但不可选。
 *
 * 判据全在 [ServerListModel.dropdown]；这里只把结论摆出来。被控端页那一行读的也是同一份
 * 结论（列表与说法只有一份，换页面不该换一套话）。
 */
internal fun MainActivity.renderServerRow() {
    val model = ServerListModel.dropdown(serverBook, suggestedServer(), ::identityPin)
    serverDropdownModel = model
    if (isServerDropdownInitialized()) {
        serverDropdown.render(
            items = model.options.map { DropdownPicker.Item(it.label, !it.placeholder) },
            selectedIndex = model.selectedIndex,
            hint = model.hint,
            editEnabled = model.buttons.editEnabled,
            deleteEnabled = model.buttons.deleteEnabled,
        )
    }
    if (isControlledServerDropdownInitialized()) {
        controlledServerDropdown.render(
            items = model.options.map { DropdownPicker.Item(it.label, !it.placeholder) },
            selectedIndex = model.selectedIndex,
            hint = model.hint,
            editEnabled = model.buttons.editEnabled,
            deleteEnabled = model.buttons.deleteEnabled,
        )
    }
    refreshSettings()
}

/**
 * 下拉里选了一项。
 *
 * 三种结论：说明行什么也不做；缺 pin 的项给那句拒绝并**把选择器拨回当前项**（重新渲染）；
 * 还没保存的建议值被选中 = 保存它（否则「用了建议值却没记下来」，下次又得从头找）。
 */
internal fun MainActivity.pickServer(index: Int) {
    val model = serverDropdownModel ?: return
    val option = model.options.getOrNull(index) ?: return
    when {
        option.placeholder -> renderServerRow()
        option.suggested -> saveSuggestedServer()
        // 未确认身份的也能选：连接那一步会先弹一次确认（确认前不建会话）。
        else -> selectServer(ServerBook.select(serverBook, option.addr), persist = true)
    }
}

/** 一行带颜色的反馈；失败仍然走 [showError]，这里只报「存下来了」。 */
internal fun MainActivity.showServerNotice(message: String) {
    if (!isServerNoticeInitialized()) return
    serverNotice.text = message
    serverNotice.visibility = View.VISIBLE
}

internal fun MainActivity.saveSuggestedServer() {
    val suggested = suggestedServer() ?: return
    selectServer(
        ServerBook.upsert(
            serverBook,
            ServerBook.Entry(suggested.host, suggested.port, pin = identityPin(suggested.addr)),
            System.currentTimeMillis(),
        ),
        persist = true,
    )
    showServerNotice("已保存：${suggested.addr}")
    note("已保存服务器 ${suggested.addr}")
}

/**
 * 删除一台：**先问一句**。删掉的是一台服务器的地址与身份，而这一行本身不解释后果；
 * 「已连接的会话不受影响」这句必须写出来，否则用户会以为删了就断线。
 */
internal fun MainActivity.confirmDeleteServer(addr: String) {
    AlertDialog.Builder(this)
        .setTitle("删除 $addr？")
        .setMessage("删除后这台不再出现在列表里，已连接的会话不受影响。")
        .setPositiveButton("删除") { _, _ -> deleteServer(addr) }
        .setNegativeButton("取消", null)
        .show()
}

/**
 * 下拉上的「删除」：结论来自 [ServerListModel.Buttons.deleteIsIgnore]。
 * 已保存条目 = 从表里删；未保存的建议值 = 记住忽略它（否则那条永远删不掉）。
 */
internal fun MainActivity.deleteSelectedServer() {
    val model = serverDropdownModel ?: return
    if (model.buttons.deleteIsIgnore) {
        confirmIgnoreSuggested()
        return
    }
    serverBook.selectedServer()?.let { confirmDeleteServer(it.addr) }
}

internal fun MainActivity.confirmIgnoreSuggested() {
    val suggested = ServerListModel.visibleSuggestion(
        endpoint?.endpoint?.let { ConnectCode.Server(it.host, it.port) },
        ignoredSuggestedAddr,
    ) ?: return
    AlertDialog.Builder(this)
        .setTitle("忽略建议值 ${suggested.addr}？")
        .setMessage(
            "它来自随包或运维下发的端点配置，不在服务器列表里；忽略后不会再出现在下拉里，" +
                "连接时也不再作为兜底。列表里已保存的服务器不受影响。",
        )
        .setPositiveButton("忽略") { _, _ -> ignoreSuggestedServer(suggested.addr) }
        .setNegativeButton("取消", null)
        .show()
}

internal fun MainActivity.ignoreSuggestedServer(addr: String) {
    ignoredSuggestedAddr = addr
    prefs().edit().putString(KEY_IGNORED_SUGGESTION, addr).apply()
    renderServerRow()
    showServerNotice("已忽略建议值 $addr（它不在服务器列表里）")
    note("忽略建议服务器 $addr")
}

/**
 * 用户把被忽略的那个地址**存进列表**了：清掉忽略标记 —— 现在它是一条正常的已保存服务器，
 * 删除走真删除，不需要再靠标记压着。不清的话，删掉这条之后它又会被当成「已忽略」而消失。
 */
internal fun MainActivity.clearIgnoredSuggestedIf(addr: String) {
    if (ignoredSuggestedAddr != null && ignoredSuggestedAddr.equals(addr, ignoreCase = true)) {
        ignoredSuggestedAddr = null
        prefs().edit().remove(KEY_IGNORED_SUGGESTION).apply()
    }
}

/**
 * 返回手势（用户 2026-12-08）：一次回上一页，主页上连滑两次才问要不要退出。
 *
 * 以前完全没有返回处理 —— 系统默认行为就是「一次就 finish()」，用户手里是「一不小心就没了」。
 * 这里不引 androidx（模块里一个 androidx 依赖都没有，也不许为这个加）：API 33+ 注册
 * `OnBackInvokedCallback`（预测性返回的现代入口），24..32 只有 `onBackPressed()` 这一条框架 API。
 * 两条都只调 [handleBack]，结论统一由 [BackPolicy] 给 —— 界面里不写第二套 if。
 */
internal fun MainActivity.installBackHandler() {
    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
        onBackInvokedDispatcher.registerOnBackInvokedCallback(
            OnBackInvokedDispatcher.PRIORITY_DEFAULT,
        ) { handleBack() }
    }
}

/** 主页 = 主页这一页正在显示（整页日志盖在上面时不算：那时返回应当关日志）。 */
internal fun MainActivity.onHomePage(): Boolean =
    currentPage == AppShell.Page.ROLE && !isLogPageOpen()

internal fun MainActivity.handleBack() {
    // 文件管理页开着：一次返回只关它，会话与页面都不动。
    if (fileManagerPage.isOpen()) {
        lastHomeBackAt = null
        fileManagerPage.closeManager()
        return
    }
    // 整页日志开着：一次返回只关这一层（回打开它的那一页），不许落到两级退出的判据上。
    // 判据在 [LogBoxActions.backClosesLogPage] —— 页面开着时它恒为 true，单测钉住这条顺序。
    if (LogBoxActions.backClosesLogPage(isLogPageOpen())) {
        lastHomeBackAt = null
        closeLogPage()
        return
    }
    // 会话里两层各自只管一层（COL-267，用户原话是「进入画面与退出画面都可返回处理」）：
    //  * 画面：返回 = 回控制页，会话不断；
    //  * 控制页：返回 = 问要不要断开（它已经是会话的主界面，没有「上一页」可退）。
    if (isSessionPaneInitialized() && sessionPane.visibility == View.VISIBLE) {
        lastHomeBackAt = null
        // 模型不知道这块画面（模拟预览直接进了画面）时，界面自己退：会话并不因此结束。
        if (sessionControl.desktopOn) sessionControl.toggleDesktop(controlLink) else leavePictureUi()
        applyControlUi()
        return
    }
    if (isControlPaneInitialized() && controlPane.visibility == View.VISIBLE) {
        lastHomeBackAt = null
        confirmDisconnect()
        return
    }
    val since = lastHomeBackAt?.let { System.currentTimeMillis() - it }
    when (BackPolicy.decide(onHomePage(), since)) {
        BackPolicy.Action.NavigateBack -> {
            lastHomeBackAt = null
            showPage(AppShell.Page.ROLE)
        }
        BackPolicy.Action.ShowExitConfirm -> {
            lastHomeBackAt = null
            confirmExitApp()
        }
        BackPolicy.Action.Ignore -> lastHomeBackAt = System.currentTimeMillis()
    }
}

/** 退出确认：确认按钮用危险色 —— 它会断会话，和「返回」不是一回事。 */
internal fun MainActivity.confirmExitApp() {
    if (isFinishing || isDestroyed) return
    val dialog = AlertDialog.Builder(this)
        .setTitle(BackPolicy.EXIT_TITLE)
        .setMessage(BackPolicy.EXIT_MESSAGE)
        .setPositiveButton(BackPolicy.EXIT_CONFIRM) { _, _ -> finish() }
        .setNegativeButton(BackPolicy.EXIT_CANCEL, null)
        .create()
    dialog.show()
    dialog.getButton(AlertDialog.BUTTON_POSITIVE)?.setTextColor(ui.color(R.color.nyc_danger))
}

internal fun MainActivity.isLogPageOpen(): Boolean =
    isPageLogInitialized() && pageLog.visibility == View.VISIBLE

/** 关闭整页日志：页内「返回」控件与系统返回都走这里（判据见 [LogBoxActions.returnPageOnClose]）。 */
internal fun MainActivity.closeLogPage() {
    showPage(LogBoxActions.returnPageOnClose(logReturnPage))
}

internal fun MainActivity.loadIgnoredSuggestion() {
    ignoredSuggestedAddr = prefs().getString(KEY_IGNORED_SUGGESTION, null)
        ?.trim()
        ?.takeIf { it.isNotEmpty() }
}

internal fun MainActivity.deleteServer(addr: String) {
    selectServer(ServerBook.remove(serverBook, addr), persist = true)
    val next = serverBook.selectedServer()?.addr ?: suggestedServer()?.addr
    showServerNotice("已删除 $addr；当前：${next ?: "没有可用的服务器"}")
    note("删除服务器 $addr；当前：${next ?: "没有可用的服务器"}")
}

internal fun MainActivity.editServer(from: String, next: ServerBook.Entry) {
    clearIgnoredSuggestedIf(next.addr)
    selectServer(ServerBook.edit(serverBook, from, next), persist = true)
    showServerNotice("已保存：${next.addr}")
    note("已保存服务器 ${next.addr}")
}

// ---------- 直连目标列表（NYCD-186） ----------

/** 主控页「直连」下拉：选中即把地址/端口填进下面的连接目标。判据在 [DirectTargetListModel]。 */
internal fun MainActivity.renderDirectTargetRow() {
    val model = DirectTargetListModel.build(directBook)
    directDropdownModel = model
    if (isDirectDropdownInitialized()) {
        directDropdown.render(
            items = model.options.map { DropdownPicker.Item(it.label, !it.placeholder) },
            selectedIndex = model.selectedIndex,
            hint = model.hint,
            editEnabled = model.buttons.editEnabled,
            deleteEnabled = model.buttons.deleteEnabled,
        )
    }
}

internal fun MainActivity.pickDirectTarget(index: Int) {
    val model = directDropdownModel ?: return
    val option = model.options.getOrNull(index) ?: return
    if (option.placeholder || option.addr.isEmpty()) {
        renderDirectTargetRow()
        return
    }
    selectDirectTarget(DirectTargetBook.select(directBook, option.addr), persist = true)
}

/** 选中之后：落盘、刷新下拉（实现在 [ConnectFormController]）。 */
internal fun MainActivity.selectDirectTarget(book: DirectTargetBook.Book, persist: Boolean) {
    connectForm.selectDirectTarget(book, persist)
    // 配对码按端点留存（457 一轮反馈）：选中即预填留存码；没存过就是空框（手输一次，连上就记住）。
    directCodeInput.setText(directCodeStore.get(book.selected ?: ""))
}

internal fun MainActivity.confirmDeleteDirectTarget(addr: String) {
    AlertDialog.Builder(this)
        .setTitle("删除 $addr？")
        .setMessage("删除后这台不再出现在直连列表里；已记住的身份记录不受影响（「清除直连身份」才清那个）。")
        .setPositiveButton("删除") { _, _ -> deleteDirectTarget(addr) }
        .setNegativeButton("取消", null)
        .show()
}

internal fun MainActivity.deleteDirectTarget(addr: String) {
    selectDirectTarget(DirectTargetBook.remove(directBook, addr), persist = true)
    note("已从直连列表删除 $addr")
}

internal fun MainActivity.directTargetForm(existing: DirectTargetBook.Entry?): MainActivity.DirectTargetForm {
    val body = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        setPadding(dp(20), dp(8), dp(20), 0)
    }
    val name = labeledInput(body, "名称（可选）", "例如：家里 / 办公室 / 客户机房")
    val host = labeledInput(body, "被控端地址", "例如 192.168.1.10（IPv6 写 fe80::1）")
    // 默认端口只作为占位提示：填成文本的话用户会以为「已经填好了」，连出来的是上一台的地址。
    val port = labeledInput(body, "端口", "留空不代表默认；例如 ${loadDefaultPort()}")
    val initial = FormDefaults.directTarget(existing)
    name.setText(initial.name)
    host.setText(initial.host)
    port.setText(initial.port)
    val error = TextView(this).apply {
        textSize = 12f
        setTextColor(ui.color(R.color.nyc_danger))
        visibility = View.GONE
        setPadding(0, 0, 0, dp(8))
    }
    body.addView(error)
    return MainActivity.DirectTargetForm(body, name, host, port, error)
}

/**
 * 添加/编辑被控端。保存按钮自己接管：校验失败时对话框必须留着，否则用户得重新敲地址。
 *
 * 校验只走 [DirectTargetBook.fromInput]（端口 1–65535、host 非空与「连接时」同一份实现）。
 */
internal fun MainActivity.showDirectTargetDialog(editAddr: String?) {
    val existing = editAddr?.let { directBook.entry(it) }
    if (editAddr != null && existing == null) return
    val form = directTargetForm(existing)
    val dialog = AlertDialog.Builder(this)
        .setTitle(if (existing == null) "添加被控端" else "编辑被控端")
        .setView(ScrollView(this).apply { addView(form.body) })
        .setPositiveButton("保存", null)
        .setNegativeButton("取消", null)
        .create()
    dialog.show()
    Log.i("NYCDESK", "dc_add_dialog=open edit=" + (existing != null))
    // COL-281 规避（顺序由 DialogImeGuard 决定，单测钉死）：对话框存续期整窗 ADJUST_NOTHING ——
    // 「对话框 + IME 同时 resize」的触发序列在开窗期就不成立；关窗先收 IME（对话框窗口的
    // token，活动窗口的 token 收不掉对话框上弹的键盘）再恢复 RESIZE，恢复时不再有第二个窗口。
    val imeGuard = DialogImeGuard({ hideIme(dialog.window?.decorView?.windowToken) }) { window.setSoftInputMode(it) }
    imeGuard.onShown()
    dialog.setOnDismissListener {
        Log.i("NYCDESK", "dc_add_dialog=close")
        imeGuard.onDismissed()
    }
    dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener {
        val entry = try {
            DirectTargetBook.fromInput(
                form.name.text.toString(),
                form.host.text.toString(),
                form.port.text.toString(),
            )
        } catch (e: DirectAddress.FormatException) {
            form.error.text = e.message ?: DirectAddress.expectedForm()
            form.error.visibility = View.VISIBLE
            return@setOnClickListener
        }
        form.error.visibility = View.GONE
        val book = if (existing == null) {
            DirectTargetBook.upsert(directBook, entry, System.currentTimeMillis())
        } else {
            DirectTargetBook.edit(directBook, existing.addr, entry)
        }
        selectDirectTarget(book, persist = true)
        note("已保存被控端 ${entry.addr}")
        Log.i("NYCDESK", "dc_add_dialog=save")
        dialog.dismiss()
    }
}

// ---------- 连接历史（NYCD-186） ----------

@Suppress("TooGenericExceptionCaught") // 连接历史是本地 JSON 记录，坏数据一律当空表处理并留日志。
internal fun MainActivity.loadConnectionHistory() {
    val raw = getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE).getString(KEY_CONNECTION_HISTORY, null)
    connectionHistory = try {
        ConnectionHistory.decode(raw)
    } catch (e: Exception) {
        Log.w(TAG, "connection_history unreadable: ${e.message}")
        emptyList()
    }
    renderConnectionHistory()
}

internal fun MainActivity.persistConnectionHistory() {
    prefs().edit().putString(KEY_CONNECTION_HISTORY, ConnectionHistory.encode(connectionHistory)).apply()
}

/** 连接成功/失败各记一条（直连与信令混在一张表里，靠「方式」分清）。 */
internal fun MainActivity.rememberConnection(target: String, mode: ConnectionHistory.Mode, result: ConnectionHistory.Result) {
    connectionHistory = ConnectionHistory.record(
        connectionHistory, target, mode, result, System.currentTimeMillis(),
    )
    persistConnectionHistory()
    renderConnectionHistory()
}

internal fun MainActivity.renderConnectionHistory() {
    if (!isConnectionHistoryBoxInitialized()) return
    val model = ConnectionHistoryModel.outbound(connectionHistory, System.currentTimeMillis())
    connectionHistoryBox.removeAllViews()
    connectionHistoryEmpty.text = model.emptyText
    connectionHistoryEmpty.visibility = if (model.empty) View.VISIBLE else View.GONE
    connectionClearAction.isEnabled = model.clearEnabled
    connectionClearAction.alpha = if (model.clearEnabled) 1f else 0.45f
    for (row in model.rows) {
        val line = ui.row(row.target, row.subtitle)
        if (row.failed) line.subtitle.setTextColor(ui.color(R.color.nyc_danger))
        connectionHistoryBox.addView(line.row)
    }
}

/** 清空要二次确认：它抹掉的是用户找回「上次连的是谁」的唯一线索。 */
internal fun MainActivity.confirmClearConnectionHistory() {
    if (connectionHistory.isEmpty()) return
    AlertDialog.Builder(this)
        .setTitle("清空连接历史？")
        .setMessage("只清这份记录，不影响已保存的服务器、直连目标与会话。")
        .setPositiveButton("清空") { _, _ ->
            connectionHistory = emptyList()
            persistConnectionHistory()
            renderConnectionHistory()
            note("已清空连接历史")
        }
        .setNegativeButton("取消", null)
        .show()
}

/**
 * 设置页「设备信息」卡：两行可复制 + 一行身份状态。判据在 [DeviceInfoModel] ——
 * 身份不可用时两行只写原因，不给「复制一句不可用」。
 */
internal fun MainActivity.renderDeviceInfo() {
    if (!isSettingsDeviceIdRowInitialized()) return
    val identity = deviceIdentity
    val model = DeviceInfoModel.build(
        deviceId = identity?.deviceId,
        fingerprint = identity?.fingerprintHex,
        reason = if (identity == null) deviceIdentityReason else null,
        hardwareBacked = identity?.hardwareBacked,
    )
    fun bind(row: Ui.RowView, id: String) {
        val field = model.fields.first { it.id == id }
        row.title.text = field.value
        row.subtitle.text = field.note
        row.row.isClickable = field.copyable
        row.row.isFocusable = field.copyable
        row.row.contentDescription =
            if (field.copyable) field.label + "，点击复制" else field.label + "：" + field.value
        row.row.setOnClickListener {
            if (field.copyable) {
                DeviceInfoModel.copy(field) { label, value -> copyText(label, value) }
            }
        }
    }
    bind(settingsDeviceIdRow, "device_info_id")
    bind(settingsFingerprintRow, "device_info_fingerprint")
    val status = model.fields.first { it.id == "device_info_identity" }
    settingsIdentityStatus.text = status.label + "：" + status.value + " · " + status.note
}

/**
 * 设置 → 通用 → 远程解锁服务的一行：「记住锁屏密码（加密）」开关。
 *
 * 默认开启（用户 2026-12-12 的口径：输入一次，以后点解锁就直接解锁）。关掉时
 * **立刻**清掉已记住的密文与 Keystore 密钥；只是把开关置灰不算关闭。
 */
internal fun MainActivity.unlockRememberRow(): Pair<View, Switch> {
    val item = requireNotNull(SettingsCatalog.item(SettingsCatalog.GENERAL_UNLOCK_REMEMBER)) {
        "设置项未登记：${SettingsCatalog.GENERAL_UNLOCK_REMEMBER}"
    }
    val row = ui.row(item.title, item.note)
    val toggle = Switch(this).apply {
        isChecked = prefs().getBoolean(UnlockSecretSettings.KEY, UnlockSecretSettings.default())
        contentDescription = item.title
        setOnCheckedChangeListener { _, checked ->
            getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE).edit()
                .putBoolean(UnlockSecretSettings.KEY, checked).apply()
            if (!checked) {
                unlockSecrets.clear()
                note("已关闭记住密码并清除已保存的密文")
            } else {
                note("已开启记住密码：下次解锁成功后保存")
            }
            row.subtitle.text = UnlockSecretSettings.stateText(checked)
        }
    }
    row.row.addView(toggle)
    return row.row to toggle
}

internal fun MainActivity.serverForm(existing: ServerBook.Entry?): MainActivity.ServerForm {
    val body = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        setPadding(dp(20), dp(8), dp(20), 0)
    }
    // 整条连接串也收：用户往往是把宿主打印的串整段贴进来。
    val name = labeledInput(body, "名称（可选）", "例如：生产 / 客户机房")
    val addr = labeledInput(body, "地址 host:端口", "例如 100.27.204.28:8443")
    // 新建 = 空串；编辑 = 那一条自己的值。**不许**回落到当前服务器：
    // 预填当前地址会让每次「添加」都按地址合并到同一条上（.217 上的「只显示一条 / 添加会覆盖」）。
    val initial = FormDefaults.server(existing)
    name.setText(initial.name)
    addr.setText(initial.addr)

    // pin 不在必经路径上：默认由「已保存 / 内置配置 / 首次连接确认」自动给。
    // 折叠的入口只给高安全场景（自己核过指纹、要显式钉住）。
    val advanced = CheckBox(this).apply {
        text = ServerPinPolicy.ADVANCED_LABEL
        setTextSize(TypedValue.COMPLEX_UNIT_PX, resources.getDimension(R.dimen.nyc_text_small))
        setTextColor(ui.color(R.color.nyc_text_muted))
        isChecked = false
    }
    body.addView(advanced)
    val pinBox = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
    val pin = labeledInput(pinBox, "服务端 pin（64 位十六进制）", "留空 = 未确认身份；下次连接会弹一次确认")
    pin.setText(initial.pin)
    pinBox.visibility = View.GONE
    body.addView(pinBox)
    advanced.setOnCheckedChangeListener { _, checked ->
        pinBox.visibility = if (checked) View.VISIBLE else View.GONE
    }
    val error = TextView(this).apply {
        textSize = 12f
        setTextColor(ui.color(R.color.nyc_danger))
        visibility = View.GONE
        setPadding(0, 0, 0, dp(8))
    }
    body.addView(error)
    if (existing != null) {
        // 身份从哪来要看得出：这条记录自带的 pin、内置配置给的、还是两者都没有（下次连接再确认）。
        val decision = ServerPinPolicy.decide(existing.pin, configPinFor(existing.addr))
        body.addView(TextView(this).apply {
            text = if (decision.identityKnown) {
                "身份状态：已固定服务端身份（来源：${decision.source.label}）"
            } else {
                "身份状态：${ServerPinPolicy.UNCONFIRMED_TEXT}（下次连接会弹一次确认）"
            }
            textSize = 12f
            setTextColor(ui.color(R.color.nyc_text_muted))
            setPadding(0, 0, 0, dp(8))
        })
    }
    return MainActivity.ServerForm(body, name, addr, advanced, pinBox, pin, error)
}

/**
 * 添加/编辑：三个字段就地校验，错误写在字段下面。
 *
 * 为什么按钮要自己接管（而不是用 `setPositiveButton` 的默认行为）：默认一点就关，
 * 用户得重新打开对话框、重敲 64 位 hex。格式错时对话框必须留着。
 */
internal fun MainActivity.showServerFormDialog(editAddr: String?) {
    val existing = editAddr?.let { serverBook.entry(it) }
    if (editAddr != null && existing == null) return
    val form = serverForm(existing)
    val dialog = AlertDialog.Builder(this)
        .setTitle(if (existing == null) "添加服务器" else "编辑服务器")
        .setView(ScrollView(this).apply { addView(form.body) })
        .setPositiveButton("保存", null)
        .setNegativeButton("取消", null)
        .create()
    dialog.show()
    dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener {
        val entry = readServerForm(form, existing)
        if (entry == null) return@setOnClickListener
        if (existing == null) {
            selectServer(
                ServerBook.upsert(serverBook, entry, System.currentTimeMillis()),
                persist = true,
            )
            clearIgnoredSuggestedIf(entry.addr)
            showServerNotice("已加入服务器列表：${entry.addr}")
        } else {
            editServer(existing.addr, entry)
        }
        dialog.dismiss()
    }
}

/**
 * 表单 → 一条记录；不合格时把原因写在表单里并返回 null。
 *
 * pin 的决定在 [ServerPinPolicy.pinOnSave]：高级收起时**不读**那个输入框（它可能是空字符串，
 * 而空字符串会被误解成「清掉身份」）；地址没变就保留原 pin，地址变了取新地址的内置配置。
 */
internal fun MainActivity.readServerForm(form: MainActivity.ServerForm, existing: ServerBook.Entry?): ServerBook.Entry? {
    val server = try {
        ConnectCode.parseServerText(form.addr.text.toString())
    } catch (e: ConnectCode.FormatException) {
        return formError(form, e.message ?: "服务器地址格式不对")
    }
    val advancedPin = if (form.advanced.isChecked) {
        try {
            PinHex.normalize(form.pin.text.toString())
        } catch (e: IllegalArgumentException) {
            return formError(form, e.message ?: "服务端 pin 必须是 64 位十六进制")
        }
    } else {
        null
    }
    val pin = ServerPinPolicy.pinOnSave(
        existingAddr = existing?.addr,
        existingPin = existing?.pin,
        typedAddr = server.addr,
        advancedOpen = form.advanced.isChecked,
        advancedPin = advancedPin,
        configPin = configPinFor(server.addr),
    )
    form.error.visibility = View.GONE
    return ServerBook.Entry(
        host = server.host,
        port = server.port,
        name = form.name.text.toString().trim().takeIf { it.isNotEmpty() },
        pin = pin,
    )
}

internal fun MainActivity.formError(form: MainActivity.ServerForm, message: String): ServerBook.Entry? {
    form.error.text = message
    form.error.visibility = View.VISIBLE
    return null
}

// ---------- 服务器身份（TOFU） ----------

