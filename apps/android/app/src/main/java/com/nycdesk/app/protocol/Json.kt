package com.nycdesk.app.protocol

/**
 * 最小 JSON 编解码（纯 Kotlin，不依赖 Android / 第三方库，保证 JVM 单测可直跑）。
 *
 * 为什么不直接复用服务端的生成物：本模块只允许写 apps/android 目录，不能改 protocol/gen 目录；
 * 而 wire 上的消息是「id + body」信封 + 若干标量字段，手写这一份最小实现足以覆盖主控端所需，
 * 且字段口径由 [Msg] 集中约束，避免散落的 JSON 字符串拼接。
 *
 * 纪律：只解析标量 / 数组 / 对象，不支持注释、尾逗号等扩展语法（与 Go encoding/json 对齐）。
 */
object Json {
    /** 解析 JSON 文本；结果为 Map<String, Any?> / List<Any?> / String / Long / Double / Boolean / null。 */
    fun parse(text: String): Any? {
        val parser = Parser(text)
        val value = parser.parseValue()
        parser.skipWhitespace()
        require(parser.atEnd()) { "JSON 尾部有多余内容 @${parser.pos()}" }
        return value
    }

    /** 把值序列化成紧凑 JSON；Map 保持插入顺序（与协议生成物的字段顺序一致）。 */
    fun stringify(value: Any?): String {
        val out = StringBuilder()
        write(value, out)
        return out.toString()
    }

    /** 构造有序对象，便于按协议字段顺序落 wire。 */
    fun obj(vararg fields: Pair<String, Any?>): Map<String, Any?> =
        linkedMapOf(*fields)

    private fun write(value: Any?, out: StringBuilder) {
        when (value) {
            null -> out.append("null")
            is String -> writeString(value, out)
            is Boolean -> out.append(if (value) "true" else "false")
            is Byte, is Short, is Int, is Long -> out.append(value.toString())
            is Float, is Double -> {
                val d = (value as Number).toDouble()
                require(!d.isNaN() && !d.isInfinite()) { "JSON 不支持非有限浮点数" }
                if (d % 1.0 == 0.0) out.append(d.toLong().toString()) else out.append(d.toString())
            }
            is Map<*, *> -> {
                out.append('{')
                var first = true
                for ((k, v) in value) {
                    if (!first) out.append(',')
                    first = false
                    writeString(k as? String ?: error("JSON 对象键必须是 String"), out)
                    out.append(':')
                    write(v, out)
                }
                out.append('}')
            }
            is Iterable<*> -> {
                out.append('[')
                var first = true
                for (item in value) {
                    if (!first) out.append(',')
                    first = false
                    write(item, out)
                }
                out.append(']')
            }
            else -> error("不支持序列化的类型: ${value.javaClass.name}")
        }
    }

    private fun writeString(s: String, out: StringBuilder) {
        out.append('"')
        for (ch in s) {
            when (ch) {
                '"' -> out.append("\\\"")
                '\\' -> out.append("\\\\")
                '\b' -> out.append("\\b")
                '\u000C' -> out.append("\\f")
                '\n' -> out.append("\\n")
                '\r' -> out.append("\\r")
                '\t' -> out.append("\\t")
                else -> if (ch.code < 0x20) {
                    out.append("\\u")
                    out.append(ch.code.toString(16).padStart(4, '0'))
                } else {
                    out.append(ch)
                }
            }
        }
        out.append('"')
    }

    private class Parser(private val text: String) {
        private var index = 0

        fun pos(): Int = index
        fun atEnd(): Boolean = index >= text.length

        fun skipWhitespace() {
            while (index < text.length && text[index] in listOf(' ', '\t', '\n', '\r')) index++
        }

        fun parseValue(): Any? {
            skipWhitespace()
            require(!atEnd()) { "JSON 意外结束" }
            return when (val ch = text[index]) {
                '{' -> parseObject()
                '[' -> parseArray()
                '"' -> parseString()
                't' -> { expect("true"); true }
                'f' -> { expect("false"); false }
                'n' -> { expect("null"); null }
                else -> if (ch == '-' || ch in '0'..'9') parseNumber()
                    else error("JSON 非法字符 '$ch' @$index")
            }
        }

        private fun expect(literal: String) {
            require(text.startsWith(literal, index)) { "JSON 期望 $literal @$index" }
            index += literal.length
        }

        private fun parseObject(): Map<String, Any?> {
            index++ // {
            val out = linkedMapOf<String, Any?>()
            skipWhitespace()
            if (index < text.length && text[index] == '}') { index++; return out }
            while (true) {
                skipWhitespace()
                require(index < text.length && text[index] == '"') { "JSON 对象键必须为字符串 @$index" }
                val key = parseString()
                skipWhitespace()
                require(index < text.length && text[index] == ':') { "JSON 对象缺少 ':' @$index" }
                index++
                out[key] = parseValue()
                skipWhitespace()
                require(index < text.length) { "JSON 对象未闭合" }
                when (text[index]) {
                    ',' -> index++
                    '}' -> { index++; return out }
                    else -> error("JSON 对象非法分隔符 @$index")
                }
            }
        }

        private fun parseArray(): List<Any?> {
            index++ // [
            val out = mutableListOf<Any?>()
            skipWhitespace()
            if (index < text.length && text[index] == ']') { index++; return out }
            while (true) {
                out.add(parseValue())
                skipWhitespace()
                require(index < text.length) { "JSON 数组未闭合" }
                when (text[index]) {
                    ',' -> index++
                    ']' -> { index++; return out }
                    else -> error("JSON 数组非法分隔符 @$index")
                }
            }
        }

        private fun parseString(): String {
            require(index < text.length && text[index] == '"') { "JSON 字符串缺少引号 @$index" }
            index++
            val out = StringBuilder()
            while (index < text.length) {
                val ch = text[index++]
                when (ch) {
                    '"' -> return out.toString()
                    '\\' -> {
                        require(index < text.length) { "JSON 转义未结束" }
                        when (val esc = text[index++]) {
                            '"', '\\', '/' -> out.append(esc)
                            'b' -> out.append('\b')
                            'f' -> out.append('\u000C')
                            'n' -> out.append('\n')
                            'r' -> out.append('\r')
                            't' -> out.append('\t')
                            'u' -> {
                                require(index + 4 <= text.length) { "JSON \\u 转义不足 4 位" }
                                out.append(text.substring(index, index + 4).toInt(16).toChar())
                                index += 4
                            }
                            else -> error("JSON 非法转义 \\$esc")
                        }
                    }
                    else -> out.append(ch)
                }
            }
            error("JSON 字符串未闭合")
        }

        private fun parseNumber(): Number {
            val start = index
            if (text[index] == '-') index++
            while (index < text.length && text[index] in '0'..'9') index++
            var floating = false
            if (index < text.length && text[index] == '.') {
                floating = true; index++
                while (index < text.length && text[index] in '0'..'9') index++
            }
            if (index < text.length && (text[index] == 'e' || text[index] == 'E')) {
                floating = true; index++
                if (index < text.length && (text[index] == '+' || text[index] == '-')) index++
                while (index < text.length && text[index] in '0'..'9') index++
            }
            val raw = text.substring(start, index)
            return if (floating) raw.toDouble() else raw.toLong()
        }
    }
}

/** 从 Json.parse 结果里按 key 读字符串（缺失/类型不符返回 null）。 */
fun Map<*, *>.str(key: String): String? = this[key] as? String

/** 从 Json.parse 结果里按 key 读整数（Long/Double 均归一为 Long）。 */
fun Map<*, *>.long(key: String): Long? = when (val v = this[key]) {
    is Number -> v.toLong()
    else -> null
}

/**
 * 从 Json.parse 结果里按 key 读浮点（Long/Double 均归一为 Double）。
 *
 * 为什么不能拿 [long] 凑合：`display.scale` 是 f32，1.25 取 long 会变成 1 ——
 * 界面上「125%」会显示成「100%」，而这正是用户判断「这块屏和那块不一样」的依据。
 */
fun Map<*, *>.dbl(key: String): Double? = when (val v = this[key]) {
    is Number -> v.toDouble()
    else -> null
}

/** 从 Json.parse 结果里按 key 读嵌套对象。 */
fun Map<*, *>.obj(key: String): Map<*, *>? = this[key] as? Map<*, *>

/** 从 Json.parse 结果里按 key 读对象数组。 */
fun Map<*, *>.objList(key: String): List<Map<*, *>> =
    (this[key] as? List<*>)?.mapNotNull { it as? Map<*, *> } ?: emptyList()
