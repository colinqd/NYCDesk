package com.nycdesk.app

import com.nycdesk.app.support.MainActivitySource
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 「连接方式」必须**跨 Activity 重建**保住用户的选择（2026-12-22 现场缺陷）。
 *
 * # 缺陷
 *
 * 328 用 `am start … --es mode direct --es direct_host …` 起的 App，切回信令后一重建（旋转 /
 * 深色模式 / 后台被回收后回来）又跳回直连，用户报的是「点『信令服务器』标签没反应」。
 * 根因是 `onCreate` 无条件跑 `prefillFromIntent`：重建时 intent 还是启动那一份，于是那份
 * `--es mode direct` 被**再预填一次**，把用户刚切到的模式按回去。同一个洞还管着
 * `autoConnect` —— 带 `--ez auto_connect true` 起的 App 每次重建都会再发起一次连接。
 *
 * # 为什么读源码
 *
 * 这条缺陷在 `onCreate` 的**时机**上，行为判据要建真 `MainActivity`。实测 Robolectric 能建，
 * 但**不能进套件**：`HostEngine.get()` 是进程级单例，它把沙箱类加载器一直吊着，实测会让
 * **18 条无关的 TLS 用例变红**（期望 `SignatureException` 实际 `CertificateException`、
 * ALPN 读成空、SRP 被对端关掉）—— 与 CREW 里「测试里的线程池必须收」是同一族问题，
 * 只是这次漏的是单例而不是线程池。所以行为证据留在报告里，套件里守的是**接线**：
 * 预填必须在 `savedInstanceState == null` 里，重建必须从实例状态恢复。
 *
 * 路径找不到时**直接失败**，不 skip（同 `ControllerPageTest` 的口径）。
 */
class ModeSwitchWiringTest {

    private val mainActivity: String = MainActivitySource.text

    @Test
    fun intentPrefillOnlyRunsOnFreshCreate() {
        val onCreate = section("override fun onCreate(", "override fun onSaveInstanceState(")
        val guard = onCreate.indexOf("if (savedInstanceState == null) {")
        assertTrue("onCreate 里必须有「只在首次创建时预填」的分支", guard >= 0)
        val prefill = onCreate.indexOf("prefillFromIntent(intent)")
        assertTrue("预填调用必须还在", prefill > guard)
        // 预填必须落在那个分支里：从 guard 到 else 之间。
        val elseAt = onCreate.indexOf("} else {", guard)
        assertTrue("guard 后面必须有 else 分支（重建时恢复用户的选择）", elseAt > guard)
        assertTrue(
            "prefillFromIntent 必须落在 savedInstanceState == null 分支内，否则重建会再预填一次",
            prefill in (guard + 1) until elseAt,
        )
        assertTrue(
            "重建分支必须恢复主控页的连接方式",
            onCreate.substring(elseAt).contains("ConnectScreen.modeFrom(savedInstanceState.getString(STATE_MODE)"),
        )
        assertTrue(
            "重建分支必须恢复被控页的连接方式",
            onCreate.substring(elseAt).contains("STATE_CONTROLLED_MODE"),
        )
    }

    @Test
    fun bothModesAreSavedForRecreate() {
        val save = section("override fun onSaveInstanceState(", "private fun loadEndpoint(")
        assertTrue("必须把主控页的连接方式写进实例状态", save.contains("putString(STATE_MODE, selectedMode.name)"))
        assertTrue(
            "必须把被控页的连接方式写进实例状态",
            save.contains("putString(STATE_CONTROLLED_MODE, controlledMode.name)"),
        )
        // 「没有坏东西」的断言要配「好东西存在」：两个 key 真的声明了。
        assertTrue("STATE_MODE 必须有声明", mainActivity.contains("const val STATE_MODE = "))
        assertTrue(
            "STATE_CONTROLLED_MODE 必须有声明",
            mainActivity.contains("const val STATE_CONTROLLED_MODE = "),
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
    fun modeChipIsWiredToSwitchMode() {
        // 标签不是纯展示：分段控件的回调必须进 switchMode（用户点的就是它）。
        val card = section("val modeCard = ui.card(\"连接方式\")", "modeTagline = ui.hint")
        assertTrue(
            "「直连 / 信令服务器」两段必须接到 switchMode",
            card.contains("switchMode(if (index == 0) ConnectScreen.Mode.DIRECT else ConnectScreen.Mode.SIGNALING)"),
        )
        assertFalse(
            "不许把分段控件换成不可点的展示（那正是用户报的「点了没反应」）",
            card.contains("isClickable = false"),
        )
    }
}
