package com.nycdesk.app

import com.nycdesk.app.support.MainActivitySource
import org.junit.Assert.*
import org.junit.Test

/**
 * 主控页上「删掉的东西」必须真的不在了（NYCD-186 简化批次）。
 *
 * 为什么是读源码：这三处删除都发生在 **View 层**（一个输入框、一张卡、一段设置），
 * JVM 单测建不出 Activity（没有 instrumentation、也不许为此加依赖）。所以这里断言的是
 * 「界面代码里再也没有那些控件」，并且**同时**断言替代物在（只有「没有坏东西」的断言，
 * 一个把整页删空的版本也能通过）。
 *
 * 路径找不到时**直接失败**，不 skip：一条永远绿的断言等于没有断言。
 */
class ControllerPageTest {

    private val mainActivity: String = MainActivitySource.text

    /** 文件面板本体（R-16 第 1 步搬进 files/）：入口与行渲染的断言读它。 */
    private val filePane: String = MainActivitySource.textOf("files/FilePaneController.kt")

    /** 摄像头浮窗（NYCD-371 拆出 MainActivity 的 partial）：浮窗构建与显隐断言读它。 */
    private val camera: String = MainActivitySource.textOf("MainActivityCamera.kt")

    /** 会话控制/解锁/提示（NYCD-371 拆出 MainActivity 的 partial）：解锁提示断言读它。 */
    private val session: String = MainActivitySource.textOf("MainActivitySession.kt")

    @Test
    fun directConnectHasNoAddressOrPortInputsLeft() {
        // 被控端「已保存」下拉下面的那两个框删了：连接目标只来自下拉选中项。
        assertFalse(
            "直连不该再有地址输入框（当前目标来自 directBook.selectedTarget()）",
            mainActivity.contains("directHostInput"),
        )
        assertFalse(
            "直连不该再有端口输入框（端口跟着选中的那台走）",
            mainActivity.contains("directPortInput"),
        )
        // 好东西在：真正连的是下拉选中的那台。
        assertTrue(
            "直连的目标准备必须来自下拉选中项",
            mainActivity.contains("directBook.selectedTarget()?.asTarget()"),
        )
        // 灰按钮要说得出为什么（没选中时）。
        assertTrue(
            "没选中被控端时，「连接」必须灰掉并写清理由",
            mainActivity.contains("DirectTargetListModel.NEED_SELECTED"),
        )
    }

    private fun sectionIn(text: String, start: String, end: String): String =
        MainActivitySource.sectionIn(text, start, end)

    @Test
    fun fileEntryLivesInTransferSectionAndControlCardStaysDeleted() {
        // 用户 2026-12-16 明令：控制页那张「文件」卡整张删掉（不是隐藏——死代码必须清除）。
        assertFalse("控制页不许再构建文件卡", mainActivity.contains("buildControlFileCard()"))
        assertFalse("死代码簇必须清干净", mainActivity.contains("remoteEntryRow"))
        assertFalse("死代码簇必须清干净", mainActivity.contains("downloadRemoteFile"))
        assertFalse("死代码簇必须清干净", mainActivity.contains("browseHint"))

        // 2026-12-31（NYCD-494）：文件浮层并入全屏文件管理页的「传输」区，不再有独立浮层。
        val section = sectionIn(filePane, "fun transferSection()", "fun renderFileChannel(")
        assertTrue("传输区必须有标题「传输」", section.contains("\"传输\""))
        assertTrue("粘贴远端剪贴板在传输区里", section.contains("\"粘贴远端剪贴板\""))
        assertTrue(
            "两行状态各占一个 TextView（文件通道 + 远端剪贴板）",
            section.contains("channelNote =") && section.contains("clipboardNote ="),
        )
        val page = MainActivitySource.textOf("files/FileManagerPageController.kt")
        assertTrue(
            "传输区由文件管理页挂进页面",
            page.contains("transferSection()") && page.contains("transferView = transfer"),
        )
        assertTrue(
            "文件管理页有挂载传输区的位置",
            MainActivitySource.textOf("view/FileManagerView.kt").contains("transferView?.let"),
        )
    }

    @Test
    fun cameraRecordingIsControlOnlyAndRemoteDesktopHasIndependentCaptureActions() {
        val cameraWindow = sectionIn(camera, "internal fun MainActivity.buildCameraWindow(", "internal fun MainActivity.cameraTitleBarPx(")
        assertTrue(cameraWindow.contains("toggleCameraRecording()"))
        val cameraVisibility = sectionIn(camera, "internal fun MainActivity.applyCameraWindow(", "internal fun MainActivity.launchCameraDecoder(")
        assertTrue("摄像头浮窗显隐必须由开关状态驱动", cameraVisibility.contains("cameraWindow.visibility = if (on) View.VISIBLE else View.GONE"))

        // 80a0 起：桌面截图 / 录屏挂在 7 槽底栏上（截图 / 录像两枚），不再是有名字的独立按钮。
        assertTrue("录屏动作必须挂在底栏录像槽", mainActivity.contains("SessionDock.RECORD -> toggleScreenRecording()"))
        assertTrue("截图动作必须挂在底栏截图槽", mainActivity.contains("SessionDock.SCREENSHOT -> captureRemoteScreenshot()"))
    }

    @Test
    fun theDetailCardIsGoneAndItsDiagnosticsMovedIntoTheConnectLog() {
        // 「详情（pin、端点与诊断）」整张卡删了：pin 状态在下拉行、会话 pin 在设置页、
        // 连的是谁在连接历史、失败原因在连接日志。
        assertFalse(
            "主控页不该再有「详情」卡（卡是 ui.collapsible 建出来的）",
            mainActivity.contains("ui.collapsible(\"详情"),
        )
        assertFalse("折叠容器的字段没了", mainActivity.contains("advancedBox"))
        assertFalse("展开状态不再持久化", mainActivity.contains("KEY_ADVANCED_OPEN"))
        assertFalse("「记住几台 + 上次失败」那两行由日志接手", mainActivity.contains("renderDirectIdentityInfo"))
        // 好东西在：卡里独有的两条诊断改成写进连接日志。
        assertTrue(
            "直连失败的技术细节必须进日志（用户手上没有 logcat）",
            mainActivity.contains("note(\"直连失败详情："),
        )
        assertTrue(
            "端点来源与本次身份必须在连接开始时进日志",
            mainActivity.contains("note(\"端点："),
        )
        // 界面预览（模拟）是联调入口，不是重复内容：它只是搬到了设置页的诊断下面。
        assertTrue(
            "界面预览（模拟）必须还有入口（搬到了设置 → 诊断），不能连能力一起删掉",
            mainActivity.contains("ui.action(\"界面预览\")"),
        )
    }

    /**
     * 解锁流程的提示必须落在**控制页**上，不能落在连接页。
     *
     * 2026-12-22 现场：空口令点「解锁」，输入框对话框关掉了，屏幕上一个字都没有 ——
     * 因为提示写进了连接页的 `errorText`，而解锁入口在控制页的 dock 上。用户看到的是
     * 「点了没反应」，不是「缺什么」。
     *
     * 断言两半：「坏东西不在」（解锁流程不再用 showError）+「好东西在」
     * （showSessionNotice 自己起一个对话框，不挂在任何页面上）。
     */
    @Test
    fun unlockNoticesLandOnTheControlPageNotTheConnectPage() {
        val notice = sectionIn(
            session,
            "internal fun MainActivity.showSessionNotice(",
            "internal fun MainActivity.buildControlStatusCard(",
        )
        assertTrue(
            "会话页提示必须自己起一个对话框（不挂在任何页面上，页面切走也不会跟着消失）",
            notice.contains("AlertDialog.Builder(this)"),
        )
        assertFalse("会话页提示不许写连接页那一行 errorText", notice.contains("errorText"))

        val unlock = sectionIn(
            session,
            "internal fun MainActivity.onUnlockTapped(",
            "internal fun MainActivity.sendUnlockAttempt(",
        )
        assertTrue(
            "空口令必须说清缺什么，并且走会话页提示",
            unlock.contains("还没有记住密码") && unlock.contains("showSessionNotice("),
        )
        assertFalse("解锁流程不许再写连接页的 errorText", unlock.contains("showError("))
    }

    /**
     * 「文件」行只留整行点击进文件管理页；【打开】【面板】两枚按钮与浮层一起删掉（NYCD-494）。
     *
     * 为什么读源码：文件行建在 `MainActivity` 里，而 JVM 单测建不出 Activity
     * （CREW：套件里不能建真 `MainActivity`，会毒 18 条无关 TLS 用例）。
     *
     * 判据分两半：坏东西不在（按钮常量、浮层入口、浮层本体、overlay.file、底栏 FILE 残留），
     * 好东西在（整行点击 → openFiles + 打开文件管理页，且行里没有按钮分支）。
     */
    @Test
    fun fileRowHasNoSecondEntryAndWholeRowOpensFileManager() {
        assertFalse("文件行不许再建「打开」按钮", mainActivity.contains("FILE_ACTION_LABEL"))
        assertFalse("文件行不许再建「面板」按钮", mainActivity.contains("FILE_PANEL_LABEL"))
        assertFalse("文件浮层入口已删除", mainActivity.contains("filePane.openSheet()"))
        assertFalse("文件浮层本体已删除", filePane.contains("fun buildSheet("))
        assertFalse(
            "文件浮层不再进 SessionOverlay",
            MainActivitySource.textOf("session/state/SessionOverlay.kt").contains("val file: Boolean"),
        )
        assertFalse(
            "底栏不再有 FILE 槽位残留",
            MainActivitySource.textOf("view/SessionDock.kt").contains("const val FILE ="),
        )
        val tap = sectionIn(mainActivity, "ControlLane.FILE -> run {", "Log.i(")
        assertTrue("整行点击必须打开文件管理页", tap.contains("openFileManager()"))
        assertTrue("整行点击走 openFiles（唯一入口，不是 toggle）", tap.contains("sessionControl.openFiles(controlLink)"))
        assertFalse("整行点击不许再调 toggleFiles", tap.contains("toggleFiles"))
        assertTrue("整行本身接点击", mainActivity.contains("row.setOnClickListener { onControlLaneTapped(lane) }"))
        val row = sectionIn(
            mainActivity,
            "internal fun MainActivity.buildControlLaneRow(",
            "row.setOnClickListener",
        )
        assertFalse("文件行右侧不再放任何按钮", row.contains("ui.action("))
        assertTrue("只有非文件行才建开关", row.contains("if (lane != ControlLane.FILE)"))
        assertTrue("读屏文案仍要说清点它去哪", mainActivity.contains("ControlPageText.fileActionDescription()"))
    }

    /**
     * 文件面板里必须有「粘贴远端剪贴板」，且接到 host 上（NYCD-494 起画在文件管理页的传输区里）。
     *
     * 这条钉的是缺陷一的界面那一半：`ClipboardChannel.requestRemote` 有了、但没有任何
     * 按钮调它，等于还是拿不到内容。判据是**按钮 + 接线**两样都在。
     */
    @Test
    fun filePaneHasAPasteRemoteClipboardButtonWiredToTheHost() {
        val section = sectionIn(filePane, "fun transferSection()", "fun renderFileChannel(")
        assertTrue(
            "传输区必须有「粘贴远端剪贴板」按钮",
            section.contains("粘贴远端剪贴板"),
        )
        assertTrue(
            "按钮必须接到 onPasteRemote()，不是空 onClick",
            section.contains("onPasteRemote()"),
        )
        assertTrue(
            "FilePaneController 必须收下这个动作，否则接线编译不过",
            filePane.contains("private val onPasteRemote: () -> Unit"),
        )
        assertTrue(
            "Activity 必须真的把 pasteRemoteClipboard 传进去（不是传个空 lambda）",
            mainActivity.contains("pasteRemoteClipboard()"),
        )
    }

    /**
     * 两处顺修（NYCD-494）：
     *  1. 文件页点「发送文件」后进度开在 GONE 浮层 —— 现在发送入口不再先关页，选完文件由
     *     `startSend` 保证文件管理页处于打开态，进度画在页面的「传输」区里；
     *  2. 会话结束不关文件管理页 —— 主动断开与断线都走 `closeSessionResources`，必须把它收掉。
     */
    @Test
    fun sendingFromFilePageKeepsProgressInThePageAndSessionEndClosesIt() {
        val startSend = sectionIn(filePane, "fun startSend(", "fun transferSection()")
        assertTrue("startSend 必须先保证文件管理页打开（进度画在页内传输区）", startSend.contains("onOpenManager()"))
        assertFalse("startSend 不许再走已删除的浮层", startSend.contains("openSheet()"))
        val pageLambda = sectionIn(mainActivity, "internal val fileManagerPage: FileManagerPageController by lazy {", "\n    }")
        assertTrue("页内「发送文件」只开选择器", pageLambda.contains("filePane.pickForSend()"))
        assertFalse("选文件前不再关掉文件页（否则进度无处可看）", pageLambda.contains("closeManager()"))
        val close = sectionIn(
            session,
            "internal fun MainActivity.closeSessionResources()",
            "internal fun MainActivity.sessionDropped(",
        )
        assertTrue("会话结束必须关文件管理页", close.contains("fileManagerPage.closeManager()"))
    }
}
