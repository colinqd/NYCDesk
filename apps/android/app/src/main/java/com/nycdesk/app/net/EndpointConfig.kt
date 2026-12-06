package com.nycdesk.app.net

import com.nycdesk.app.protocol.Json
import com.nycdesk.app.protocol.long
import java.text.SimpleDateFormat
import java.util.Locale
import java.util.TimeZone

/**
 * 信令端点配置（`docs/endpoint-config.md` 是格式的唯一权威，本文件的判定必须与它逐字段一致）。
 *
 * 为什么要有这一层：换域名/换服务器/换端口时不该重新编译客户端。host / port / pins 绑在同一个
 * 端点对象里——pin 是服务端叶子证书的 SPKI，换服务器必然换 pin；拆成三个独立设置项，就必然出现
 * 「只改了 host、pin 还是旧的」这个中间态，表现为 TLS_PIN_MISMATCH，而运维看到的是"连不上"。
 *
 * 纯 Kotlin + [Json]（不碰 Android API），因此 JVM 单测可直接跑。
 */
object EndpointConfig {
    /** 本实现认识的 schema；不认识的版本一律拒绝。 */
    const val SCHEMA = 1L

    /** pin 上限：与 Go 的 `secure.MaxPins = 4` 一致，不许另造数字。 */
    const val MAX_PINS = 4

    /**
     * 随包内置默认：**生产端点**（`100.27.204.28:8443`，NYCD-62 部署，证书到 2029-03-02）。
     * 仍然**只有地址，没有身份**——身份来自另一份随包文件：签名 manifest
     * `assets/endpoint.manifest.json`（`pki/manifest.json` 的副本，验签公钥在 `TrustKeys`）。
     * 两者故意分开：这一层管"连到哪"，那一层管"信谁"。
     *
     * 为什么地址可以是生产值、pin 不行（W1.5）：地址写错只是连不上，改一次要发版是小事；
     * pin 是信任值，内嵌在源码里意味着"换证书=重新发版"，而且它和运维下发的值谁生效只能
     * 靠人记。规则仍然是——地址可以内置，**身份只能来自一份验签通过的 manifest**
     * （`ManifestTrust`）；没有任何 manifest 时客户端明确报错（[NO_TRUST_MESSAGE]），
     * 而不是拿一个编译进来的 pin 连上去。
     *
     * **换地址/换证书都要改这里并留痕**：pin 会随证书变（自签→LE/step-ca 都会换），
     * 那时必须重新下发 manifest（或随版本更新内置 manifest），否则用户看到的是
     * `TLS_PIN_MISMATCH`，而它的表现只是"连不上"。
     */
    const val BUNDLED_JSON =
        "{\"schema\":1,\"version\":20261128,\"endpoints\":[{\"host\":\"100.27.204.28\"," +
            "\"port\":8443,\"pins\":[]}]," +
            "\"valid_from\":\"2026-11-28T00:00:00Z\",\"valid_until\":\"2029-03-02T00:00:00Z\"," +
            "\"signing_key_id\":null,\"signature\":null}"

    /** 运维下发的本地配置文件名（应用私有目录，adb push 可写、不需要存储权限）。 */
    const val CONFIG_FILE_NAME = "endpoint.json"

    /**
     * 三层都没有可用端点时的提示。
     *
     * 放在本文件而不是 MainActivity：文件名属于**配置格式**的一部分，且平台层出现 `json` 字样
     * 会被 boundary 门禁规则 ③ 判为「平台层在解析 JSON」。文案本身不点名任何具体地址——
     * 上一版的 `host.ifEmpty { "192.168.110.228" }` 正是这么把「没配置」变成「连不上某台机器」的。
     */
    const val NO_ENDPOINT_MESSAGE = "没有可用的信令端点：请下发 endpoint.json 或在此填写地址与端口"

    /** 有地址但没有可信身份时的提示（信任层没给出 pins）。 */
    const val NO_TRUST_MESSAGE = "没有可信的服务端身份：请下发签名 manifest（或开发构建下显式开启 devtrust）"

    /** 端点取值来源，界面用来显示「当前实际生效的是哪一级」。 */
    enum class Source(val label: String) {
        BUNDLED("内置默认"),
        FILE("本地配置"),
        USER("用户填写"),

        /** 这一层**没有**为这个地址给出身份（不是"漏填"，是"没有"）。 */
        NONE("无（该层未给出身份）"),
    }

    /** 一个信令入口。用户层允许 [pins] / [sessionPins] 为空 = 继承配置层里**同一地址**的那一条。 */
    data class Endpoint(
        val host: String,
        val port: Int,
        val pins: List<String> = emptyList(),
        /**
         * 会话通道（P2P 媒体/键鼠）对端证书的 SPKI pin。
         *
         * 与 [pins]（信令服务端证书）是**两张不同的证书**，故意分开：生产里信令服务器与被控端
         * 各一张证书，合成一个字段就只能覆盖其中一跳。缺省 = 会话身份未配置 → 只能明文，
         * 而且必须让用户看见。
         */
        val sessionPins: List<String> = emptyList(),
        /**
         * 打洞用的 STUN 目标（NYCD-158）。null = 用「信令主机 : 3478」这条缺省。
         *
         * 为什么要能单独配：自建节点的 UDP 端口常常没放行（用户那台手机服务器 3478 现在就没开），
         * 而"信令走国内节点、STUN 走另一台"是完全合理的组合 —— 缺省值让普通用户不用配，
         * 显式值让验证/联调不必等路由器开端口。
         */
        val stun: PunchAddress? = null,
    ) {
        val addr: String get() = "$host:$port"
    }

    /** 一份完整的配置文档。 */
    data class Document(
        val schema: Long,
        val version: Long,
        val endpoints: List<Endpoint>,
        val validUntilMs: Long,
        val validFromMs: Long?,
    )

    /**
     * 解析结果：地址与身份各自的来源分别带出来。
     *
     * 为什么是两个字段：用户层只覆盖 host/port 时，地址来自用户填写、身份可能来自配置层
     * （**只在配置层描述的就是这个地址时**，见 [resolve]）。界面必须能分别显示，
     * 否则「改了地址没改身份」这类事故无处可查。
     */
    data class Resolved(
        val endpoint: Endpoint,
        val source: Source,
        val pinSource: Source,
        /** 会话通道身份（`session_pins`）来自哪一层。 */
        val sessionPinSource: Source,
        val version: Long,
        /**
         * 配置层为**别的地址**列了身份，而本次地址不在那份配置里：文案要能点名它是谁。
         *
         * 为什么留着这个值：只换了地址的用户需要一句「配置里的身份属于另一台」，
         * 而不是旧那句「地址与身份来自不同来源」——后者只把两层的名字并列，读起来仍然
         * 像「你自己填错了 pin」。
         */
        val identityElsewhere: String? = null,
    ) {
        val originLabel: String
            get() = "端点来源：${source.label} · 身份（pin）来源：${pinSource.label} · ${endpoint.addr}"

        /** 「只换了地址、配置里那条身份是另一台的」这个人话；null = 没有这回事。 */
        val identityElsewhereNote: String?
            get() = identityElsewhere?.let {
                "（配置里的身份属于 $it，与当前地址 ${endpoint.addr} 不匹配：本机按该地址自己的身份走 TOFU）"
            }
    }

    /** 解析/校验失败。文案必须点名「哪个字段 / 为什么」。 */
    class ConfigException(message: String) : Exception(message)

    /**
     * 解析内置默认层。
     *
     * 与 [parse] 的**唯一**差别是 pins 可以不写：内置层只提供地址，
     * 身份由 `ManifestTrust` 决定。其余规则（schema、时间、字段校验）一字不改——
     * "内置的就可以少校验一条"正是后面出事的地方。
     */
    fun parseBundled(): Document = parseDocument(BUNDLED_JSON, requirePins = false)

    /** 解析并校验一份配置文档（不含时间窗口判定，窗口用 [checkWindow]）。 */
    fun parse(text: String): Document = parseDocument(text, requirePins = true)

    private fun parseDocument(text: String, requirePins: Boolean): Document {
        val root = try {
            Json.parse(text)
        } catch (e: Exception) {
            throw ConfigException("JSON 解析失败：${e.message}")
        }
        if (root !is Map<*, *>) throw ConfigException("配置根节点必须是 JSON 对象")

        val schema = root.long("schema") ?: throw ConfigException("缺少 schema 字段")
        if (schema != SCHEMA) throw ConfigException("schema=$schema 不受支持（只认 $SCHEMA）")
        val version = root.long("version") ?: throw ConfigException("version 必填且必须 >= 1")
        if (version < 1) throw ConfigException("version 必填且必须 >= 1")

        val rawEndpoints = root["endpoints"] as? List<*>
            ?: throw ConfigException("缺少 endpoints 数组")
        if (rawEndpoints.isEmpty()) throw ConfigException("配置里没有任何端点")

        val validUntilRaw = root["valid_until"] as? String
            ?: throw ConfigException("valid_until 必填（缺省的配置永远不会被淘汰）")
        val validUntil = parseTime("valid_until", validUntilRaw)
        val validFrom = (root["valid_from"] as? String)?.let { parseTime("valid_from", it) }

        val endpoints = rawEndpoints.mapIndexed { index, item ->
            if (item !is Map<*, *>) throw ConfigException("endpoints[$index] 必须是对象")
            try {
                parseEndpointMap(item, requirePins = requirePins)
            } catch (e: ConfigException) {
                throw ConfigException("endpoints[$index]：${e.message}")
            }
        }
        return Document(schema, version, endpoints, validUntil, validFrom)
    }

    /** 解析单个 endpoint 对象（用户层在磁盘上就是这个形态）。pins 可省略 = 继承配置层。 */
    fun parseEndpoint(text: String): Endpoint {
        val root = try {
            Json.parse(text)
        } catch (e: Exception) {
            throw ConfigException("用户层 JSON 解析失败：${e.message}")
        }
        if (root !is Map<*, *>) throw ConfigException("用户层必须是 JSON 对象")
        return parseEndpointMap(root, requirePins = false)
    }

    private fun parseEndpointMap(raw: Map<*, *>, requirePins: Boolean): Endpoint {
        val host = raw["host"] as? String ?: throw ConfigException("缺少 host 字段")
        val port = raw.long("port") ?: throw ConfigException("缺少 port 字段（且必须是数字，不接受字符串）")
        val pins = normalisePins(raw["pins"], "pins")
        if (requirePins && pins.isEmpty()) {
            throw ConfigException("endpoint 至少要有一条 pin（没有身份固定就不该连）")
        }
        val sessionPins = normalisePins(raw["session_pins"], "session_pins")
        return validate(Endpoint(host, port.toInt(), pins, sessionPins, parseStun(raw["stun"])))
    }

    /**
     * `"stun": "host:port"`（可省）。格式错就报错，不做"猜一个"：
     * 一个写错的 STUN 地址会让打洞静默失败（`reason=stun_unreachable`），而用户以为是网络问题。
     */
    private fun parseStun(raw: Any?): PunchAddress? {
        if (raw == null) return null
        val text = (raw as? String)?.trim()
            ?: throw ConfigException("stun 必须是 \"host:port\" 字符串")
        if (text.isEmpty()) return null
        val host = text.substringBeforeLast(':', missingDelimiterValue = "")
        val port = text.substringAfterLast(':', missingDelimiterValue = "").toIntOrNull()
        if (host.isBlank() || port == null || port !in 1..65535) {
            throw ConfigException("stun 不是合法的 host:port（收到 \"$text\"）")
        }
        return PunchAddress(host, port)
    }

    /** 校验 host / port / pins 条数（pins 允许为空 = 继承）。 */
    fun validate(endpoint: Endpoint): Endpoint {
        validateHost(endpoint.host)
        if (endpoint.port !in 1..65535) {
            throw ConfigException("endpoint 端口 ${endpoint.port} 越界（必须 1..65535）")
        }
        if (endpoint.pins.size > MAX_PINS) {
            throw ConfigException("endpoint pin 最多 $MAX_PINS 条，实际 ${endpoint.pins.size} 条")
        }
        if (endpoint.sessionPins.size > MAX_PINS) {
            throw ConfigException("endpoint session_pin 最多 $MAX_PINS 条，实际 ${endpoint.sessionPins.size} 条")
        }
        return endpoint
    }

    private fun validateHost(host: String) {
        if (host.isEmpty()) throw ConfigException("endpoint host 不能为空")
        if (host.length > 253) throw ConfigException("endpoint host 过长（${host.length} > 253）")
        if (host.any { it.code <= ' '.code }) throw ConfigException("endpoint host 含空白字符：$host")
        if (host.any { it in ":/@?#%\\" }) {
            throw ConfigException("endpoint host 只能是主机名或 IPv4（不许带 scheme/端口/路径）：$host")
        }
        val labels = host.split('.')
        var allNumeric = true
        for (label in labels) {
            if (label.isEmpty()) throw ConfigException("endpoint host 有空标签：$host")
            if (label.length > 63) throw ConfigException("endpoint host 标签过长（${label.length} > 63）：$host")
            if (label.startsWith('-') || label.endsWith('-')) {
                throw ConfigException("endpoint host 标签不能以 - 开头或结尾：$host")
            }
            if (!label.all { it in 'a'..'z' || it in 'A'..'Z' || it in '0'..'9' || it == '-' }) {
                throw ConfigException("endpoint host 含非法字符：$host")
            }
            if (!label.all { it in '0'..'9' }) allNumeric = false
        }
        if (allNumeric) {
            // 全数字却不是合法 IPv4（例如 999.1.2.3）：这是笔误，不是主机名。
            val validIpv4 = labels.size == 4 && labels.all { it.toIntOrNull()?.let { n -> n <= 255 } == true }
            if (!validIpv4) throw ConfigException("endpoint host 形如 IP 但不是合法 IPv4：$host")
        }
    }

    private fun normalisePins(raw: Any?, field: String): List<String> {
        if (raw == null) return emptyList()
        if (raw !is List<*>) throw ConfigException("$field 必须是数组")
        if (raw.size > MAX_PINS) {
            // 先按原始条数粗判：5 条里有重复也不放行，否则 4 条上限形同虚设。
            throw ConfigException("endpoint $field 最多 $MAX_PINS 条，实际 ${raw.size} 条")
        }
        val out = LinkedHashSet<String>()
        raw.forEachIndexed { index, item ->
            if (item !is String) throw ConfigException("endpoint 第 ${index + 1} 条 $field 必须是字符串")
            if (item.length != 64 || !item.all { it in '0'..'9' || it.lowercaseChar() in 'a'..'f' }) {
                throw ConfigException("endpoint 第 ${index + 1} 条 $field 非法：必须是 64 位 hex")
            }
            out.add(item.lowercase(Locale.US))
        }
        return out.toList()
    }

    private fun parseTime(field: String, text: String): Long {
        // RFC3339，**带偏移也接受**（`+08:00` 与 `Z` 是同一时刻）。
        // 只认 `Z` 会让三端判定不一致：Go 与 Dart 都接受偏移，同一份 manifest 在这里被拒，
        // 而"同一份内容在不同端得到不同判定"正是验签契约最不能有的东西。
        val utc = TimeZone.getTimeZone("UTC")
        for (pattern in arrayOf("yyyy-MM-dd'T'HH:mm:ssXXX", "yyyy-MM-dd'T'HH:mm:ss'Z'")) {
            val format = SimpleDateFormat(pattern, Locale.US).apply {
                timeZone = utc
                isLenient = false
            }
            try {
                format.parse(text)?.let { return it.time }
            } catch (_: Exception) {
                // 换下一个格式
            }
        }
        throw ConfigException("$field 不是 RFC3339 时间：$text")
    }

    /** 时间窗口判定：未生效与已过期都拒绝。 */
    fun checkWindow(document: Document, nowMs: Long) {
        val from = document.validFromMs
        if (from != null && nowMs < from) {
            throw ConfigException("配置尚未生效（valid_from=${iso(from)}）")
        }
        if (nowMs >= document.validUntilMs) {
            throw ConfigException("配置已过期（valid_until=${iso(document.validUntilMs)}），请更新 endpoint.json")
        }
    }

    private fun iso(ms: Long): String =
        SimpleDateFormat("yyyy-MM-dd'T'HH:mm:ss'Z'", Locale.US)
            .apply { timeZone = TimeZone.getTimeZone("UTC") }
            .format(java.util.Date(ms))

    /**
     * 按「内置默认 < 本地配置 < 用户填写」取值。
     *
     * 任何一层只要**存在**就必须合法：坏配置绝不静默回退到下一层——运维改了文件却连到旧服务器，
     * 比直接报错难查得多。
     *
     * 身份（`pins` / `session_pins`）**只跟着地址走**：用户层写了一个配置里没有的地址时，
     * 它拿不到那张配置的身份。旧实现无条件继承配置层第一条端点的 pins，于是「只换了地址」
     * 等于「拿另一台的 pin 去握手」——现场（NYCD-143）的失败与那句「地址与身份来自不同来源」
     * 都是这条无条件继承做出来的。
     */
    fun resolve(
        nowMs: Long,
        configText: String?,
        configName: String = "endpoint.json",
        user: Endpoint? = null,
    ): Resolved {
        val document: Document
        val source: Source
        if (configText != null) {
            document = try {
                parse(configText)
            } catch (e: ConfigException) {
                throw ConfigException("端点配置 $configName：${e.message}")
            }
            try {
                checkWindow(document, nowMs)
            } catch (e: ConfigException) {
                throw ConfigException("端点配置 $configName：${e.message}")
            }
            source = Source.FILE
        } else {
            document = try {
                parseBundled()
            } catch (e: ConfigException) {
                throw ConfigException("内置默认端点配置损坏：${e.message}")
            }
            try {
                checkWindow(document, nowMs)
            } catch (e: ConfigException) {
                throw ConfigException("内置默认端点配置不可用（没有下发 endpoint.json）：${e.message}")
            }
            source = Source.BUNDLED
        }
        // 配置层给的是**建议地址**：它自己列的第一条（本轮不做 failover，docs §2.3）。
        // 这条端点的身份与它自己的地址天然同源，不需要任何判断。
        val suggested = document.endpoints.first()
        val base = Resolved(
            suggested,
            source,
            if (suggested.pins.isEmpty()) Source.NONE else source,
            if (suggested.sessionPins.isEmpty()) Source.NONE else source,
            document.version,
        )
        if (user == null) return base
        val validated = try {
            validate(user)
        } catch (e: ConfigException) {
            throw ConfigException("用户填写的端点非法：${e.message}")
        }
        // 配置层里**这个地址**的那一条：只有它描述的地址与用户填的一致，它的身份才跟着过来。
        val owned = document.endpoints.firstOrNull { it.addr == validated.addr }
        // 两个身份各自继承，且**不跨字段回退**：没有 session_pins 就是没有会话身份，
        // 不拿信令的 pins 顶替。
        val merged = validated.copy(
            pins = if (validated.pins.isEmpty()) owned?.pins.orEmpty() else validated.pins,
            sessionPins = if (validated.sessionPins.isEmpty()) {
                owned?.sessionPins.orEmpty()
            } else {
                validated.sessionPins
            },
        )
        return Resolved(
            merged,
            Source.USER,
            if (validated.pins.isNotEmpty()) {
                Source.USER
            } else if (merged.pins.isNotEmpty()) {
                source
            } else {
                Source.NONE
            },
            if (validated.sessionPins.isNotEmpty()) {
                Source.USER
            } else if (merged.sessionPins.isNotEmpty()) {
                source
            } else {
                Source.NONE
            },
            base.version,
            identityElsewhere = if (owned == null) {
                document.endpoints.firstOrNull { it.pins.isNotEmpty() }?.addr
            } else {
                null
            },
        )
    }

    /** 用户层的磁盘形态：只存 host/port（身份只在配置层描述的是同一个地址时才继承）。 */
    fun encodeUserLayer(endpoint: Endpoint): String =
        Json.stringify(Json.obj("host" to endpoint.host, "port" to endpoint.port))

    /** 读回用户层；空串/null 表示没有用户层。 */
    fun decodeUserLayer(text: String?): Endpoint? {
        if (text.isNullOrBlank()) return null
        return parseEndpoint(text)
    }
}
