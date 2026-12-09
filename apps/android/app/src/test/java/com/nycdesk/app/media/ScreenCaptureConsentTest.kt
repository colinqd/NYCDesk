package com.nycdesk.app.media

import org.junit.Assert.assertEquals
import org.junit.Assert.assertSame
import org.junit.Test

/**
 * [ConsentPlan] 的判据：**API 34+ 必须请求默认显示器整屏，API 33 不许碰那个配置**。
 *
 * 为什么用泛型假件而不是真 `MediaProjectionManager`：它在 JVM 上造不出来（无公开构造）。
 * 判据仍然钉在真实现上——这里驱动的是 [ConsentPlan] 本身，不是复写一份判断表。
 */
class ScreenCaptureConsentTest {

    private class FakeConfig

    private class FakeIntent(val tag: String)

    private fun plan(
        sdkInt: Int,
        config: () -> FakeConfig?,
        withConfig: (FakeConfig) -> FakeIntent?,
        plain: () -> FakeIntent,
    ) = ConsentPlan(sdkInt, config, withConfig, plain)

    @Test
    fun api34AsksForTheDefaultDisplayConfig() {
        val config = FakeConfig()
        var used: FakeConfig? = null
        val whole = FakeIntent("whole")
        val built = plan(
            sdkInt = 34,
            config = { config },
            withConfig = { c ->
                used = c
                whole
            },
            plain = { throw AssertionError("API 34 拿到默认显示器配置时不许弹带「单个应用」的对话框") },
        ).build()

        // 这一条就是「带 MediaProjectionConfig」：配置对象确实流进了 createScreenCaptureIntent(config)。
        assertSame(config, used)
        assertSame(whole, built.intent)
        assertEquals(CaptureScope.WholeScreen, built.scope)
    }

    @Test
    fun api33NeverTouchesTheConfigOrItsFactory() {
        val plain = FakeIntent("plain")
        val built = plan(
            sdkInt = 33,
            config = { throw AssertionError("API 33 没有 MediaProjectionConfig，工厂都不许调") },
            withConfig = { throw AssertionError("API 33 没有带 config 的重载") },
            plain = { plain },
        ).build()

        assertSame(plain, built.intent)
        // 13 及以前系统对话框只有「开始录制」，录的必然是整屏。
        assertEquals(CaptureScope.WholeScreen, built.scope)
    }

    @Test
    fun configCreationFailureFallsBackToTheSystemDialog() {
        val plain = FakeIntent("plain")
        val built = plan(
            sdkInt = 34,
            config = { throw IllegalStateException("NoSuchMethodError 之类") },
            withConfig = { throw AssertionError("配置都没建起来，不许调用带 config 的重载") },
            plain = { plain },
        ).build()

        // 兜底：会话照跑，但范围不许写成「整个屏幕」——这时的对话框用户能选单应用。
        assertSame(plain, built.intent)
        assertEquals(CaptureScope.SystemChoice, built.scope)
    }

    @Test
    fun intentCreationFailureAlsoFallsBack() {
        val plain = FakeIntent("plain")
        val built = plan(
            sdkInt = 36,
            config = { FakeConfig() },
            withConfig = { null },
            plain = { plain },
        ).build()

        assertSame(plain, built.intent)
        assertEquals(CaptureScope.SystemChoice, built.scope)
    }
}
