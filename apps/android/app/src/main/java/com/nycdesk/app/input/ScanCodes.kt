package com.nycdesk.app.input

/**
 * PC/AT Set-1 扫描码表与字符映射（纯 Kotlin，零 `android.*` 依赖）。
 *
 * # 为什么软键盘输入要转扫描码，而不是直接发文本
 *
 * 英文/数字/符号这些**能由键盘直接产生的字符**必须走按键通道（`session.input`
 * kind=Key），不能走文本通道——原因有两个：
 *   1. 语义不同。远端应用需要看到的是「按了 Shift+A」而不是「插入字符 A」：
 *      编辑器据此触发快捷键、自动缩进、输入法状态切换；纯文本插入会让这些都失效。
 *   2. 组合键要靠按键通道。Ctrl+C 没有对应字符，只能发按键。
 *
 * 而**中文等无法由键盘布局产生的字符**必须走文本通道（`session.text`），因为扫描码
 * 只能表达「哪个物理键」，表达不了「哪个汉字」。两条通道各管一段，见 [isTypableAscii]。
 *
 * # E0 扩展位
 *
 * 方向键、右侧 Ctrl/Alt、小键盘 Enter 等在 Set-1 里是 `E0 xx` 两字节序列。协议用
 * `0x0100`（bit8）表示这个前缀。**漏掉会被注入成小键盘数字**：方向左 E0 4B 漏成 4B
 * 就是小键盘 4，光标不动反而在数字键上乱敲——这是最难查的一类 bug。
 */
object ScanCodes {
    /** E0 前缀位（协议约定 bit8，与桌面端 scancodeExtendedBit 同值）。 */
    const val EXTENDED: Int = 0x0100

    const val ENTER: Int = 0x1C
    const val ESCAPE: Int = 0x01
    const val BACKSPACE: Int = 0x0E
    const val TAB: Int = 0x0F
    const val SPACE: Int = 0x39
    const val LEFT_SHIFT: Int = 0x2A
    const val LEFT_CTRL: Int = 0x1D
    const val LEFT_ALT: Int = 0x38

    const val ARROW_LEFT: Int = 0x4B or EXTENDED
    const val ARROW_RIGHT: Int = 0x4D or EXTENDED
    const val ARROW_UP: Int = 0x48 or EXTENDED
    const val ARROW_DOWN: Int = 0x50 or EXTENDED
    const val HOME: Int = 0x47 or EXTENDED
    const val END: Int = 0x4F or EXTENDED
    const val PAGE_UP: Int = 0x49 or EXTENDED
    const val PAGE_DOWN: Int = 0x51 or EXTENDED
    const val INSERT: Int = 0x52 or EXTENDED
    const val DELETE: Int = 0x53 or EXTENDED
    const val NUMPAD_ENTER: Int = 0x1C or EXTENDED

    /** 左 Windows / Super 键（COL-265 键盘面板）：Set-1 里是 `E0 5B`，漏掉 E0 会落到 5B 那个空码上。 */
    const val LEFT_WIN: Int = 0x5B or EXTENDED

    /**
     * 功能键 F1–F12 的 Set-1 扫描码。
     *
     * **不是**连续 12 个：F1–F10 是 `0x3B..0x44`，而 F11/F12 跳到了 `0x57`/`0x58`
     * （7010/PCI 时代的遗留排布）。照「0x3A + n」写公式会在 F11/F12 上落到 `0x45/0x46`
     * ——那两个码位在 Set-1 里根本不存在，远端什么都不会收到，也不会报错。
     * 这条是 `TextDiffPlannerTest` 里按码位逐条钉住的。
     */
    private val FUNCTION_CODES: List<Int> =
        listOf(0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x40, 0x41, 0x42, 0x43, 0x44, 0x57, 0x58)

    /** 第 [number] 个功能键（1..12）的扫描码。 */
    fun function(number: Int): Int {
        require(number in 1..12) { "功能键只有 F1..F12，收到 F$number" }
        return FUNCTION_CODES[number - 1]
    }

    /**
     * 字符 → (扫描码, 是否需要 Shift)。
     *
     * 只收「能被标准 US 布局键盘直接打出来」的字符。中文、emoji 不在这里——它们
     * 必须走文本通道，见 [isTypableAscii]。
     *
     * 表按字符查而不是按键查：软键盘给的是字符（用户在软键盘上点了「@」），
     * 而协议要的是物理键 + 修饰键状态，所以必须反查。
     */
    private val charToScan: Map<Char, Pair<Int, Boolean>> = buildMap {
        // 字母：小写无 Shift，大写需 Shift（同一扫描码）。
        val letters = mapOf(
            'a' to 0x1E, 'b' to 0x30, 'c' to 0x2E, 'd' to 0x20, 'e' to 0x12,
            'f' to 0x21, 'g' to 0x22, 'h' to 0x23, 'i' to 0x17, 'j' to 0x24,
            'k' to 0x25, 'l' to 0x26, 'm' to 0x32, 'n' to 0x31, 'o' to 0x18,
            'p' to 0x19, 'q' to 0x10, 'r' to 0x13, 's' to 0x1F, 't' to 0x14,
            'u' to 0x16, 'v' to 0x2F, 'w' to 0x11, 'x' to 0x2D, 'y' to 0x15,
            'z' to 0x2C,
        )
        for ((ch, scan) in letters) {
            put(ch, scan to false)
            put(ch.uppercaseChar(), scan to true)
        }
        // 数字行：1..9 在 0x02..0x0A，0 在 0x0B。
        val digits = "1234567890"
        for ((index, ch) in digits.withIndex()) {
            val scan = if (ch == '0') 0x0B else 0x02 + index
            put(ch, scan to false)
        }
        // 数字行的 Shift 符号（US 布局）。
        val shifted = mapOf(
            '!' to 0x02, '@' to 0x03, '#' to 0x04, '$' to 0x05, '%' to 0x06,
            '^' to 0x07, '&' to 0x08, '*' to 0x09, '(' to 0x0A, ')' to 0x0B,
        )
        for ((ch, scan) in shifted) put(ch, scan to true)
        // 标点（US 布局）。分号/引号/括号等在不同布局下位置不同，这是已知限制：
        // 远端若用非 US 布局，符号会落到相邻键上。文字本身仍然正确（走文本通道），
        // 这里只影响「当作按键发」的符号，属于可接受偏差。
        put(' ', SPACE to false)
        put('\n', ENTER to false)
        put('\t', TAB to false)
        put('-', 0x0C to false); put('_', 0x0C to true)
        put('=', 0x0D to false); put('+', 0x0D to true)
        put('[', 0x1A to false); put('{', 0x1A to true)
        put(']', 0x1B to false); put('}', 0x1B to true)
        put('\\', 0x2B to false); put('|', 0x2B to true)
        put(';', 0x27 to false); put(':', 0x27 to true)
        put('\'', 0x28 to false); put('"', 0x28 to true)
        put('`', 0x29 to false); put('~', 0x29 to true)
        put(',', 0x33 to false); put('<', 0x33 to true)
        put('.', 0x34 to false); put('>', 0x34 to true)
        put('/', 0x35 to false); put('?', 0x35 to true)
    }

    /** 该字符能否表示为「按键 + 修饰键」；false 表示必须走文本通道。 */
    fun isTypableAscii(ch: Char): Boolean = charToScan.containsKey(ch)

    /** 查询字符对应的扫描码与是否需要 Shift；不可表示时返回 null。 */
    fun forChar(ch: Char): Pair<Int, Boolean>? = charToScan[ch]

    /**
     * 把一段文本拆成「按键操作序列」。
     *
     * 返回 null 表示这段文本含有无法用按键表达的字符（中文、emoji 等），
     * 调用方应整段改走文本通道，**不要**部分按键 + 部分文本混发——混发会让
     * 字符顺序在两条通道之间错乱（文本是整段投递，按键是逐条投递）。
     */
    fun planForText(text: String): List<KeyStroke>? {
        val plan = ArrayList<KeyStroke>(text.length)
        for (ch in text) {
            val entry = charToScan[ch] ?: return null
            plan.add(KeyStroke(scanCode = entry.first, shift = entry.second))
        }
        return plan
    }
}

/** 一次击键：扫描码 + 是否需要 Shift 组合。 */
data class KeyStroke(val scanCode: Int, val shift: Boolean)
