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
    fun fileEntryLivesInFileSheetAndControlCardStaysDeleted() {
        // 用户 2026-12-16 明令：控制页那张「文件」卡整张删掉（不是隐藏——死代码必须清除），
        // 文件入口只剩「文件」面板（发送文件 / 文件管理）与独立文件管理页。
        assertFalse("控制页不许再构建文件卡", mainActivity.contains("buildControlFileCard()"))
        assertFalse("死代码簇必须清干净", mainActivity.contains("remoteEntryRow"))
        assertFalse("死代码簇必须清干净", mainActivity.contains("downloadRemoteFile"))
        assertFalse("死代码簇必须清干净", mainActivity.contains("browseHint"))

        // R-16 第 1 步：面板本体搬进 files/FilePaneController.kt，断言内容不变、读的文件换人。
        val remoteSheet = sectionIn(filePane, "fun buildSheet()", "fun render(")
        // 2026-12-22：四个按钮的 layoutParams 是同一段 4 行代码，抽成了 fullWidthButton ——
        // 断言跟着换成新写法，强度不变（仍然是「这个入口在 buildSheet 里，而且是个按钮」）。
        assertTrue("发送文件入口在文件面板", remoteSheet.contains("fullWidthButton(\"发送文件…\""))
        assertTrue("文件管理入口在文件面板", remoteSheet.contains("fullWidthButton(\"文件管理…\""))
        // 选完文件回到文件面板看进度：openFileSheet 就是文件面板本身，这条路径是合法的。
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
     * 「文件」行的第二个按钮必须真的接到 `filePane.openSheet()` 上。
     *
     * 为什么读源码：这个按钮建在 `MainActivity` 里，而 JVM 单测建不出 Activity
     * （CREW：套件里不能建真 `MainActivity`，会毒 18 条无关 TLS 用例）。
     *
     * 判据是**接线**而不是"有个按钮"：只断言标签存在，会被"按钮建了但 onClick 是空的"
     * 满足 —— 那正是 2026-12-22 之前的状态（面板存在、没有任何入口）。
     */
    @Test
    fun fileRowHasAPanelButtonWiredToOpenSheet() {
        assertTrue(
            "控制页「文件」行必须建第二个动作按钮",
            mainActivity.contains("ControlPageText.FILE_PANEL_LABEL"),
        )
        assertTrue(
            "那个按钮必须真的打开文件面板（不是只建了个按钮）",
            mainActivity.contains("filePane.openSheet()"),
        )
        // 文件面板是画面页上的浮层（按底栏定位，底栏只在画面页存在）。不先进画面，
        // 面板会开在控制页底下 —— 2026-12-23 真机实测：overlay open=file 打了，屏幕上没东西。
        // 断言用「段」而不是跨行字面量：源码是 CRLF，写死换行符的断言会随编辑器换行风格变红。
        val panelAction = sectionIn(
            mainActivity,
            "ui.action(ControlPageText.FILE_PANEL_LABEL)",
            "}.apply {",
        )
        val pictureAt = panelAction.indexOf("enterPictureUi()")
        val sheetAt = panelAction.indexOf("filePane.openSheet()")
        assertTrue("从控制页开面板必须先切到画面页，否则面板被控制页盖住", pictureAt >= 0)
        assertTrue("切页之后必须真的打开面板", sheetAt > pictureAt)
        assertTrue(
            "读屏文案要一起给，否则读屏用户听到的是两个「按钮」",
            mainActivity.contains("ControlPageText.filePanelDescription()"),
        )
    }

    /**
     * 文件面板里必须有「粘贴远端剪贴板」，且接到 host 上。
     *
     * 这条钉的是缺陷一的界面那一半：`ClipboardChannel.requestRemote` 有了、但没有任何
     * 按钮调它，等于还是拿不到内容。判据是**按钮 + 接线**两样都在。
     */
    @Test
    fun filePaneHasAPasteRemoteClipboardButtonWiredToTheHost() {
        assertTrue(
            "文件面板必须有「粘贴远端剪贴板」按钮",
            filePane.contains("粘贴远端剪贴板"),
        )
        assertTrue(
            "按钮必须接到 onPasteRemote()，不是空 onClick",
            filePane.contains("onPasteRemote()"),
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
}
