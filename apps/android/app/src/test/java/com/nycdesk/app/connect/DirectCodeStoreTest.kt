package com.nycdesk.app.connect

import androidx.test.core.app.ApplicationProvider
import org.junit.Assert.assertEquals
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/**
 * 直连配对码按端点留存（用户 457 一轮反馈：首次配对成功后，后续连接免码）。
 *
 * 判据三条：记住的码读回来一致；没记过/清过的端点是空串（界面据此留空输入框）；
 * 空码不覆盖已存的码（失败重连时不能把好码洗掉）。
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34])
class DirectCodeStoreTest {

    private fun store() = DirectCodeStore(
        ApplicationProvider.getApplicationContext<android.content.Context>()
            .getSharedPreferences("test-direct-code", android.content.Context.MODE_PRIVATE),
    )

    @Test
    fun `记住的码按端点读回`() {
        val s = store()
        s.remember("192.168.1.198:24801", "AB12CD34EF56AB12")
        assertEquals("AB12CD34EF56AB12", s.get("192.168.1.198:24801"))
        assertEquals("没记过的端点是空串", "", s.get("10.0.0.2:24801"))
    }

    @Test
    fun `空码不覆盖已存的码`() {
        val s = store()
        s.remember("h:1", "GOOD")
        s.remember("h:1", "")
        assertEquals("空码（用户没输）不许把好码洗掉", "GOOD", s.get("h:1"))
    }

    @Test
    fun `身份类失败后忘掉该端点的码`() {
        val s = store()
        s.remember("h:1", "OLD")
        s.forget("h:1")
        assertEquals("", s.get("h:1"))
    }
}
