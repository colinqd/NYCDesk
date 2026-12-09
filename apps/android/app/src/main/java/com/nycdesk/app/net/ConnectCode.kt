package com.nycdesk.app.net

/**
 * 「一个连接串就能连」的输入解析（`DOC/plan/trust-bootstrap-2026-12-03.md` §2/§3）。
 *
 * 用户面前只有一个输入框，它能接三种东西：
 *   - `ABCD-1234`（只有码）        → 用**当前选中的服务器**；
 *   - `ABCD-1234@host:port`        → 用串里的服务器，并把它记进服务器列表；
 *   - 二维码（内容就是上面那条串） → 扫码后走同一条路径（本文件不碰相机）。
 *
 * 为什么规范化放在这里而不是各调用点：配对码在**服务端与宿主存的都是规范化后的形式**，
 * 客户端只要有一处忘了折叠大小写，用户看到的就是「码明明对，配对失败」。所以判定只有一份，
 * 显示用 [display]、送上门用 [normalize]，两者都不许在别处另写一套。
 *
 * 纯 Kotlin（只用 [EndpointConfig] 的校验），JVM 单测可直接跑。
 */
object ConnectCode {

    /**
     * 配对码字符集：去掉了 `0/O/1/I/L` 这类手抄会错的字符（§3）。
     * 熵 31^8 ≈ 2^39.6，配合 SRP + 在线限速，在线猜码不可行。
     *
     * 方案原文的字符集字面量里漏带了 `L`（写成 `…GHJKLMN…` 会得到 32 个字符，与同段的
     * 「31^8」对不上）；这里按「去掉 `0/O/1/I/L` 后 31 个」取，与熵的口径一致。
     */
    const val ALPHABET = "23456789ABCDEFGHJKMNPQRSTUVWXYZ"

    /** 生成/展示用的长度（只影响我们自己生成的码，不约束用户手输）。 */
    const val CODE_LENGTH = 8

    /**
     * 受理的最小长度（用户 2026-12-09 定）：规范化后 ≥ 6 即合法，**没有上限、字符不限**。
     *
     * 改前是「必须 6 或 8 位、只收 A-Z0-9」，而桌面设置页又是 `^[0-9]{6}$` —— 三种要求互相
     * 矛盾，用户设的码能不能用取决于从哪条路设的。现在三端只有一条：够 6 位就行。
     */
    const val MIN_LENGTH = 6

    /** 展示分组：`ABCD-1234`。4 位一组，手抄时不容易串行。 */
    const val GROUP = 4

    /** 输入格式错误的提示（文案直接给用户看，必须说清「应该长什么样」）。 */
    class FormatException(message: String) : Exception(message)

    /** 一台信令服务器。host 是主机名或 IPv4，port 是 1..65535。 */
    data class Server(val host: String, val port: Int) {
        val addr: String get() = "$host:$port"
    }

    /**
     * 一次解析的结果。
     *
     * [code] 与 [server] 各自可以为 null：只给码时 server 交给「当前选中的服务器」，
     * 只给地址时 code 由调用方从别处取（高级区里的配对码输入框）。**两者都为 null**
     * 表示输入为空——那是「用界面上已有的值」，不是错误。
     */
    data class Parsed(val code: String?, val server: Server?) {
        val carriesServer: Boolean get() = server != null
    }

    /** 规范化：去空白与连字符，再转大写。旧 6 位数字码走同一条（数字大写不变）。 */
    fun normalize(raw: String): String = buildString(raw.length) {
        for (ch in raw) {
            if (ch == '-' || ch.isWhitespace()) continue
            append(ch.uppercaseChar())
        }
    }

    /**
     * 规范化后的串是不是一个可用的码：长度 ≥ [MIN_LENGTH]，字符不限。
     *
     * **生成严格、受理宽松**：
     *   - 生成/展示用 [ALPHABET]（31 个，去掉 `0/O/1/I/L`），抄写不容易错；
     *   - 受理层不判字符集：码是与宿主存的值逐字符相等，不是靠字符集算概率。判「这个字符
     *     不该出现」只会把能连的码挡在门外，而用户看不出差别。
     */
    fun isValid(normalized: String): Boolean = normalized.length >= MIN_LENGTH

    /**
     * 展示形态：8 位码带连字符分组（`ABCD-2345`），短码原样。
     *
     * 分组是给**人抄**用的：4-4 比 8 位连写少一半抄错。6 位旧码宿主那边本来就是连写的，
     * 多插一个连字符反而对不上它打印出来的样子。
     */
    fun display(normalized: String): String =
        if (normalized.length == CODE_LENGTH) {
            normalized.chunked(GROUP).joinToString("-")
        } else {
            normalized
        }

    /** 校验失败时给用户的「应该长什么样」——只有一处文案，避免三处各说各的。 */
    fun expectedForm(): String =
        "配对码应为 $MIN_LENGTH 位以上（字母、数字、特殊字符都可以；空格与连字符不计入，" +
            "大小写不限）"

    /**
     * 解析整个输入框。
     *
     * 以**最后一个** `@` 分隔：之前是码、之后是 `host:port`。用最后一个而不是「只允许一个」，
     * 是因为受理侧现在允许特殊字符（`@` 也在内），码里带 `@` 时必须仍能解析；而地址里不允许
     * 出现 `@`（[EndpointConfig] 的 host 校验也不接受它），所以最后一个 `@` 一定是分隔符。
     */
    fun parse(raw: String): Parsed {
        val text = raw.trim()
        if (text.isEmpty()) return Parsed(null, null)

        val at = text.lastIndexOf('@')
        val codePart = if (at >= 0) text.substring(0, at) else text
        // 码里允许 `@`，但它与「码@地址」的写法会撞车：两段里都有 @ 时无法判断哪一个是分隔符。
        // 不猜（猜错就是「拿别人的码去连一台机器」），直接要用户分开填。
        if (codePart.contains('@')) {
            throw FormatException("连接串里有多个 @：码里带 @ 时请把码与地址分开填")
        }
        val serverPart = if (at >= 0) text.substring(at + 1) else null

        val code = normalize(codePart)
        if (code.isEmpty()) {
            // `@host:port` 没有码：连接串的两种输入都必须带码（见 §2 的表），
            // 没有码那个串本身就没有意义，不要拿界面上残留的旧码去凑。
            throw FormatException("连接串缺少配对码：应该是「配对码@主机:端口」")
        }
        if (!isValid(code)) {
            throw FormatException("配对码格式不对（$code）：${expectedForm()}")
        }
        return Parsed(code, serverPart?.let { parseServer(it, wholeString = true) })
    }

    /**
     * 只解析服务器部分（「添加服务器」对话框用）。
     *
     * 整条连接串也接受：用户往往是把宿主打印的串整段粘进来，让他先删掉前半段毫无必要。
     */
    fun parseServerText(raw: String): Server {
        val text = raw.trim()
        if (text.isEmpty()) throw FormatException("请输入服务器地址：主机:端口")
        if (text.contains('@')) {
            return parse(text).server
                ?: throw FormatException("连接串里没有服务器：应该是「配对码@主机:端口」")
        }
        return parseServer(text, wholeString = false)
    }

    private fun parseServer(text: String, wholeString: Boolean): Server {
        val value = text.trim()
        if (value.isEmpty()) {
            throw FormatException(if (wholeString) "连接串缺少服务器：应该是「配对码@主机:端口」" else "请输入服务器地址：主机:端口")
        }
        // 从最后一个冒号切：IPv4 与主机名都不带冒号，所以最后一个冒号必是端口分隔符。
        val colon = value.lastIndexOf(':')
        if (colon <= 0 || colon == value.length - 1) {
            throw FormatException("服务器地址缺少端口：应为 主机:端口（例如 nyc.example.com:8443）")
        }
        val host = value.substring(0, colon)
        val port = value.substring(colon + 1).toIntOrNull()
            ?: throw FormatException("服务器端口不是数字：${value.substring(colon + 1)}")
        if (port !in 1..65535) throw FormatException("服务器端口越界（1..65535）：$port")
        try {
            EndpointConfig.validate(EndpointConfig.Endpoint(host, port))
        } catch (e: EndpointConfig.ConfigException) {
            throw FormatException("服务器地址不合法：${e.message}")
        }
        return Server(host, port)
    }
}
