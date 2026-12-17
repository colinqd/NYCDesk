package com.nycdesk.app

import java.io.File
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

    private val mainActivity: String by lazy {
        val candidates = listOf(
            File("src/main/java/com/nycdesk/app/MainActivity.kt"),
            File("app/src/main/java/com/nycdesk/app/MainActivity.kt"),
        )
        (candidates.firstOrNull { it.isFile }
            ?: error(
                "找不到 MainActivity.kt（工作目录 ${File(".").absolutePath}）：" +
                    "这条断言不能静默跳过",
            )).readText()
    }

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

    private fun section(start: String, end: String): String {
        val from = mainActivity.indexOf(start)
        check(from >= 0) { "找不到源码段起点：$start" }
        val to = mainActivity.indexOf(end, from + start.length)
        check(to > from) { "找不到源码段终点：$end" }
        return mainActivity.substring(from, to)
    }

    @Test
    fun fileEntryLivesInFileSheetAndControlCardStaysDeleted() {
        // 用户 2026-12-16 明令：控制页那张「文件」卡整张删掉（不是隐藏——死代码必须清除），
        // 文件入口只剩「文件」面板（发送文件 / 文件管理）与独立文件管理页。
        assertFalse("控制页不许再构建文件卡", mainActivity.contains("buildControlFileCard()"))
        assertFalse("死代码簇必须清干净", mainActivity.contains("remoteEntryRow"))
        assertFalse("死代码簇必须清干净", mainActivity.contains("downloadRemoteFile"))
        assertFalse("死代码簇必须清干净", mainActivity.contains("browseHint"))

        val remoteSheet = section("private fun buildFileSheet()", "private fun refreshInfoPanel()")
        assertTrue("发送文件入口在文件面板", remoteSheet.contains("barButton(\"发送文件…\")"))
        assertTrue("文件管理入口在文件面板", remoteSheet.contains("barButton(\"文件管理…\")"))
        // 选完文件回到文件面板看进度：openFileSheet 就是文件面板本身，这条路径是合法的。
    }

    @Test
    fun cameraRecordingIsControlOnlyAndRemoteDesktopHasIndependentCaptureActions() {
        val cameraWindow = section("private fun buildCameraWindow()", "private fun cameraTitleBarPx()")
        assertTrue(cameraWindow.contains("toggleCameraRecording()"))
        val cameraVisibility = section("private fun applyCameraWindow()", "private val cameraWatchHandler")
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
}
