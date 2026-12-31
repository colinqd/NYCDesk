package com.nycdesk.app

import com.nycdesk.app.support.MainActivitySource
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 被控端启动失败原因（NYCD-497）的接线守卫：JVM 单测建不出真 MainActivity，灯的词/原因/清失败
 * 的纯逻辑由 [com.nycdesk.app.net.host.HostUiControllerTest] 钉住，这里守页面接线：
 * 红灯旁那一行读 `HostTexts.lampReason(snapshot)`，且用户改端口/配对码/连接方式会清掉旧失败。
 */
class ControlledLampReasonWiringTest {

    private val pages = MainActivitySource.textOf("MainActivityPages.kt")

    @Test
    fun `红灯旁有一行原因且只占一行`() {
        val row = MainActivitySource.sectionIn(
            pages,
            "internal fun MainActivity.controlledLampRow()",
            "/** 灯的四种颜色",
        )
        assertTrue("灯行必须建出原因控件", row.contains("controlledLampReason = ui.text("))
        assertTrue("原因只占一行", row.contains("maxLines = 1"))
        assertTrue("超出一行时省略而不是撑破灯行", row.contains("ellipsize = TextUtils.TruncateAt.END"))
        assertTrue("初始不占位置", row.contains("visibility = View.GONE"))
        assertTrue("原因控件要加进灯行", row.contains("controlledLampReason,"))
    }

    @Test
    fun `启动失败时灯旁显示 snapshot failure 并在非失败态隐藏`() {
        val render = MainActivitySource.sectionIn(
            pages,
            "internal fun MainActivity.renderControlled()",
            "internal fun MainActivity.signalingStartBlock(",
        )
        assertTrue("灯的判据必须与灯的词同源", render.contains("val failed = HostTexts.lampFailed(snapshot)"))
        assertTrue("灯的词读 lampLabel", render.contains("controlledLampLabel.text = HostTexts.lampLabel(snapshot)"))
        assertTrue("灯旁原因读 lampReason", render.contains("val failure = HostTexts.lampReason(snapshot)"))
        assertTrue("原因写进灯旁控件", render.contains("controlledLampReason.text = failure.orEmpty()"))
        assertTrue(
            "没有原因时隐藏原因控件",
            render.contains("controlledLampReason.visibility = if (failure == null) View.GONE else View.VISIBLE"),
        )
    }

    @Test
    fun `用户改端口、配对码或连接方式会清掉旧失败态`() {
        val portField = MainActivitySource.sectionIn(
            pages,
            "controlledPortInput = ui.field(",
            "controlledDirectGroup.addView(ui.label(HostTexts.FINGERPRINT_LABEL))",
        )
        val codeField = MainActivitySource.sectionIn(
            pages,
            "controlledPairCodeInput = ui.field(",
            "controlledStartButton = ui.button(",
        )
        assertTrue("端口输入监听走编辑入口", portField.contains("AfterTextChanged { onControlledInputEdited() }"))
        assertTrue("配对码输入监听走编辑入口", codeField.contains("AfterTextChanged { onControlledInputEdited() }"))
        val edited = MainActivitySource.sectionIn(
            pages,
            "internal fun MainActivity.onControlledInputEdited()",
            "internal fun MainActivity.setControlledPairCodeText(",
        )
        assertTrue("用户编辑必须清掉旧失败", edited.contains("if (!suppressControlledEditClear) hostEngine.clearFailure()"))
        assertTrue("清完仍要重画被控页", edited.contains("renderControlled()"))
        val segmented = MainActivitySource.sectionIn(
            pages,
            "controlledSegmented = ui.segmented(",
            "modeCard.body.addView(controlledSegmented",
        )
        assertTrue("切换连接方式也清掉旧失败", segmented.contains("hostEngine.clearFailure()"))
    }

    @Test
    fun `程序换配对码不清掉刚留下的失败原因`() {
        val setter = MainActivitySource.sectionIn(
            pages,
            "internal fun MainActivity.setControlledPairCodeText(",
            "internal fun MainActivity.onControlledPrimary()",
        )
        assertTrue("程序写码前置位抑制标记", setter.contains("suppressControlledEditClear = true"))
        assertTrue("程序写码后复位抑制标记", setter.contains("suppressControlledEditClear = false"))
        val render = MainActivitySource.sectionIn(
            pages,
            "internal fun MainActivity.renderControlled()",
            "internal fun MainActivity.signalingStartBlock(",
        )
        assertFalse("renderControlled 不许直接 setText 绕过抑制", render.contains("controlledPairCodeInput.setText("))
        assertTrue("换码走受控 setter", render.contains("setControlledPairCodeText(HostPairCode.generate())"))
        assertTrue("锁定当前码走受控 setter", render.contains("setControlledPairCodeText(active)"))
    }
}
