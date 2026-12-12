package com.nycdesk.app.view

import com.nycdesk.app.input.ScanCodes
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 键盘面板键位表与几何的纯逻辑单测（COL-265）。
 *
 * 三条判据，每条都能被一个真实回归弄红：
 *  1. **表是唯一的行来源**：行数、每行格数、每颗键的跨列数都由 [KeyboardPad.SPECIAL_KEYS]
 *     推出来。手写第二份排布（改前的 `index % 5`）会让这里红。
 *  2. **每行 6–8 颗**：改前一排 5 颗、每颗 48dp，用户的原话是「又大又稀」。
 *  3. **360dp 下每格宽度够放标签**：按列宽算出的可用宽度要 ≥ 标签的估算宽度，
 *     真实量测在 `KeyboardPanelRenderTest`（Robolectric）里做。
 */
class KeyboardPadTest {

    @Test
    fun `每行六到八颗键`() {
        for (row in KeyboardPad.SPECIAL_ROWS) {
            val keys = row.count { !it.blank }
            assertTrue("一行的键数 $keys 不在 6..8：$row", keys in 6..8)
            assertEquals(
                "每行必须正好排满 ${KeyboardPad.COLUMNS} 格：$row",
                KeyboardPad.COLUMNS, row.sumOf { it.span },
            )
        }
    }

    @Test
    fun `行与表同源：行里的键合计就是表`() {
        assertEquals(KeyboardPad.SPECIAL_KEYS, KeyboardPad.SPECIAL_ROWS.flatten())
        assertEquals(KeyboardPad.FUNCTION_KEYS, KeyboardPad.FUNCTION_ROWS.flatten())
        for (row in KeyboardPad.FUNCTION_ROWS) {
            assertEquals("功能键每行必须排满 ${KeyboardPad.FUNCTION_COLUMNS} 格", KeyboardPad.FUNCTION_COLUMNS, row.sumOf { it.span })
            assertTrue("功能键一行 ${row.size} 颗，不在 6..8", row.size in 6..8)
        }
    }

    @Test
    fun `跨列数写错会当场失败`() {
        val broken = listOf(KeyboardPad.Key("a", "A", "A"), KeyboardPad.Key("b", "B", "B", span = 9))
        val thrown = runCatching { KeyboardPad.rows(broken) }.exceptionOrNull()
        assertTrue("span 越界必须抛：$thrown", thrown is IllegalArgumentException)
    }

    @Test
    fun `常用键一个不少，且都带读屏说明`() {
        val byId = KeyboardPad.SPECIAL_KEYS.associateBy { it.id }
        for (id in listOf(
            "home", "end", "pgup", "pgdn", "ins", "backspace", "space", "win",
            "up", "down", "left", "right", "esc", "tab", "del", "ctrl", "alt",
            "shift", "enter",
        )) {
            assertTrue("缺键：$id", byId.containsKey(id))
        }
        for (key in KeyboardPad.SPECIAL_KEYS + KeyboardPad.FUNCTION_KEYS) {
            if (key.blank) continue
            assertTrue("键 ${key.id} 没有读屏说明", key.description.isNotBlank())
            assertNotEquals("键 ${key.id} 没有扫描码", 0, key.scanCode)
        }
        assertEquals("功能键必须是 F1..F12", (1..12).map { "F$it" }, KeyboardPad.FUNCTION_KEYS.map { it.label })
    }

    @Test
    fun `方向键成十字簇：上下同列、左右分列两侧`() {
        val rows = KeyboardPad.SPECIAL_ROWS
        val upRow = rows.indexOfFirst { row -> row.any { it.id == "up" } }
        val downRow = rows.indexOfFirst { row -> row.any { it.id == "down" } }
        assertEquals("↑ 必须在↓ 的上一行（十字簇）", downRow, upRow + 1)
        fun column(row: List<KeyboardPad.Key>, id: String): Int {
            var used = 0
            for (key in row) {
                if (key.id == id) return used
                used += key.span
            }
            return -1
        }
        assertEquals("↑ 必须正对↓", column(rows[downRow], "down"), column(rows[upRow], "up"))
        assertEquals("← 在↓ 左边一格", column(rows[downRow], "down") - 1, column(rows[downRow], "left"))
        assertEquals("→ 在↓ 右边一格", column(rows[downRow], "down") + 1, column(rows[downRow], "right"))
    }

    @Test
    fun `360dp 竖屏下每格宽度足以放下标签`() {
        // 面板宽 344dp（360 减去左右各 8dp 外边距），键区再扣两侧 8dp 内边距。
        val available = 360f - 2 * UiPalette.MARGIN_DP - 2 * KeyboardPad.PAD_DP
        val cell = KeyboardPad.cellWidthDp(available, cellsInRow = KeyboardPad.COLUMNS)
        assertTrue("每格只有 ${cell}dp，手指点不准", cell >= 32f)
        assertTrue("每格 ${cell}dp 太宽就又回到「又大又稀」", cell <= 48f)

        // 标签宽度粗估：12sp 的拉丁字母平均 0.6em，CJK/符号按 1em；再加两侧 2dp 内边距。
        val em = KeyboardPad.LABEL_SP * 0.6f
        val rows = listOf(
            KeyboardPad.SPECIAL_ROWS to KeyboardPad.COLUMNS,
            KeyboardPad.FUNCTION_ROWS to KeyboardPad.FUNCTION_COLUMNS,
        )
        // 平铺成「标签 / 估算宽度 / 实际键宽」三列，避免三层嵌套循环（可读性也更像在列清单）。
        val cases = rows.flatMap { (rowSet, columns) ->
            rowSet.flatMap { row ->
                row.filterNot { it.blank }.map { key ->
                    val estimated = key.label.sumOf { ch -> (if (ch.code > 0x2E80) 1.0 else 0.6).toDouble() }
                        .toFloat() * em + 4f
                    Triple(key.label, estimated, KeyboardPad.keyWidthDp(available, key.span, row.size, columns))
                }
            }
        }
        var worst = 0f
        for ((label, estimated, width) in cases) {
            worst = maxOf(worst, estimated - width)
            assertTrue("标签「$label」约 ${estimated}dp，超出 ${width}dp 的键宽", estimated <= width)
        }
        assertTrue(
            "最紧的一颗还差 $worst dp：换标签前先看这条",
            worst <= 0f,
        )
    }

    @Test
    fun `一行里几格宽加几道缝正好铺满`() {
        val available = 328f
        for (views in listOf(5, 6, 7, 8)) {
            val cell = KeyboardPad.cellWidthDp(available, cellsInRow = views)
            assertEquals(
                "$views 个视图的格子宽度加缝必须铺满一行",
                available,
                cell * KeyboardPad.COLUMNS + KeyboardPad.GAP_DP * (views - 1),
                0.01f,
            )
            assertEquals(
                "跨格键拿的是几份格子宽度（缝只在相邻视图之间）",
                cell * 2,
                KeyboardPad.keyWidthDp(available, 2, views),
                0.001f,
            )
        }
    }

    @Test
    fun `键位高度用小控件档，不是触摸档`() {
        assertEquals(0, UiPalette.CONTROL_DP % UiPalette.GRID_DP)
        assertTrue("小控件档 ${UiPalette.CONTROL_DP}dp 必须比触摸档 ${UiPalette.TOUCH_DP}dp 小", UiPalette.CONTROL_DP < UiPalette.TOUCH_DP)
        assertEquals(KeyboardPad.keyAreaHeightDp(3), 3 * UiPalette.CONTROL_DP + 2 * KeyboardPad.GAP_DP)
    }

    @Test
    fun `功能键映射到真实的 Set-1 扫描码（F11-F12 不是连着的）`() {
        assertEquals(0x3B, ScanCodes.function(1))
        assertEquals(0x40, ScanCodes.function(6))
        assertEquals(0x44, ScanCodes.function(10))
        // Set-1 里 F11/F12 是 0x57/0x58：按「0x3A + n」写公式会落到不存在的 0x45/0x46。
        assertEquals(0x57, ScanCodes.function(11))
        assertEquals(0x58, ScanCodes.function(12))
        assertTrue("Win 键必须带 E0 前缀", ScanCodes.LEFT_WIN and ScanCodes.EXTENDED != 0)
    }
    // ---------------- 字母数字页（COL-278） ----------------

    @Test
    fun `字母页每行十格且与表同源`() {
        assertEquals(KeyboardPad.TEXT_KEYS, KeyboardPad.TEXT_ROWS.flatten())
        for (row in KeyboardPad.TEXT_ROWS) {
            assertEquals(KeyboardPad.TEXT_COLUMNS, row.sumOf { it.span })
        }
    }

    @Test
    fun `字母页包含全部小写字母与数字`() {
        val ids = KeyboardPad.TEXT_KEYS.map { it.id }.toSet()
        for (ch in "abcdefghijklmnopqrstuvwxyz") {
            assertTrue("字母页缺 $ch —— 缺一个字母就等于组合键发不出来", "ch_$ch" in ids)
        }
        for (ch in "0123456789") {
            assertTrue("字母页缺数字 $ch", "ch_$ch" in ids)
        }
    }

    @Test
    fun `字母页的字符键扫描码与 Shift 判定与 ScanCodes 一致`() {
        for (key in KeyboardPad.TEXT_KEYS) {
            if (!key.id.startsWith("ch_")) continue
            val ch = key.id.removePrefix("ch_")
            val expected = requireNotNull(ScanCodes.forChar(ch[0])) { "缺少 $ch" }
            assertEquals("$ch 的扫描码必须与 ScanCodes 一致", expected.first, key.scanCode)
            assertEquals("$ch 的 Shift 判定必须与 ScanCodes 一致", expected.second, key.needsShift)
            assertEquals("$ch 的标签就是字符本身", ch, key.label)
        }
    }

    @Test
    fun `Shift 与首页那颗是同一个键（锁存在哪一页都一样）`() {
        val special = KeyboardPad.SPECIAL_KEYS.first { it.id == "shift" }
        val text = KeyboardPad.TEXT_KEYS.first { it.id == "shift" }
        assertEquals(special.scanCode, text.scanCode)
        assertTrue(special.toggle && text.toggle)
    }

    @Test
    fun `字母页与首页共用同一个退格与回车`() {
        val specialBack = KeyboardPad.SPECIAL_KEYS.first { it.id == "backspace" }
        val textBack = KeyboardPad.TEXT_KEYS.first { it.id == "backspace" }
        assertEquals(specialBack.scanCode, textBack.scanCode)
        val specialEnter = KeyboardPad.SPECIAL_KEYS.first { it.id == "enter" }
        val textEnter = KeyboardPad.TEXT_KEYS.first { it.id == "enter" }
        assertEquals(specialEnter.scanCode, textEnter.scanCode)
    }

}
