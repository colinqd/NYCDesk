package com.nycdesk.app.view

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 常驻入口条的排布（用户 2026-12-04 的追加要求：文件入口**一级可见**、与摄像头入口不打架）。
 *
 * 真机上能验证的只有"手指点不点得到"，而"这一行会不会有一枚按钮被推出屏幕""两枚入口会不会
 * 叠在一起"是纯几何 —— 它们弄错了，功能在代码里全对、用户还是点不到，而排查只能靠手指试。
 *
 * 两种姿态按用户点名的那两组像素算：竖屏 1080×2400、横屏 2400×1080，density 3.0
 * （xxhdpi，1080p 手机最常见的一档）→ 360×800dp / 800×360dp。
 */
class ResidentBarLayoutTest {

    private val density = 3.0
    private val portraitWidthDp = (1080 / density).toInt() // 360
    private val portraitHeightDp = (2400 / density).toInt() // 800
    private val landscapeWidthDp = (2400 / density).toInt() // 800
    private val landscapeHeightDp = (1080 / density).toInt() // 360
    private val marginDp = 6 // MainActivity.TOOLBAR_MARGIN_DP

    private val keyboard = "⌨ 键盘输入"
    private val info = "信息"
    private val file = "📁 文件"
    private val fileBusy = "📁 文件 · 1"
    private val camera = "📷 相机"

    private fun entries(fileLabel: String = file, withCamera: Boolean = false) =
        ResidentBarLayout.entries(keyboard, info, fileLabel, if (withCamera) camera else null)

    private fun assertRowSane(entries: List<ResidentBarLayout.Entry>, screenWidthDp: Int, label: String) {
        val slots = ResidentBarLayout.layout(entries, left = ResidentBarLayout.DOCK_PADDING_DP)
        assertEquals("每枚入口一个槽位", entries.size, slots.size)
        for (i in slots.indices) {
            val slot = slots[i]
            assertTrue(
                "$label：${slot.label} 左沿出屏（${slot.left}）",
                slot.left >= 0,
            )
            assertTrue(
                "$label：${slot.label} 右沿出屏（${slot.right} > $screenWidthDp）",
                slot.right <= screenWidthDp - marginDp,
            )
            for (j in i + 1 until slots.size) {
                assertFalse(
                    "$label：${slot.label} 与 ${slots[j].label} 重叠（${slot.left}..${slot.right} vs ${slots[j].left}..${slots[j].right}）",
                    slot.overlaps(slots[j]),
                )
            }
        }
        assertTrue("$label：整行必须装得下", ResidentBarLayout.fits(entries, screenWidthDp, marginDp))
    }

    @Test
    fun `文件入口在常驻条上——一级可见，不在任何可折叠容器里`() {
        val list = entries()
        val fileEntry = list.singleOrNull { it.id == ResidentBarLayout.ENTRY_FILE }
        assertTrue("常驻条上必须有文件入口：${list.map { it.id }}", fileEntry != null)
        assertTrue("入口文案要能读成「文件」：${fileEntry!!.label}", fileEntry.label.contains("文件"))
        // 它和键盘输入、信息在同一行：这三枚就是用户不展开任何面板就能点到的全部入口。
        assertEquals(
            listOf(
                ResidentBarLayout.ENTRY_KEYBOARD,
                ResidentBarLayout.ENTRY_INFO,
                ResidentBarLayout.ENTRY_FILE,
            ),
            list.map { it.id },
        )
    }

    @Test
    fun `竖屏 1080x2400——三枚入口互不重叠且都在屏内`() {
        assertRowSane(entries(), portraitWidthDp, "竖屏")
        assertRowSane(entries(fileBusy), portraitWidthDp, "竖屏·传输中")
        assertTrue("竖屏高度够放这一行", ResidentBarLayout.ENTRY_HEIGHT_DP < portraitHeightDp)
    }

    @Test
    fun `横屏 2400x1080——三枚入口互不重叠且都在屏内`() {
        assertRowSane(entries(), landscapeWidthDp, "横屏")
        assertRowSane(entries(fileBusy), landscapeWidthDp, "横屏·传输中")
        assertTrue("横屏高度够放这一行", ResidentBarLayout.ENTRY_HEIGHT_DP < landscapeHeightDp)
    }

    @Test
    fun `摄像头入口落地后与文件入口也不重叠`() {
        // Android 侧还没有摄像头入口；这条用例保证它一旦出现，排布不用再改一次，
        // 而且不会把文件入口挤出屏幕（用户点名的"两个入口不许互相遮挡"）。
        assertRowSane(entries(withCamera = true), portraitWidthDp, "竖屏·四入口")
        assertRowSane(entries(fileBusy, withCamera = true), landscapeWidthDp, "横屏·四入口")
        val slots = ResidentBarLayout.layout(entries(withCamera = true))
        val fileSlot = slots.single { it.id == ResidentBarLayout.ENTRY_FILE }
        val cameraSlot = slots.single { it.id == ResidentBarLayout.ENTRY_CAMERA }
        assertFalse(fileSlot.overlaps(cameraSlot))
        assertTrue("文件入口必须在摄像头入口左边（顺序固定，用户的位置记忆不会跳）", fileSlot.right <= cameraSlot.left)
    }

    @Test
    fun `装不下时必须报出来——判据不许永远为真`() {
        // 反向证据：把屏幕宽度压到只放得下两枚入口，`fits` 必须变 false。
        // 没有这一条，上面几条"装得下"也可能来自一个恒真的函数。
        assertFalse(ResidentBarLayout.fits(entries(), screenWidthDp = 120, marginDp = marginDp))
        val slots = ResidentBarLayout.layout(entries(), left = ResidentBarLayout.DOCK_PADDING_DP)
        assertTrue(
            "窄屏下最右那枚入口必然出屏（这正是要看出来的东西）",
            slots.last().right > 120 - marginDp,
        )
        // 而 360dp 的竖屏确实装得下：两边的判据都不是恒定的。
        assertTrue(ResidentBarLayout.fits(entries(), portraitWidthDp, marginDp))
    }

    @Test
    fun `入口宽度随文字变化——传输中的数量会把这一行撑宽`() {
        val idle = ResidentBarLayout.rowWidth(entries())
        val busy = ResidentBarLayout.rowWidth(entries(fileBusy))
        assertTrue("带数量时这一行必须更宽：$idle vs $busy", busy > idle)
    }
}
