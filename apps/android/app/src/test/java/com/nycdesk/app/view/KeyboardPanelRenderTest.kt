package com.nycdesk.app.view

import android.content.Context
import android.content.res.Configuration
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.text.InputType
import android.text.Spanned
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.view.inputmethod.EditorInfo
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.TextView
import androidx.test.core.app.ApplicationProvider
import com.nycdesk.app.input.KeyboardComposer
import com.nycdesk.app.input.ScanCodes
import com.nycdesk.app.input.TextDiffPlanner
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import org.robolectric.annotation.GraphicsMode
import org.robolectric.annotation.LooperMode
import java.io.File

/**
 * 键盘面板的**真实量测、行为与渲染**（COL-265）：Robolectric + 原生 Skia 出真像素。
 *
 * # 为什么不用「纯模型算一下」冒充布局测试
 *
 * 用户的两条抱怨都是像素级的：「键太大」「标签被截断」。模型只能证明「按 8 列算出的宽度
 * 是 37.5dp」，证明不了 `TextView` 真的把「PgUp」整颗画出来了 —— 字号、字体、内边距、
 * `fontScale` 任何一项变了，模型都不会红。所以这里让 Android 框架自己 `measure()`，并用
 * `layout.getEllipsisCount(0)`（框架自己的省略判定）验收「没截断」。
 *
 * # 为什么行为测试也在这里
 *
 * 「编辑期零发送 / 点发送才发 / 成功清空 / 失败保留」是**穿过面板**的时序。假后端
 * （[RecordingHost]）记录的就是真机上 `inputExecutor` 会写进 socket 的那串动作，所以
 * 这几条断言与真机上看到的是同一条路径，只是没连远端。
 *
 * # 为什么能出图
 *
 * `@GraphicsMode(NATIVE)` 让 Robolectric 用真的 Skia 画布，`Bitmap.compress` 出来的是
 * 真像素而不是空图。两张图落在 `app/build/renders/COL-265/`：
 *  * `01-default.png`：默认位置（底部居中、躲开底栏）；
 *  * `02-dragged-upper.png`：拖到屏幕上中部、并展开功能键区之后。
 *
 * 报告里的键尺寸就是本测试量出来的数字（打印到 stdout，也写进 `sizes.txt`）。
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34], qualifiers = "w360dp-h640dp-xhdpi")
@GraphicsMode(GraphicsMode.Mode.NATIVE)
@LooperMode(LooperMode.Mode.PAUSED)
class KeyboardPanelRenderTest {

    private val density = 2f

    /** 假后端：记录真机上会被写进 socket 的动作序列，可指定第几次投递时失败。 */
    private class RecordingHost(
        private val failAt: Int = -1,
    ) : KeyboardPanelView.Host {
        val actions = ArrayList<String>()
        val actionKeys = ArrayList<String>()
        val toggles = ArrayList<String>()
        var attempts = 0
        var closes = 0
        var resets = 0
        var dragged = 0

        override fun onDeliverChunk(chunk: KeyboardComposer.Chunk) {
            if (failAt >= 0 && attempts == failAt) throw java.io.IOException("socket closed")
            attempts++
            for (action in chunk.actions) {
                when (action) {
                    is TextDiffPlanner.Action.Key ->
                        actions.add("${action.scanCode}:${if (action.down) "down" else "up"}")
                    is TextDiffPlanner.Action.Text -> actions.add("text:${action.text}")
                }
            }
        }

        override fun onActionKey(key: KeyboardPad.Key) {
            actionKeys.add(key.id)
        }

        override fun onToggleKey(key: KeyboardPad.Key) {
            toggles.add(key.id)
        }

        val directToggles = ArrayList<Boolean>()

        override fun onDirectMode(enabled: Boolean) {
            directToggles.add(enabled)
        }

        override fun onClose() {
            closes++
        }

        override fun onResetPosition() {
            resets++
        }

        override fun onDragged(left: Int, top: Int) {
            dragged++
        }
    }

    private fun context(fontScale: Float = 1f): Context {
        val base = ApplicationProvider.getApplicationContext<Context>()
        if (fontScale == 1f) return base
        val config = Configuration(base.resources.configuration)
        config.fontScale = fontScale
        return base.createConfigurationContext(config)
    }

    /** 360dp × 640dp 的「画面」+ 一块按 344dp 宽摆好的面板。 */
    private class Stage(val root: FrameLayout, val panel: KeyboardPanelView, val host: RecordingHost)

    private fun stage(
        fontScale: Float = 1f,
        expandFunctions: Boolean = false,
        failAt: Int = -1,
    ): Stage {
        val ctx = context(fontScale)
        val host = RecordingHost(failAt)
        val root = FrameLayout(ctx)
        val panel = KeyboardPanelView(ctx).apply {
            this.host = host
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT,
            ).apply { gravity = android.view.Gravity.TOP or android.view.Gravity.START }
        }
        root.addView(panel)
        if (expandFunctions) panel.pad.toggleFunctionPage()
        // 宽度按平台算：可视区 360dp 减两侧 8dp 外边距（与 Activity 的 placeKeyboardPanel 同式）。
        val widthPx = px(344)
        val lp = panel.layoutParams as FrameLayout.LayoutParams
        lp.width = widthPx
        panel.layoutParams = lp
        // 先量内容高度，再按「可视区的 55%」夹一次 —— 与 placeKeyboardPanel 同一条规则。
        val contentHeight = panel.contentHeightFor(widthPx, px(640))
        val finalHeight = minOf(contentHeight, (px(640) * KeyboardPad.MAX_HEIGHT_FRACTION).toInt())
        lp.height = finalHeight
        panel.layoutParams = lp
        root.measure(
            View.MeasureSpec.makeMeasureSpec(px(360), View.MeasureSpec.EXACTLY),
            View.MeasureSpec.makeMeasureSpec(px(640), View.MeasureSpec.EXACTLY),
        )
        root.layout(0, 0, px(360), px(640))
        // 与 Activity 同一套落位：锚点 → 像素（默认锚点是底部居中、躲开底栏）。
        val placed = KeyboardShelf.place(
            KeyboardShelf.DEFAULT,
            KeyboardShelf.Box(widthPx, finalHeight),
            KeyboardShelf.Area(
                px(360), px(640),
                px(KeyboardShelf.MIN_VISIBLE_DP), KeyboardShelf.bottomInsetPx(density),
            ),
        )
        panel.movePanelTo(placed.left, placed.top)
        root.layout(0, 0, px(360), px(640))
        return Stage(root, panel, host)
    }

    private fun px(dp: Int): Int = (dp * density + 0.5f).toInt()

    // ---------- 键位表 ↔ 屏幕 ----------

    @Test
    fun `屏幕上的键与 SPECIAL_KEYS 表逐个对上`() {
        val s = stage()
        val table = KeyboardPad.ACTION_KEYS
        assertEquals("屏上的键数必须等于表里的键数", table.size, s.panel.keyButtons.size)
        assertEquals("顺序也必须一致（用户的位置记忆）", table.map { it.id }, s.panel.keyButtons.keys.toList())
        for (key in table) {
            val button = s.panel.keyButtons.getValue(key.id)
            assertEquals("标签对不上", key.label, button.text.toString())
            assertEquals("读屏文案对不上", key.description, button.contentDescription)
        }
        assertEquals("功能键数量", 12, s.panel.functionButtons.size)
        assertEquals("功能键必须收在折叠区里", false, s.panel.pad.functionPageShown())
        s.panel.pad.toggleFunctionPage()
        assertEquals("折一下就该看到 F1–F12", true, s.panel.pad.functionPageShown())
    }

    @Test
    fun `360dp 下每颗键的量测尺寸都在小控件档里`() {
        val s = stage()
        val areaPx = px(344) - 2 * px(KeyboardPad.PAD_DP)
        assertEquals(
            "键区必须正好 ${KeyboardPad.SPECIAL_ROWS.size} 行",
            KeyboardPad.SPECIAL_ROWS.size, s.panel.keyRows.size,
        )
        for (rowView in s.panel.keyRows) {
            assertEquals("每一行都要铺满键区宽度 $areaPx px", areaPx, rowView.width)
        }
        for (row in KeyboardPad.SPECIAL_ROWS) {
            for (key in row) {
                if (key.blank) continue
                val button = s.panel.keyButtons.getValue(key.id)
                assertEquals(
                    "「${key.label}」的高度不是小控件档 ${UiPalette.CONTROL_DP}dp",
                    px(UiPalette.CONTROL_DP), button.measuredHeight,
                )
                val expected = KeyboardPad.keyWidthDp(
                    areaPx / density, key.span, row.size, KeyboardPad.COLUMNS,
                ) * density
                assertEquals("「${key.label}」的宽度", expected, button.measuredWidth.toFloat(), 1.5f)
                assertTrue(
                    "「${key.label}」宽 ${button.measuredWidth}px 超出 " +
                        "${30 * key.span}..${48 * key.span}dp 的档位（跨 ${key.span} 格）",
                    button.measuredWidth in px(30 * key.span)..px(48 * key.span),
                )
            }
        }
        val cell = KeyboardPad.cellWidthDp(areaPx / density, KeyboardPad.COLUMNS)
        println(
            "key_metrics cell=" + cell + "dp height=" + UiPalette.CONTROL_DP + "dp rows=" +
                KeyboardPad.SPECIAL_ROWS.size + " keyArea=" +
                KeyboardPad.keyAreaHeightDp(KeyboardPad.SPECIAL_ROWS.size) + "dp panelHeight=" +
                s.panel.height / density + "dp",
        )
    }

    @Test
    fun `大字号下标签一颗都不截断`() {
        // 1.0 / 1.3 是常态与「大号」；1.5 是 Android 无障碍里常见的再大一档。
        val fitLog = StringBuilder("label_fit: ")
        for (fontScale in listOf(1f, 1.3f, 1.5f)) {
            val s = stage(fontScale, expandFunctions = true)
            for (key in KeyboardPad.ACTION_KEYS + KeyboardPad.FUNCTION_KEYS) {
                val button = s.panel.keyButtons[key.id] ?: s.panel.functionButtons.getValue(key.id)
                val layout = button.layout
                    ?: error("fontScale=$fontScale「${key.label}」没有完成布局（面板 ${s.panel.width}x${s.panel.height}）")
                assertEquals("fontScale=$fontScale「${key.label}」折行了", 1, layout.lineCount)
                assertEquals(
                    "fontScale=$fontScale「${key.label}」被截断了",
                    0, layout.getEllipsisCount(0),
                )
                val textWidth = button.paint.measureText(button.text.toString())
                val room = button.width - button.paddingLeft - button.paddingRight
                assertTrue(
                    "fontScale=$fontScale「${key.label}」需要 ${textWidth}px，只有 ${room}px",
                    textWidth <= room + 0.5f,
                )
                // 字号的取舍：放得下就用 11sp；放不下按比例缩，但**永远不比默认字号小** ——
                // 用户开了大字号，屏幕上的字必须更大，而不是被「适配」回原样。
                // 基准取「默认字号在 1.0 倍下的像素高度」：37.5dp 的格子装不下 4 个字母在
                // 1.3 倍下的宽度是物理约束，能守住的是「开了大字号一定比没开时大」。
                val baselinePx = KeyboardPad.LABEL_SP * density
                assertTrue(
                    "fontScale=$fontScale「${key.label}」被缩到 ${button.textSize}px，" +
                        "比默认字号的 $baselinePx px 还小",
                    button.textSize >= baselinePx - 0.5f,
                )
                if (fontScale <= 1f) {
                    assertEquals(
                        "fontScale=$fontScale「${key.label}」本来就放得下，不该缩",
                        KeyboardPad.LABEL_SP.toDouble(), s.panel.pad.labelSp(key.id).toDouble(), 0.26,
                    )
                }
                if (key.id == "home") {
                    fitLog.append(
                        "fs=$fontScale home=" + s.panel.pad.labelSp(key.id) + "sp(" + button.textSize +
                            "px) room=" + room + "px need=" + textWidth + "px; ",
                    )
                }
            }
        }
        println(fitLog.toString())
    }

    // ---------- 输入框语义 ----------

    @Test
    fun `输入框是多行且回车不是 action`() {
        val s = stage()
        assertEquals(
            InputType.TYPE_CLASS_TEXT,
            s.panel.field.inputType and InputType.TYPE_MASK_CLASS,
        )
        assertNotEquals(
            "没有 TYPE_TEXT_FLAG_MULTI_LINE，回车会被 IME 当 action",
            0, s.panel.field.inputType and InputType.TYPE_TEXT_FLAG_MULTI_LINE,
        )
        assertNotEquals(
            "imeOptions 必须带 IME_FLAG_NO_ENTER_ACTION",
            0, s.panel.field.imeOptions and EditorInfo.IME_FLAG_NO_ENTER_ACTION,
        )
        assertTrue("至少要能显示一行", s.panel.field.minLines >= 1)
    }

    @Test
    fun `输入框让输入法能组词（中文能上屏）`() {
        // 草稿是发出去的东西，但「输入法组词」不等于「改写草稿」：拼音组合、候选上屏
        // 是用户产生中文的唯一入口。2026-12-21 为治英文自动改写加了 VISIBLE_PASSWORD，
        // 结果输入法按密码框处理——搜狗连中/英切换项都不显示，中文永远进不来
        // （2026-12-28 真机复现：用户报「无法切换中文」）。防改写靠 NO_SUGGESTIONS
        // 与发送前的组词拦截，不靠密码变体。
        val s = stage()
        assertEquals(
            "密码变体会让输入法关闭组词与候选（中文必死）",
            0, s.panel.field.inputType and InputType.TYPE_TEXT_VARIATION_VISIBLE_PASSWORD,
        )
        assertEquals(
            InputType.TYPE_CLASS_TEXT,
            s.panel.field.inputType and InputType.TYPE_MASK_CLASS,
        )
        assertNotEquals(
            "没有 TYPE_TEXT_FLAG_MULTI_LINE，回车会被 IME 当 action",
            0, s.panel.field.inputType and InputType.TYPE_TEXT_FLAG_MULTI_LINE,
        )
        assertNotEquals(
            "没有 TYPE_TEXT_FLAG_NO_SUGGESTIONS，英文输入会被自动纠错改写（2026-12-21）",
            0, s.panel.field.inputType and InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS,
        )
    }

    @Test
    fun `组词未上屏时点发送不发包并提示`() {
        // composing 区间里的字没有最终形态：拼音字母直接发出去，远端看到的就是
        // 「nihao」而不是「你好」——2026-12-21 的重复提交正是这一类。对齐桌面 #221
        // 的语义：composing 不算草稿，上屏（点候选）之后才进正文。
        val s = stage()
        s.panel.field.setText("abcnihao")
        s.panel.field.editableText.setSpan(
            Any(),
            3, "abcnihao".length,
            Spanned.SPAN_COMPOSING or Spanned.SPAN_EXCLUSIVE_EXCLUSIVE,
        )
        s.panel.sendButton.performClick()
        assertTrue("组词未上屏不许发送：${s.host.actions}", s.host.actions.isEmpty())
        assertTrue(
            "要告诉用户为什么没发：${s.panel.notice.text}",
            s.panel.notice.text.contains("组词"),
        )
        assertEquals("被拦下的草稿必须原样保留", "abcnihao", s.panel.draftText())
    }

    @Test
    fun `组词上屏后恢复正常发送`() {
        val s = stage()
        s.panel.field.setText("abcnihao")
        val editable = s.panel.field.editableText
        val span = Any()
        editable.setSpan(
            span, 3, "abcnihao".length,
            Spanned.SPAN_COMPOSING or Spanned.SPAN_EXCLUSIVE_EXCLUSIVE,
        )
        // 上屏 = 输入法用 commitText 把 composing 区间换成最终文本并摘掉区间标记。
        editable.replace(3, "abcnihao".length, "你好")
        editable.removeSpan(span)
        s.panel.sendButton.performClick()
        assertEquals(
            "整段含非 ASCII → 走文本通道按序发出",
            listOf("text:abc你好"),
            s.host.actions,
        )
        assertEquals("发送成功后输入框清空", "", s.panel.draftText())
    }

    // ---------- 用例①：编辑期零发送 ----------

    @Test
    fun `打字期间一次都不发送`() {
        val s = stage()
        s.panel.field.setText("ab")
        s.panel.field.append("\n")
        s.panel.field.append("cd")
        assertTrue("编辑期一个包都不许发：${s.host.actions}", s.host.actions.isEmpty())
        assertEquals("草稿必须按顺序累积", "ab\ncd", s.panel.draftText())
    }

    // ---------- 用例②：点发送后逐字符、按序、换行正确 ----------

    @Test
    fun `点发送才发送，逐字符按序且换行是 Enter`() {
        val s = stage()
        s.panel.field.setText("ab")
        s.panel.field.append("\n")
        s.panel.sendButton.performClick()

        val a = ScanCodes.forChar('a')!!.first
        val b = ScanCodes.forChar('b')!!.first
        val enter = ScanCodes.forChar('\n')!!.first
        assertEquals(
            "点发送后按文本顺序逐字符发出，换行是 Enter",
            listOf(
                "$a:down", "$a:up",
                "$b:down", "$b:up",
                "$enter:down", "$enter:up",
            ),
            s.host.actions,
        )
    }

    // ---------- 用例③：发送成功后输入框为空 ----------

    @Test
    fun `发送成功后输入框清空并给出提示`() {
        val s = stage()
        s.panel.field.setText("echo hi")
        s.panel.sendButton.performClick()
        assertEquals("发送成功后输入框必须清空", "", s.panel.draftText())
        assertEquals("", s.panel.field.text.toString())
        assertEquals(View.VISIBLE, s.panel.notice.visibility)
        assertTrue("成功提示要写清发了几个字：${s.panel.notice.text}", s.panel.notice.text.contains("已发送 7"))
    }

    // ---------- 用例④：发送失败保留文字 + 可见提示 ----------

    @Test
    fun `发送失败保留未发出的部分并给出红色提示`() {
        val s = stage(failAt = 1)
        s.panel.field.setText("abc")
        s.panel.sendButton.performClick()
        assertEquals("失败后必须保留没发出去的部分", "bc", s.panel.draftText())
        assertEquals("bc", s.panel.field.text.toString())
        assertEquals(View.VISIBLE, s.panel.notice.visibility)
        assertTrue(s.panel.notice.text.contains("发送失败"))
        assertEquals(UiPalette.DANGER_INK_ARGB, s.panel.notice.currentTextColor)
    }

    @Test
    fun `空输入点发送不发包但要有回音`() {
        val s = stage()
        s.panel.sendButton.performClick()
        assertTrue(s.host.actions.isEmpty())
        assertTrue("空输入也要说一句", s.panel.notice.text.contains("空"))
    }

    @Test
    fun `断线清空草稿不发包`() {
        val s = stage()
        s.panel.field.setText("abc")
        s.panel.clearDraft()
        assertEquals("", s.panel.draftText())
        assertEquals(View.GONE, s.panel.notice.visibility)
        assertTrue("清空草稿不许发包", s.host.actions.isEmpty())
    }

    @Test
    fun `清空后再写不发包`() {
        val s = stage()
        s.panel.field.setText("abc")
        s.panel.clearDraft()
        s.panel.field.setText("xyz")
        assertEquals("清空之后的写入要从空草稿长出来", "xyz", s.panel.draftText())
        assertTrue("全程不许发包", s.host.actions.isEmpty())
    }

    @Test
    fun `按特殊键与锁存键各自回报`() {
        val s = stage()
        s.panel.keyButtons.getValue("home").performClick()
        s.panel.keyButtons.getValue("ctrl").performClick()
        assertEquals(listOf("home"), s.host.actionKeys)
        assertEquals(listOf("ctrl"), s.host.toggles)
        s.panel.pad.refreshLatches(setOf(KeyboardPad.SPECIAL_KEYS.first { it.id == "ctrl" }.scanCode))
    }

    // ---------- 拖动 ----------

    @Test
    fun `阈值内不拖、越过阈值跟手、拖出屏幕被夹住`() {
        val s = stage()
        assertTrue("先确认面板已经摆好", s.panel.width > 0)

        fun event(action: Int, x: Float, y: Float): MotionEvent =
            MotionEvent.obtain(0L, 0L, action, x, y, 0)

        val startTop = (s.panel.layoutParams as FrameLayout.LayoutParams).topMargin
        assertFalse(
            "按下不许接管（不然按键收不到点击）",
            s.panel.onInterceptTouchEvent(event(MotionEvent.ACTION_DOWN, 400f, 900f)),
        )
        assertFalse("5dp 的抖动不算拖", s.panel.onInterceptTouchEvent(event(MotionEvent.ACTION_MOVE, 404f, 890f)))
        assertEquals("阈值内位置不许动", startTop, (s.panel.layoutParams as FrameLayout.LayoutParams).topMargin)

        // 横向在 360dp 上几乎没有行程（面板 344dp 宽），所以按纵向量「跟手」。
        assertTrue("越过阈值要接管", s.panel.onInterceptTouchEvent(event(MotionEvent.ACTION_MOVE, 404f, 700f)))
        s.panel.onTouchEvent(event(MotionEvent.ACTION_MOVE, 404f, 700f))
        val moved = (s.panel.layoutParams as FrameLayout.LayoutParams).topMargin
        assertEquals("向上拖 100dp 面板就跟 100dp", startTop - px(100), moved)
        s.panel.onTouchEvent(event(MotionEvent.ACTION_UP, 404f, 700f))
        assertEquals("松手要回报一次（宿主据此落盘）", 1, s.host.dragged)

        // 拖出屏幕：至少留 48dp 可见。
        s.panel.movePanelTo(-100000, -100000)
        val farLeft = s.panel.layoutParams as FrameLayout.LayoutParams
        assertTrue(
            "左边至少露出 48dp，实际 ${s.panel.width + farLeft.leftMargin} px",
            s.panel.width + farLeft.leftMargin >= px(KeyboardShelf.MIN_VISIBLE_DP),
        )
        s.panel.movePanelTo(100000, 100000)
        val farRight = s.panel.layoutParams as FrameLayout.LayoutParams
        assertEquals("贴右极限：整块可见", px(360) - s.panel.width, farRight.leftMargin)
        assertEquals(
            "贴下极限：底边压在底栏上方的缝里",
            px(640) - KeyboardShelf.bottomInsetPx(density) - s.panel.height,
            farRight.topMargin,
        )
    }

    // ---------- 渲染：两张图 ----------

    @Test
    fun `渲染默认位置与拖到上中部的两帧`() {
        val out = File("build/renders/COL-265")
        out.mkdirs()
        val sizes = StringBuilder("density=" + density + " px/dp\n")

        val first = stage()
        first.panel.field.setText("echo hi")
        first.panel.field.append("\n")
        first.panel.field.append("ls -la")
        drawStage(first, File(out, "01-default.png"))
        val firstLp = first.panel.layoutParams as FrameLayout.LayoutParams
        sizes.append(
            "default panel=" + first.panel.width + "x" + first.panel.height + "px (" +
                first.panel.width / density + "x" + first.panel.height / density + "dp) left=" +
                firstLp.leftMargin + " top=" + firstLp.topMargin + "\n",
        )
        for (row in KeyboardPad.SPECIAL_ROWS) {
            for (key in row) {
                if (key.blank) continue
                val b = first.panel.keyButtons.getValue(key.id)
                sizes.append(
                    "key " + key.label + ": " + b.width + "x" + b.height + "px = " +
                        b.width / density + "x" + b.height / density + "dp\n",
                )
            }
        }

        val second = stage(expandFunctions = true)
        second.panel.field.setText("ipconfig /all")
        second.panel.field.append("\n")
        second.panel.field.append("ping 10.0.0.2")
        // 拖到上中部：横向居中、纵向 18%。
        second.panel.movePanelTo((px(360) - second.panel.width) / 2, (px(640) * 0.18f).toInt())
        drawStage(second, File(out, "02-dragged-upper.png"))
        val lp = second.panel.layoutParams as FrameLayout.LayoutParams
        assertTrue("第二帧必须比默认位置更靠上", lp.topMargin < firstLp.topMargin)
        assertTrue("功能键区已展开", second.panel.pad.functionPageShown())
        sizes.append(
            "dragged panel left=" + lp.leftMargin + " top=" + lp.topMargin + " height=" +
                second.panel.height / density + "dp (功能键已展开)\n",
        )
        File(out, "sizes.txt").writeText(sizes.toString())
        println(sizes.toString())
    }

    // ---------- 直连输入（C 融合第二步） ----------

    @Test
    fun `修饰键条标签点一下回缓冲面板`() {
        val bar = ModifierBarView(context())
        assertNotNull("键条左侧必须有「直连」状态标签，点它回缓冲面板", findViewByText(bar, "直连"))
        var switched = 0
        bar.onSwitchBack = { switched++ }
        findViewByText(bar, "直连")!!.performClick()
        assertEquals(1, switched)
    }

    @Test
    fun `缓冲面板退格与回车在草稿非空时只编辑本地草稿`() {
        // 457 一轮反馈：缓冲里有字时点 ⌫/⏎，用户预期是编辑缓冲，绝不能单独漏到远端
        // （远端先被删了字/换了行，缓冲里的字却还在 —— 两边立刻错位）。空草稿才走远端。
        val s = stage()
        s.panel.field.setText("ab")
        s.panel.keyButtons.getValue("backspace").performClick()
        assertEquals("退格编辑的是本地草稿", "a", s.panel.draftText())
        assertEquals("草稿非空时 ⌫ 不发包", emptyList<String>(), s.host.actions)
        s.panel.keyButtons.getValue("enter").performClick()
        assertEquals("回车追加换行进草稿", "a\n", s.panel.draftText())
        assertEquals(emptyList<String>(), s.host.actions)
    }

    @Test
    fun `缓冲面板空草稿时退格与回车照旧发远端`() {
        val s = stage()
        s.panel.keyButtons.getValue("enter").performClick()
        s.panel.keyButtons.getValue("backspace").performClick()
        assertEquals(
            "空草稿 = 裸键仍是合法远端键（原样走 onActionKey）",
            listOf("enter", "backspace"),
            s.host.actionKeys,
        )
        assertEquals("没进缓冲", "", s.panel.draftText())
    }

    @Test
    fun `面板头部有直连开关并回调宿主`() {
        val s = stage()
        val toggle = findViewByText(s.panel, "直连")
        assertNotNull("头部必须有「直连」入口（缓冲/直连两种模式一个开关）", toggle)
        toggle!!.performClick()
        assertEquals(listOf(true), s.host.directToggles)
    }

    @Test
    fun `修饰键条四颗粘滞键同表同回调且高亮随锁存`() {
        val bar = ModifierBarView(context())
        bar.measure(
            View.MeasureSpec.makeMeasureSpec(px(344), View.MeasureSpec.EXACTLY),
            View.MeasureSpec.makeMeasureSpec(0, View.MeasureSpec.UNSPECIFIED),
        )
        assertEquals("Ctrl/Win/Alt/Shift 四颗，顺序即屏上顺序", listOf("ctrl", "win", "alt", "shift"), bar.buttons.keys.toList())
        for (id in ModifierBarView.BAR_KEY_IDS) {
            val key = KeyboardPad.SPECIAL_KEYS.first { it.id == id }
            assertEquals("条上的键读同一份键位表", key.label, bar.buttons.getValue(id).text.toString())
            assertEquals(key.description, bar.buttons.getValue(id).contentDescription)
        }
        val pressed = ArrayList<String>()
        bar.onKey = { key -> pressed.add(key.id) }
        bar.buttons.getValue("win").performClick()
        assertEquals(listOf("win"), pressed)
        val plain = bar.buttons.getValue("ctrl").background
        bar.refreshLatches(setOf(ScanCodes.LEFT_CTRL))
        assertNotSame("锁存后 ctrl 的底必须换成强调色那一份（与面板同一份投影）", plain, bar.buttons.getValue("ctrl").background)
    }

    @Test
    fun `直连键条常驻特殊键与键位展开且点击不抢输入框焦点`() {
        val ctx = context()
        val root = FrameLayout(ctx)
        val field = EditText(ctx).apply { isFocusableInTouchMode = true }
        root.addView(field, FrameLayout.LayoutParams(px(1), px(1)))
        val bar = ModifierBarView(ctx)
        root.addView(bar, FrameLayout.LayoutParams(px(360), ViewGroup.LayoutParams.WRAP_CONTENT))
        root.measure(
            View.MeasureSpec.makeMeasureSpec(px(360), View.MeasureSpec.EXACTLY),
            View.MeasureSpec.makeMeasureSpec(px(640), View.MeasureSpec.EXACTLY),
        )
        root.layout(0, 0, px(360), px(640))
        assertTrue("隐形输入框先拿住焦点", field.requestFocus())
        assertTrue(field.hasFocus())

        val pressed = ArrayList<String>()
        bar.onKey = { key -> pressed.add(key.id) }
        assertEquals(
            "常驻特殊键按屏上顺序：Esc/Tab/方向/Home/End/PgUp/PgDn/Del",
            listOf("esc", "tab", "left", "up", "down", "right", "home", "end", "pgup", "pgdn", "del"),
            ModifierBarView.BAR_SPECIAL_KEY_IDS,
        )
        for (id in ModifierBarView.BAR_SPECIAL_KEY_IDS) {
            val key = KeyboardPad.SPECIAL_KEYS.first { it.id == id }
            val button = bar.specialButtons.getValue(id)
            assertEquals("特殊键读同一份键位表", key.label, button.text.toString())
            assertEquals(key.description, button.contentDescription)
            button.performClick()
        }
        assertEquals(ModifierBarView.BAR_SPECIAL_KEY_IDS, pressed)
        assertTrue("点特殊键后焦点必须仍在隐形输入框（否则系统 IME 会收起）", field.hasFocus())

        findViewByText(bar, "键位 ▾")!!.performClick()
        assertTrue("「键位」展开后露出 F1–F12 等键", bar.moreShown())
        for (id in ModifierBarView.BAR_MORE_KEY_IDS + KeyboardPad.FUNCTION_KEYS.map { it.id }) {
            assertTrue("键位展开区缺 $id", bar.specialButtons.containsKey(id))
        }
        bar.specialButtons.getValue("ins").performClick()
        bar.specialButtons.getValue("f1").performClick()
        bar.specialButtons.getValue("f12").performClick()
        assertEquals(ModifierBarView.BAR_SPECIAL_KEY_IDS + listOf("ins", "f1", "f12"), pressed)
        for (button in bar.buttons.values + bar.specialButtons.values) {
            assertFalse("键条按钮不许可获焦：会抢走隐形输入框焦点、收起 IME", button.isFocusable)
            assertFalse("键条按钮不许可获焦（触屏模式）", button.isFocusableInTouchMode)
        }
        assertTrue("展开后点键也不许抢走焦点", field.hasFocus())
    }

    @Test
    fun `竖屏360dp直连键条主行可横滑且高度不压画面`() {
        val bar = ModifierBarView(context())
        val width = px(360)
        bar.measure(
            View.MeasureSpec.makeMeasureSpec(width, View.MeasureSpec.EXACTLY),
            View.MeasureSpec.makeMeasureSpec(0, View.MeasureSpec.UNSPECIFIED),
        )
        assertTrue("收起时键条高度不得超过 56dp：${bar.measuredHeight}px", bar.measuredHeight <= px(56))
        val scroll = bar.getChildAt(0) as android.widget.HorizontalScrollView
        val row = scroll.getChildAt(0)
        assertTrue("15 颗常驻键必须放在可横滑的主行里（360dp 放不下）", row.measuredWidth > width)
        findViewByText(bar, "键位 ▾")!!.performClick()
        bar.measure(
            View.MeasureSpec.makeMeasureSpec(width, View.MeasureSpec.EXACTLY),
            View.MeasureSpec.makeMeasureSpec(0, View.MeasureSpec.UNSPECIFIED),
        )
        assertTrue("展开键位后高度不得超过 200dp：${bar.measuredHeight}px", bar.measuredHeight <= px(200))
    }

    @Test
    fun `直连落点不吃画面触控（手势 passthrough）`() {
        val ctx = context()
        val root = FrameLayout(ctx)
        val pad = InputPadView(ctx)
        val events = ArrayList<String>()
        pad.onTrack = { _, _ -> events.add("track") }
        root.addView(pad, FrameLayout.LayoutParams(px(360), px(640)))
        // 与 buildDirectIme 同款：1dp 透明落点压在输入面上方（左上角）。
        val field = EditText(ctx).apply {
            alpha = 0f
            isFocusableInTouchMode = false
            layoutParams = FrameLayout.LayoutParams(px(1), px(1))
        }
        root.addView(field)
        root.measure(
            View.MeasureSpec.makeMeasureSpec(px(360), View.MeasureSpec.EXACTLY),
            View.MeasureSpec.makeMeasureSpec(px(640), View.MeasureSpec.EXACTLY),
        )
        root.layout(0, 0, px(360), px(640))
        // 画面中央按一下：隐形落点不许拦截，触摸必须整段落到输入面（单指移动/缩放照常）。
        root.dispatchTouchEvent(MotionEvent.obtain(0L, 0L, MotionEvent.ACTION_DOWN, 180f, 320f, 0))
        assertTrue("输入面必须收到触摸：$events", events.contains("track"))
    }

    /** 按文本找按钮（头部开关没有 id，遍历控件树找一次）。 */
    private fun findViewByText(root: View, text: String): View? {
        if (root is TextView && root.text.toString() == text) return root
        if (root is ViewGroup) {
            for (index in 0 until root.childCount) {
                findViewByText(root.getChildAt(index), text)?.let { return it }
            }
        }
        return null
    }

    /** 画一帧：模拟的远端画面底 + 面板本身；并断言画布上真的有非底色的像素。 */
    private fun drawStage(s: Stage, file: File) {
        val backdrop = Color.rgb(0x2E, 0x34, 0x3C)
        val bitmap = Bitmap.createBitmap(px(360), px(640), Bitmap.Config.ARGB_8888)
        val canvas = Canvas(bitmap)
        // 「远端桌面」用典型深灰底 + 两块窗口示意：避免把面板画在一张纯色图上。
        canvas.drawColor(backdrop)
        val window = Paint().apply { color = Color.rgb(0x3C, 0x44, 0x4E) }
        canvas.drawRect(0f, 0f, px(360).toFloat(), px(72).toFloat(), window)
        canvas.drawRect(px(24).toFloat(), px(120).toFloat(), px(336).toFloat(), px(320).toFloat(), window)
        canvas.translate(s.panel.left.toFloat(), s.panel.top.toFloat())
        s.panel.draw(canvas)
        canvas.translate(-s.panel.left.toFloat(), -s.panel.top.toFloat())

        var panelPixels = 0
        for (y in s.panel.top until minOf(s.panel.top + s.panel.height, bitmap.height) step 3) {
            for (x in s.panel.left until minOf(s.panel.left + s.panel.width, bitmap.width) step 3) {
                if (bitmap.getPixel(x, y) != backdrop) panelPixels++
            }
        }
        assertTrue("面板没画到画布上", panelPixels > 200)
        file.outputStream().use { bitmap.compress(Bitmap.CompressFormat.PNG, 100, it) }
        assertTrue("PNG 太小，可能是空图：" + file, file.length() > 4_000)
        println("render " + file.name + " bytes=" + file.length() + " panelPixels=" + panelPixels)
    }
}
