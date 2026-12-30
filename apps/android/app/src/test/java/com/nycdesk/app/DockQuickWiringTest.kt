package com.nycdesk.app

import com.nycdesk.app.support.MainActivitySource
import org.junit.Assert.*
import org.junit.Test

/**
 * 第二行快捷动作的接线断言（NYCD-486；JVM 单测建不出真 MainActivity，只能读源码形状）。
 *
 * 钉四件事：点击与抽屉共用同一分发、状态刷新同时落到抽屉行与第二行、折叠状态默认展开且落盘、
 * 底栏与折叠钮一起进 stage（z 序在面板之上、断线浮层之下）。
 */
class DockQuickWiringTest {

    private val dock = MainActivitySource.textOf("MainActivityDock.kt")
    private val pages = MainActivitySource.textOf("MainActivityPages.kt")
    private val constants = MainActivitySource.textOf("MainActivityConstants.kt")

    private fun section(start: String, end: String): String =
        MainActivitySource.sectionIn(dock, start, end)

    @Test
    fun quickRowClickUsesTheSameDrawerDispatch() {
        val tile = section("internal fun MainActivity.buildDockQuickTile(", "class QuickDockTile(")
        assertTrue(
            "第二行快捷动作点击必须走抽屉同一分发 onDrawerRowTapped(action.id)",
            tile.contains("onDrawerRowTapped(action.id)"),
        )
        assertFalse("不许为快捷动作另写第二套动作分发", tile.contains("when (action.id)"))
    }

    @Test
    fun stateSettersReachBothDrawerRowAndQuickTile() {
        val value = section(
            "internal fun MainActivity.setDockRowValue(",
            "internal fun MainActivity.setDockRowEnabled(",
        )
        assertTrue("抽屉行值要更新", value.contains("dockRowValues[id]?.text = value"))
        assertTrue("第二行小字也要更新", value.contains("dockQuickValues[id]?.text = value"))
        val desc = section(
            "internal fun MainActivity.setDockRowContentDescription(",
            "internal fun MainActivity.buildDetailSheet(",
        )
        assertTrue("第二行读屏描述也要更新", desc.contains("dockQuickTiles[id]?.contentDescription = text"))
    }

    @Test
    fun updateDockStatesRefreshesQuickHighlights() {
        val update = section(
            "internal fun MainActivity.updateDockStates(",
            "internal fun MainActivity.setSlotActive(",
        )
        assertTrue("updateDockStates 必须刷新第二行高亮", update.contains("refreshQuickStates()"))
        val quick = section(
            "internal fun MainActivity.refreshQuickStates(",
            "internal fun MainActivity.currentZoomLabel(",
        )
        assertTrue("高亮由纯函数 quickActionActive 推", quick.contains("SessionDock.quickActionActive("))
    }

    @Test
    fun foldStateDefaultsExpandedAndPersistsInPrefs() {
        assertTrue(constants.contains("KEY_DOCK_QUICK_EXPANDED"))
        val toggle = section(
            "internal fun MainActivity.toggleDockQuickRow(",
            "internal fun MainActivity.applyDockQuickExpanded(",
        )
        assertTrue("折叠状态要落盘", toggle.contains("putBoolean(KEY_DOCK_QUICK_EXPANDED"))
        val build = section(
            "internal fun MainActivity.buildDock(",
            "internal fun MainActivity.rebuildDockSlots(",
        )
        assertTrue("建底栏时从 prefs 读回", build.contains("loadDockQuickFold()"))
        assertTrue("底栏要进 stage", build.contains("stage.addView(bar)"))
        assertTrue("折叠钮要进 stage（在底栏之上）", build.contains("stage.addView(collapse)"))
        assertTrue("buildDock 由会话页调用", pages.contains("buildDock()"))
    }
}
