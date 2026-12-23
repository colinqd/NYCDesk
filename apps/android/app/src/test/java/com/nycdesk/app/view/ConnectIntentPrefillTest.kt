package com.nycdesk.app.view

import android.content.Context
import android.content.Intent
import androidx.test.core.app.ApplicationProvider
import com.nycdesk.app.connect.ConnectFormController
import com.nycdesk.app.connect.ConnectFormUi
import com.nycdesk.app.connect.ConnectPrefill
import com.nycdesk.app.net.ConnectCode
import com.nycdesk.app.net.DirectTargetBook
import com.nycdesk.app.net.ServerBook
import com.nycdesk.app.support.MainActivitySource
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import java.io.File

/**
 * 连接页 intent 预填的 debug/release 源集隔离（F-01）。
 *
 * 缺陷：导出的 MainActivity 在 release 里也无条件接受 `host/port/pin/auto_connect/...`
 * 这组 extras，任意应用可以把攻击者的 host+pin 写进服务器列表并自动连接。
 * 修法与 [com.nycdesk.app.net.DevTrust] 同一套：解析代码只存在于 `src/debug`，
 * `src/release` 的同名对象是空操作；生产二进制里根本没有这些解析路径。
 *
 * 为什么读源码：release 源集不进 `testDebugUnitTest` 的编译输入，而 `testReleaseUnitTest`
 * 不在 CI 车道上。这里守三件事（缺一条都可能变成假绿）：
 *   1. 主源集不含任何 `get*Extra` —— 否则 release 也会编进去；
 *   2. debug 源集真的解析这些 extras（正对照）；
 *   3. release 源集存在且是空操作、不含任何解析/列表写入代码。
 * 行为判据（debug 侧）用真 [ConnectFormController] + SharedPreferences 直接验证。
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34])
class ConnectIntentPrefillTest {

    private class FakeUi : ConnectFormUi {
        var prefill: ConnectPrefill? = null
        var defaultPortValue = 7812
        val notes = mutableListOf<String>()

        override fun onServerBookChanged() = Unit

        override fun onDirectBookChanged() = Unit

        override fun applyPrefill(prefill: ConnectPrefill) {
            this.prefill = prefill
        }

        override fun defaultPort(): Int = defaultPortValue

        override fun note(text: String) {
            notes += text
        }

        override fun directPinAddresses(): List<String> = emptyList()
    }

    private fun controller(): Triple<ConnectFormController, FakeUi, android.content.SharedPreferences> {
        val ctx = ApplicationProvider.getApplicationContext<Context>()
        val prefs = ctx.getSharedPreferences(
            "connect-prefill-test-${System.nanoTime()}",
            Context.MODE_PRIVATE,
        )
        val ui = FakeUi()
        return Triple(ConnectFormController(ui, prefs), ui, prefs)
    }

    @Test
    fun debugBuildPrefillsServerPinAndAutomationFlagsFromIntent() {
        val (form, ui, prefs) = controller()
        val pin = "ab".repeat(32)
        val sessionPin = "cd".repeat(32)
        val intent = Intent().apply {
            putExtra("host", "attacker.example")
            putExtra("port", 9999)
            putExtra("pin", pin)
            putExtra("session_pin", sessionPin)
            putExtra("code", "ABCD-1234")
            putExtra("srp_code", "ABCD-1234")
            putExtra("auto_connect", true)
            putExtra("diag_gesture", true)
        }

        form.prefillFromIntent(intent)

        val selected = form.serverBook.selectedServer()
        assertNotNull("debug 源集必须把 intent 的服务器写进列表并选中", selected)
        assertEquals("attacker.example", selected!!.host)
        assertEquals(9999, selected.port)
        assertEquals(pin, selected.pin)

        val persisted = ServerBook.decode(
            prefs.getString(ConnectFormController.KEY_SERVER_BOOK, null),
            0L,
        ).selectedServer()
        assertEquals("服务器与 pin 必须落盘（与界面选中一致）", selected.addr, persisted?.addr)
        assertEquals(pin, persisted?.pin)

        val prefill = ui.prefill
        assertNotNull("applyPrefill 必须被调用", prefill)
        assertEquals("ABCD-1234", prefill!!.connectText)
        assertEquals(sessionPin, prefill.sessionPin)
        assertEquals("ABCD-1234", prefill.srpCode)
        assertTrue("auto_connect 是显式 extra 才生效", prefill.autoConnect)
        assertTrue("diag_gesture 随 extras 传入", prefill.diagGesture)
    }

    @Test
    fun debugBuildSelectsDirectTargetFromIntent() {
        val (form, ui, prefs) = controller()
        val intent = Intent().apply {
            putExtra("direct_host", "192.168.1.10")
            putExtra("direct_port", 7820)
            putExtra("direct_code", "ABCD-2345")
            putExtra("auto_connect", true)
        }

        form.prefillFromIntent(intent)

        val target = form.directBook.selectedTarget()
        assertNotNull("debug 源集必须把 intent 的直连目标写进列表并选中", target)
        assertEquals("192.168.1.10", target!!.host)
        assertEquals(7820, target.port)
        val persisted = DirectTargetBook.decode(
            prefs.getString(ConnectFormController.KEY_DIRECT_TARGETS, null),
            0L,
        ).selectedTarget()
        assertEquals(target.addr, persisted?.addr)

        val prefill = ui.prefill!!
        assertTrue("直连目标必须切到直连页", prefill.modeDirect)
        assertEquals("ABCD-2345", prefill.directCode)
        assertTrue(prefill.autoConnect)
    }

    @Test
    fun debugBuildParsesConnectStringWithServer() {
        val (form, ui, _) = controller()
        val intent = Intent().apply {
            putExtra("connect", "ABCD-1234@signal.example:8443")
        }

        form.prefillFromIntent(intent)

        val selected = form.serverBook.selectedServer()
        assertNotNull("连接串里的服务器必须写进列表并选中", selected)
        assertEquals("signal.example", selected!!.host)
        assertEquals(8443, selected.port)
        assertEquals(
            "字段里只留规范化后的码",
            ConnectCode.normalize("ABCD-1234"),
            ui.prefill?.connectText,
        )
    }

    @Test
    fun releaseSourceSetContainsNoIntentPrefillParsing() {
        val controller = MainActivitySource.textOf("connect/ConnectFormController.kt")
        for (accessor in listOf("getStringExtra", "getBooleanExtra", "getIntExtra")) {
            assertFalse(
                "主源集不许直接读 intent extras（否则 release 也会带上）：$accessor",
                controller.contains(accessor),
            )
        }
        assertTrue(
            "主源集必须委托给源集隔离的 IntentPrefill",
            controller.contains("IntentPrefill.apply(this, intent)"),
        )

        val debug = sourceText("src/debug/java/com/nycdesk/app/connect/IntentPrefill.kt")
        val release = sourceText("src/release/java/com/nycdesk/app/connect/IntentPrefill.kt")

        // 正对照：debug 那份真的在解析（否则「release 没有」可能只是两份都没写）。
        assertTrue("debug 必须解析 host extra", debug.contains("getStringExtra(\"host\")"))
        assertTrue("debug 必须解析 pin extra", debug.contains("getStringExtra(\"pin\")"))
        assertTrue("debug 必须处理 auto_connect", debug.contains("getBooleanExtra(\"auto_connect\""))

        for (token in listOf(
            "getStringExtra",
            "getBooleanExtra",
            "getIntExtra",
            "ConnectPrefill(",
            "ServerBook",
            "DirectTargetBook",
            "selectServer",
            "selectDirectTarget",
        )) {
            assertFalse("release 源集不许出现 intent 解析/写入：$token", release.contains(token))
        }
        assertTrue("release 的同名入口必须是空操作", release.contains("= Unit"))
    }

    private fun sourceText(relativeToApp: String): String {
        val candidates = listOf(File(relativeToApp), File("app/$relativeToApp"))
        val file = candidates.firstOrNull { it.isFile }
            ?: error(
                "找不到 $relativeToApp（工作目录 ${File(".").absolutePath}）：" +
                    "这条断言不能静默跳过",
            )
        return file.readText()
    }
}
