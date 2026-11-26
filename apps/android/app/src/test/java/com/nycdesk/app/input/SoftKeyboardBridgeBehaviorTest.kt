package com.nycdesk.app.input

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * [SoftKeyboardBridge] 自身的行为单测（组合态抑制、静音、基准推进）。
 *
 * 为什么需要这一层：`TextDiffPlanner` 只回答「a→ab 该发什么」，回答不了
 * 「这一帧到底该不该发」。后者才是中文输入最容易出错的地方——拼音串在组合期间
 * 每敲一个字母都会改变 EditText 内容，如果照发，远端会看到 `n` `ni` `nih` 反复
 * 退格再重打。这里用纯字符串入口 [SoftKeyboardBridge.handle] 把这层钉死。
 */
class SoftKeyboardBridgeBehaviorTest {

    /** 记录所有发送动作，便于断言「发了什么」与「一共发了几次」。 */
    private class Recorder {
        val keys = ArrayList<String>()
        val texts = ArrayList<String>()
        var composing = false

        val bridge = SoftKeyboardBridge(
            sendKey = { scan, down, _ -> keys.add("$scan:${if (down) "down" else "up"}") },
            sendText = { text, replace -> texts.add("$text:$replace") },
            isComposing = { composing },
        )
    }

    @Test
    fun `组合期间一个字符都不发`() {
        val r = Recorder()
        r.composing = true
        // 模拟拼音逐字输入：n → ni → nih → niha → nihao（全程组合中）。
        for (text in listOf("n", "ni", "nih", "niha", "nihao")) {
            r.bridge.handle(text, composing = true)
        }
        assertTrue("组合中不得发送任何按键", r.keys.isEmpty())
        assertTrue("组合中不得发送任何文本", r.texts.isEmpty())
    }

    @Test
    fun `组合结束选词上屏只发最终文字，不先发拼音`() {
        val r = Recorder()
        r.bridge.handle("nihao", composing = true) // 组合中，静默
        r.bridge.handle("你好", composing = false)  // 选词上屏

        // 关键：只有一条文本，内容是「你好」。绝不能出现 nihao 被写进远端、再退格
        // 改成「你好」的中间态。
        assertEquals(listOf("你好:0"), r.texts)
        assertTrue("上屏不应产生按键（中文无法用扫描码表达）", r.keys.isEmpty())
    }

    @Test
    fun `组合不推进基准，上屏后差异以空串为起点`() {
        val r = Recorder()
        r.bridge.handle("a", composing = false)      // 先打一个英文，正常发送
        assertEquals(listOf("30:down", "30:up"), r.keys)

        r.bridge.handle("an", composing = true)      // 开始组合，静默且不推进基准
        r.bridge.handle("ani", composing = true)
        r.keys.clear()

        r.bridge.handle("a你", composing = false)    // 选词上屏：相对基准 "a" 的差异只有「你」
        // 若组合期错误推进了基准（基准变成 "ani"），这里会先发两次退格；正确实现只发文本。
        assertEquals(listOf("你:0"), r.texts)
        assertTrue("不得因组合串与最终文字不同而补发退格", r.keys.isEmpty())
    }

    @Test
    fun `内容未变化时不重复发送`() {
        val r = Recorder()
        r.bridge.handle("ab", composing = false)
        val count = r.keys.size
        r.bridge.handle("ab", composing = false)
        assertEquals("同样内容第二次进入不应再发", count, r.keys.size)
    }

    @Test
    fun `静音块内不发送，且静音结束后基准重置为空`() {
        val r = Recorder()
        r.bridge.handle("abc", composing = false)
        r.keys.clear()

        // 模拟断开连接时程序化清空 EditText：必须静音，否则会被当成 3 次退格。
        r.bridge.muted { r.bridge.handle("", composing = false) }
        assertTrue("静音期间不得发送", r.keys.isEmpty())

        // 静音块结束后基准已重置为空串：下一次输入必须从空串算差异，整段重发，
        // 而不是把新内容当成「在 abc 基础上追加」。
        r.bridge.handle("x", composing = false)
        assertEquals(listOf("45:down", "45:up"), r.keys)
    }

    @Test
    fun `断开后重新连接仍能正常输入`() {
        // bridge 挂在 EditText 上一整个 Activity 生命周期，跨会话复用；
        // 断开时 muted 清空过基准，重连后第一次输入必须能正常发出。
        val r = Recorder()
        r.bridge.handle("a", composing = false)
        r.bridge.muted { r.bridge.handle("", composing = false) }
        r.keys.clear()

        r.bridge.handle("b", composing = false)
        assertEquals(listOf("48:down", "48:up"), r.keys)
    }
}
