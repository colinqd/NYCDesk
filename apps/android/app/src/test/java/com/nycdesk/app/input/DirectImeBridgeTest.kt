package com.nycdesk.app.input

import org.junit.Assert.assertEquals
import org.junit.Test

/**
 * 直连文本输入的差分（COL 直连，C 融合第二步）：系统 IME 在隐形输入框里的变化 →
 * 该发给被控端的动作。基准是「远端已收到的文本」，组词区间不算正文 —— 与桌面端
 * ImeTextForwarder 同一套口径，也复用 [TextDiffPlanner] 的既有语义（删除走退格）。
 *
 * 两种输入法的差别只体现为组词区间的节奏，处理路径必须相同：
 *  * GBoard：拼音串带着 SPAN_COMPOSING 区间逐拍增长，选字后区间收起；
 *  * 搜狗：同样用组词区间，个别路径（空码/英文直上）不设区间直接 commit。
 */
class DirectImeBridgeTest {

    private fun keyCodes(plan: List<TextDiffPlanner.Action>): List<String> =
        plan.map { action ->
            when (action) {
                is TextDiffPlanner.Action.Key -> "${action.scanCode}:${if (action.down) "down" else "up"}"
                is TextDiffPlanner.Action.Text -> "text:${action.text}+${action.replaceLen}"
            }
        }

    @Test
    fun `组词中的拼音串不外发`() {
        val bridge = DirectImeBridge()
        // GBoard 逐拍组词：n → ni → nih → …，区间一直覆盖拼音串，committed 始终为空。
        assertEquals(0, bridge.plan("n", 0, 1).actions.size)
        assertEquals(0, bridge.plan("ni", 0, 2).actions.size)
        assertEquals(0, bridge.plan("nihao", 0, 5).actions.size)
        assertEquals("拼音串不是正文，基准不动", "", bridge.sent)
    }

    @Test
    fun `带已上屏前缀的组词只保留前缀不重发`() {
        val bridge = DirectImeBridge()
        bridge.ack("abc")
        // 前缀 abc 已在远端，拼音串 nihao 是组词：committed 仍是 abc，无动作。
        assertEquals(0, bridge.plan("abcnihao", 3, 8).actions.size)
    }

    @Test
    fun `选字上屏后追加整段中文走文本通道`() {
        val bridge = DirectImeBridge()
        bridge.ack("abc")
        // 上屏：IME 把组词区间换成「你好」并收起区间（先带区间、后收起的两拍都必须成立）。
        assertEquals(0, bridge.plan("abc你好", 3, 5).actions.size)
        val plan = bridge.plan("abc你好", -1, -1)
        assertEquals(listOf("text:你好+0"), keyCodes(plan.actions))
        bridge.ack(plan.committed)
        // 上屏之后继续打拼音：新的组词不重发旧文本。
        assertEquals(0, bridge.plan("abc你好nihao", 5, 10).actions.size)
    }

    @Test
    fun `搜狗式英文直上逐键走按键通道`() {
        val bridge = DirectImeBridge()
        // 没有组词区间的 commit（英文直上）：ASCII 逐字符展开成扫描码击键（h=0x23, i=0x17）。
        val first = bridge.plan("h", -1, -1)
        assertEquals(listOf("35:down", "35:up"), keyCodes(first.actions))
        bridge.ack(first.committed)
        val second = bridge.plan("hi", -1, -1)
        assertEquals(listOf("23:down", "23:up"), keyCodes(second.actions))
    }

    @Test
    fun `退格已上屏文本镜像为退格键`() {
        val bridge = DirectImeBridge()
        bridge.ack("ab")
        val plan = bridge.plan("a", -1, -1)
        assertEquals(listOf("14:down", "14:up"), keyCodes(plan.actions))
        bridge.ack(plan.committed)
    }

    @Test
    fun `组词区间收起而文本不变时不重发（NYCD-437 的教训）`() {
        val bridge = DirectImeBridge()
        bridge.ack("你好")
        // IME 收区间的最后一拍：文本不变、区间消失 —— 差分必须为空，不能把整段再发一遍。
        assertEquals(0, bridge.plan("你好", -1, -1).actions.size)
    }

    @Test
    fun `无效组词区间当作没有组词`() {
        val bridge = DirectImeBridge()
        // 区间越界（某些 IME 的脏状态）：整段按已上屏处理，不能静默吞掉（n=0x31 起的 5 个击键）。
        val plan = bridge.plan("nihao", 2, 99)
        assertEquals(10, plan.actions.size)
        assertEquals("49:down", keyCodes(plan.actions).first())
    }

    @Test
    fun `reset 清空基准重新差分`() {
        val bridge = DirectImeBridge()
        bridge.ack("abc")
        bridge.reset()
        assertEquals("", bridge.sent)
        val plan = bridge.plan("a", -1, -1)
        assertEquals(listOf("30:down", "30:up"), keyCodes(plan.actions))
    }

    @Test
    fun `增补平面字符整段走文本通道不拆代理对`() {
        val bridge = DirectImeBridge()
        val plan = bridge.plan("😀", -1, -1)
        assertEquals(listOf("text:😀+0"), keyCodes(plan.actions))
    }
}
