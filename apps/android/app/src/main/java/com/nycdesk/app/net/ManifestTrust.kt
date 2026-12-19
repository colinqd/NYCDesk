package com.nycdesk.app.net

import java.io.File
import java.math.BigInteger
import java.security.AlgorithmParameters
import java.security.KeyFactory
import java.security.Signature
import java.security.spec.ECGenParameterSpec
import java.security.spec.ECParameterSpec
import java.security.spec.ECPoint
import java.security.spec.ECPublicKeySpec

/**
 * 签名 manifest 的验签与读盘（`docs/pin-manifest.md` 是契约的唯一权威）。
 *
 * 为什么这一层必须存在：端点配置里的 `pins` 是**信任值**，能被改就等于能被冒充。
 * 本文件把「哪些字节可信」从「地址从哪来」里拆出来，只回答一个问题：
 * 这次到底拿哪一组 pin 去握手。
 *
 * 判定顺序与 Go 参考实现（`server/signaling/internal/pinmanifest`）逐条一致：
 * 结构 → 签名 → 时间 → 回滚。顺序不能反：先判过期再验签，
 * 「攻击者塞的过期垃圾」与「运维下发的过期正品」在日志里就长得一样了。
 *
 * 不做自研密码学：只用 `java.security.Signature`（SHA256withECDSA）与平台 EC 参数。
 * 不引第三方库——契约 §5 说明了原因（minSdk 24 没有平台 Ed25519，而引库要用另一套参数与测试）。
 */
object ManifestTrust {

    /** 本实现认识的 schema；不认识的版本一律拒绝（字段表版本 = schema 版本）。 */
    const val SCHEMA = 1L

    /** 域分隔前缀（契约 §2）：没有它，同一把密钥为别的用途签的报文可能被当成 manifest 重放。 */
    private const val DOMAIN = "NYCDESK-PIN-MANIFEST-v1\u0000"

    /** 内置验签公钥上限，与 `secure.MaxPins = 4` 同一思路（轮换要新老并存）。 */
    const val MAX_KEYS = 4

    /** 拒绝原因。**分类必须与 Go 端逐条一致**：三者处置动作完全不同，文案不能合并成"连不上"。 */
    enum class Failure(val label: String) {
        MALFORMED("manifest 结构非法"),
        UNSIGNED("manifest 没有签名"),
        UNKNOWN_KEY("signing_key_id 不在内置公钥表里"),
        KEY_REVOKED("signing_key_id 已作废"),
        BAD_SIGNATURE("签名校验失败"),
        WINDOW("manifest 不在有效时间窗口内"),
        ROLLBACK("manifest 版本低于已接受的最低版本"),
        NO_VERIFIED_MANIFEST("没有任何一份通过验签的 manifest"),
        NO_KEYRING("本构建没有内置 manifest 验签公钥"),
    }

    /** 验签失败。`failure` 决定界面/日志的处置口径，`detail` 给人看。 */
    class TrustException(val failure: Failure, detail: String) : Exception("${failure.label}：$detail")

    /** 一把内置验签公钥。`spki` 是 P-256 SPKI DER（91 字节）。 */
    class Key(val keyId: String, spki: ByteArray) {
        init {
            require(KEY_ID.matches(keyId)) {
                "key_id 只允许小写 ASCII（a-z 0-9 . _ -，1..64 字符）：$keyId"
            }
        }

        /** P-256 曲线上的点；构造时就拒绝别的曲线（契约 §5）。 */
        private val point: ECPoint = parsePoint(spki)

        fun toPublicKey() = KeyFactory.getInstance("EC").generatePublic(ECPublicKeySpec(point, p256))

        companion object {
            private val KEY_ID = Regex("^[a-z0-9][a-z0-9._-]{0,63}$")

            /** P-256 的固定 SPKI 头：SEQUENCE(0x59) … OID ecPublicKey … OID prime256v1 … BIT STRING。 */
            private val P256_SPKI_PREFIX = byteArrayOf(
                0x30, 0x59, 0x30, 0x13, 0x06, 0x07, 0x2a, 0x86.toByte(), 0x48, 0xce.toByte(),
                0x3d, 0x02, 0x01, 0x06, 0x08, 0x2a, 0x86.toByte(), 0x48, 0xce.toByte(), 0x3d,
                0x03, 0x01, 0x07, 0x03, 0x42, 0x00, 0x04,
            )

            private val p256: ECParameterSpec by lazy {
                AlgorithmParameters.getInstance("EC")
                    .apply { init(ECGenParameterSpec("secp256r1")) }
                    .getParameterSpec(ECParameterSpec::class.java)
            }

            private fun parsePoint(spki: ByteArray): ECPoint {
                require(spki.size == 91) { "P-256 SPKI 必须是 91 字节，实际 ${spki.size}" }
                for (index in P256_SPKI_PREFIX.indices) {
                    require(spki[index] == P256_SPKI_PREFIX[index]) {
                        "SPKI 头不是 P-256 prime256v1（契约 §5 只认这一条曲线）"
                    }
                }
                val x = BigInteger(1, spki.copyOfRange(27, 59))
                val y = BigInteger(1, spki.copyOfRange(59, 91))
                return ECPoint(x, y)
            }
        }
    }

    /** 内置公钥表 + 作废表（契约 §3、§4）。 */
    class KeySet(keys: List<Key>, private val revokedFrom: Map<String, Long> = emptyMap()) {
        private val table: Map<String, Key> = keys.associateBy { it.keyId }

        init {
            require(keys.size <= MAX_KEYS) { "内置公钥最多 $MAX_KEYS 把，实际 ${keys.size} 把" }
            require(table.size == keys.size) { "key_id 重复：重复的表项让「到底是哪把钥匙」说不清" }
            revokedFrom.forEach { (_, version) ->
                require(version >= 1) { "作废表的版本必须 >= 1" }
            }
        }

        /** 按 key_id **精确**匹配：不做大小写折叠、不做前缀匹配（宽松匹配是伪造的入口）。 */
        fun lookup(keyId: String): Key? = table[keyId]

        fun revokedAt(keyId: String): Long? = revokedFrom[keyId]

        val size: Int get() = table.size
    }

    /** 验签通过的 manifest。 */
    class Verified(
        val document: EndpointConfig.Document,
        val keyId: String,
        val version: Long,
    ) {
        /**
         * 这份 manifest 对**这个地址**的描述；null = 它没描述过这台。
         *
         * 为什么是方法而不是 `endpoints.first()`：pin 是**某个地址**的身份，脱离地址流传就会
         * 拿 A 机的 pin 去校验 B 机（现场：配置里只有一台局域网机器的 pin，用户把地址改成
         * 域名之后握手用的还是那条 pin，报的却是「你配置的 pin 不对」）。地址维度只能在这里，
         * 因为这是唯一一处"从文档里取出身份"的地方。
         */
        fun endpointFor(addr: String): EndpointConfig.Endpoint? =
            document.endpoints.firstOrNull { it.addr == addr }

        /** 这份 manifest 描述的所有地址：日志与文案要说清"我的身份属于哪几台"，否则失败无法解释。 */
        val addresses: List<String> get() = document.endpoints.map { it.addr }
    }

    /** 信任值来源。与 Go 端 `manifesttrust.Source` 同一套取值。 */
    enum class Source(val label: String) {
        CANDIDATE("运维下发"),
        LAST_GOOD("上次已验证副本"),
        BUNDLED("随包内置"),
        DEV_TRUST("开发信任值"),
    }

    /** 一次成功取值。 */
    class Resolved(
        val verified: Verified,
        val source: Source,
        /** 候选被拒但回退成功的原因；null = 候选直接通过。调用方**必须**把它打出来。 */
        val rejected: TrustException?,
    ) {
        /** 这个地址的信令身份；空 = 这份 manifest 没描述过它（调用方据此走 TOFU，不是"拒绝连接"）。 */
        fun pinsFor(addr: String): List<String> = verified.endpointFor(addr)?.pins.orEmpty()

        /** 这个地址的会话通道身份（同上，只对自己列出的地址生效）。 */
        fun sessionPinsFor(addr: String): List<String> = verified.endpointFor(addr)?.sessionPins.orEmpty()

        /**
         * 交给 [ServerIdentity] 的全部候选身份：**不在这里挑**，挑地址是它的事。
         *
         * 为什么不在这一层过滤：过滤一次就有第二套口径（这里挑地址、那里再挑一次），
         * 两处只要有一处漏了，用的是谁的 pin 就没人说得清。这里只负责把"哪台 → 哪些 pin"
         * 原样交出去，来源标签进日志。
         */
        fun identities(): List<ServerIdentity.Identity> = verified.document.endpoints.map {
            ServerIdentity.Identity(it.addr, it.pins, source.label)
        }
    }

    /** 取值输入。三端同名同义（见 `docs/pin-manifest.md` §8）。 */
    class Options(
        /** 运维下发的 manifest 路径；null 表示这一层不存在。 */
        val manifestPath: File?,
        /** 上次已验证副本路径；null 表示不持久化。 */
        val storePath: File?,
        /** 随包内置 manifest；null 表示本构建没有内置 manifest。 */
        val bundled: ByteArray?,
        val keys: KeySet,
        /** 显式开发模式开关（只在**开发构建**里可能为 true，见 [DevTrust]）。 */
        val devTrust: Boolean = false,
        /** 开发信任值文档（未签名）。 */
        val devDocument: String? = null,
    )

    /**
     * 按契约取一份可信的 manifest。
     *
     * 三条规则（每条都有对应的验收反例）：
     *  1. 候选存在 → 必须验签通过；失败时先试「上次已验证副本」与「内置 manifest」
     *     （契约 §8.2 认可的兜底，都是**签过名**的东西），永远不试开发信任值。
     *  2. 候选、副本、内置**全都不存在**时，才允许开发信任值。
     *  3. 其余情况失败，错误里带上三处原因。
     */
    fun resolve(nowMs: Long, options: Options): Resolved {
        // 空 keyring 直接拒：没有验签公钥的构建不该接受任何签名 manifest。
        // 但**开发信任**（devTrust，仅 debug 源集存在）不验签，不能被这道闸挡死——
        // 否则「生产密钥尚未随版本填入」的构建等于把 devtrust 也一起废掉（真机就是这么连不上的）。
        if (options.keys.size == 0 && !options.devTrust) {
            throw TrustException(Failure.NO_KEYRING, "本构建没有内置 manifest 验签公钥（生产构建需随版本填入）")
        }
        val candidate = readCandidate(options.manifestPath)
        val lastGood = readLastGood(options, nowMs)
        var rejected: TrustException? = null

        if (candidate != null) {
            try {
                val verified = verify(candidate, options.keys, nowMs)
                val floor = lastGood?.version ?: 0L
                if (verified.version < floor) {
                    // 降级重放：签名有效但内容比已接受的更旧。没有这道闸，作废表就形同虚设。
                    rejected = TrustException(
                        Failure.ROLLBACK,
                        "候选 version=${verified.version} < 已接受 $floor",
                    )
                } else {
                    persist(options.storePath, candidate)
                    return Resolved(verified, Source.CANDIDATE, null)
                }
            } catch (e: TrustException) {
                rejected = e
            }
        } else {
            rejected = TrustException(Failure.UNSIGNED, "没有候选 manifest")
        }

        if (lastGood != null) {
            return Resolved(lastGood, Source.LAST_GOOD, rejected)
        }

        // 规则 2：**候选与副本都不存在**才允许开发信任值。它排在随包 manifest 之前、且
        // 不要求 `bundled == null`：三端都带 asset，绑在 bundled 上会让 devtrust 永远不可达
        // （2026-12-19 人审 F1）。release 源集里 DevTrust.enabled() 恒 false，这条不可达；
        // 候选/副本存在但验不过时仍然不接管——那是安全失败，不是开发场景。
        val devAllowed = options.devTrust &&
            candidate == null &&
            !fileExists(options.storePath)
        if (devAllowed) {
            val document = options.devDocument?.let {
                try {
                    EndpointConfig.parse(it)
                } catch (e: EndpointConfig.ConfigException) {
                    throw TrustException(Failure.MALFORMED, "开发信任值解析失败：${e.message}")
                }
            } ?: throw TrustException(Failure.MALFORMED, "开发信任值为空")
            return Resolved(Verified(document, keyId = "", version = document.version), Source.DEV_TRUST, rejected)
        }

        val bundled = options.bundled
        if (bundled != null) {
            try {
                return Resolved(verify(bundled, options.keys, nowMs), Source.BUNDLED, rejected)
            } catch (e: TrustException) {
                // 内置也不可用：把原因并进下一条错误，三处原因都要能看见。
                rejected = joinReasons(rejected, "随包内置 manifest", e)
            }
        }
        throw TrustException(
            Failure.NO_VERIFIED_MANIFEST,
            "候选：${rejected?.message ?: "-"}；副本：${lastGoodProblem(options)}；内置：" +
                (if (options.bundled == null) "没有随包内置的 manifest" else "见上"),
        )
    }

    /** 对一段 manifest 字节验签（契约 §6 的顺序）。 */
    fun verify(document: ByteArray, keys: KeySet, nowMs: Long): Verified {
        // 走 devtrust 的构建可能没有验签公钥；一旦真要验签就必须有，否则是配置错误而不是"放行"。
        if (keys.size == 0) {
            throw TrustException(Failure.NO_KEYRING, "本构建没有内置 manifest 验签公钥（生产构建需随版本填入）")
        }
        val text = try {
            String(document, Charsets.UTF_8)
        } catch (e: Exception) {
            throw TrustException(Failure.MALFORMED, "不是 UTF-8：${e.message}")
        }
        val root = MiniJson.parse(text) as? Map<*, *>
            ?: throw TrustException(Failure.MALFORMED, "manifest 根节点必须是 JSON 对象")
        // 未知字段一律拒绝：字段表是封闭的，加字段就是改契约（契约 §2.1 规则 7）。
        requireFields(root, MANIFEST_FIELDS, "manifest 顶层")
        (root["endpoints"] as? List<*>)?.forEachIndexed { index, item ->
            (item as? Map<*, *>)?.let { requireFields(it, ENDPOINT_FIELDS, "endpoints[$index]") }
        }
        val keyId = root["signing_key_id"] as? String
        val signature = root["signature"] as? String
        if (keyId.isNullOrEmpty() || signature.isNullOrEmpty()) {
            throw TrustException(Failure.UNSIGNED, "需要 signing_key_id 与 signature 两个字段都非空")
        }
        val doc = try {
            EndpointConfig.parse(text)
        } catch (e: EndpointConfig.ConfigException) {
            throw TrustException(Failure.MALFORMED, e.message ?: "结构非法")
        }
        rejectFractionalSeconds(root)
        val canonical = canonicalBytes(doc, keyId)
        val key = keys.lookup(keyId)
            ?: throw TrustException(Failure.UNKNOWN_KEY, "\"$keyId\"")
        keys.revokedAt(keyId)?.let { revokedFrom ->
            if (doc.version >= revokedFrom) {
                throw TrustException(
                    Failure.KEY_REVOKED,
                    "$keyId 自内容版本 $revokedFrom 起作废，本 manifest version=${doc.version}",
                )
            }
        }
        verifySignature(key, canonical, signature)
        val validFrom = doc.validFromMs
        if (validFrom != null && nowMs < validFrom) {
            throw TrustException(Failure.WINDOW, "尚未生效（valid_from=${iso(validFrom)}）")
        }
        if (nowMs >= doc.validUntilMs) {
            throw TrustException(Failure.WINDOW, "已过期（valid_until=${iso(doc.validUntilMs)}）")
        }
        return Verified(doc, keyId, doc.version)
    }

    // ------------------------------------------------------------------
    // 规范化（契约 §2.1 的七条规则，三端必须逐字节一致）
    // ------------------------------------------------------------------

    /**
     * 规范化字节 = 域前缀 || 按字段表顺序拼出的紧凑 JSON。
     *
     * 顺序是**字面量**而不是排序代码：契约把顺序写死成一张表，三端照表写就不会因为
     * 「各自的排序实现差一个规则」而验签失败。
     */
    fun canonicalBytes(document: EndpointConfig.Document, keyId: String): ByteArray {
        val out = StringBuilder(256)
        out.append("{\"endpoints\":[")
        document.endpoints.forEachIndexed { index, endpoint ->
            if (index > 0) out.append(',')
            out.append("{\"host\":")
            appendString(out, endpoint.host.lowercase(java.util.Locale.US))
            out.append(",\"pins\":[")
            endpoint.pins.forEachIndexed { pinIndex, pin ->
                if (pinIndex > 0) out.append(',')
                appendString(out, pin)
            }
            out.append("],\"port\":").append(endpoint.port)
            // session_pins 在信任判定里，必须在签名范围内（否则能在签名之外替换会话身份）。
            // 缺省与空数组规范化成同一段字节：两者语义都是"会话身份未配置"。
            if (endpoint.sessionPins.isNotEmpty()) {
                out.append(",\"session_pins\":[")
                endpoint.sessionPins.forEachIndexed { pinIndex, pin ->
                    if (pinIndex > 0) out.append(',')
                    appendString(out, pin)
                }
                out.append(']')
            }
            out.append('}')
        }
        out.append("],\"schema\":").append(EndpointConfig.SCHEMA)
        out.append(",\"signing_key_id\":")
        appendString(out, keyId)
        document.validFromMs?.let { out.append(",\"valid_from\":\"").append(iso(it)).append('"') }
        out.append(",\"valid_until\":\"").append(iso(document.validUntilMs)).append('"')
        out.append(",\"version\":").append(document.version).append('}')
        val canonical = out.toString().toByteArray(Charsets.UTF_8)
        val domain = DOMAIN.toByteArray(Charsets.UTF_8)
        return domain + canonical
    }

    /** 最小转义：只有 `"` `\` 与控制字符需要转义，其余原样输出 UTF-8（契约 §2.1 规则 3）。 */
    private fun appendString(out: StringBuilder, text: String) {
        out.append('"')
        for (ch in text) {
            when {
                ch == '"' -> out.append("\\\"")
                ch == '\\' -> out.append("\\\\")
                ch.code < 0x20 -> out.append("\\u00").append(HEX[ch.code shr 4]).append(HEX[ch.code and 0x0F])
                else -> out.append(ch)
            }
        }
        out.append('"')
    }

    private const val HEX = "0123456789abcdef"

    // ------------------------------------------------------------------
    // 验签
    // ------------------------------------------------------------------

    private fun verifySignature(key: Key, scope: ByteArray, signatureHex: String) {
        val der = hexToBytes(signatureHex)
            ?: throw TrustException(Failure.BAD_SIGNATURE, "签名不是 hex")
        val (r, s) = parseDerSignature(der)
        val order = p256Order()
        val half = order.shiftRight(1)
        if (r.signum() <= 0 || r >= order || s.signum() <= 0 || s > half) {
            // 高 S 不是"另一段坏签名"，而是同一签名的第二种合法编码：放行就等于允许
            // 同一份内容有两种字节表示（契约 §1.2）。CNG 实测接受高 S，所以这一条必须自己判。
            throw TrustException(Failure.BAD_SIGNATURE, "签名标量越界或非低 S")
        }
        val verifier = Signature.getInstance("SHA256withECDSA")
        verifier.initVerify(key.toPublicKey())
        verifier.update(scope)
        if (!verifier.verify(der)) {
            throw TrustException(Failure.BAD_SIGNATURE, "ECDSA 校验不通过")
        }
    }

    private fun p256Order(): BigInteger =
        (AlgorithmParameters.getInstance("EC")
            .apply { init(ECGenParameterSpec("secp256r1")) }
            .getParameterSpec(ECParameterSpec::class.java)).order

    /** DER `ECDSA-Sig-Value ::= SEQUENCE { r INTEGER, s INTEGER }`（JCA/CNG/Go 的原生输出）。 */
    private fun parseDerSignature(der: ByteArray): Pair<BigInteger, BigInteger> {
        val reader = DerReader(der)
        reader.expect(0x30, "签名不是 DER SEQUENCE")
        val total = reader.readLength()
        if (total != der.size - reader.position) {
            throw TrustException(Failure.BAD_SIGNATURE, "DER 长度与内容不符")
        }
        val r = reader.readInteger()
        val s = reader.readInteger()
        if (!reader.atEnd()) throw TrustException(Failure.BAD_SIGNATURE, "DER 尾部有多余字节")
        return r to s
    }

    /** 最小 DER 读取器：只认识长度与 INTEGER，够用且不给"顺手解析整棵 ASN.1"的口子。 */
    private class DerReader(private val der: ByteArray) {
        var position = 0
            private set

        fun atEnd() = position >= der.size

        fun expect(tag: Int, message: String) {
            if (readByte() != tag) throw TrustException(Failure.BAD_SIGNATURE, message)
        }

        fun readByte(): Int {
            if (position >= der.size) throw TrustException(Failure.BAD_SIGNATURE, "DER 签名被截断")
            return der[position++].toInt() and 0xFF
        }

        fun readLength(): Int {
            val first = readByte()
            if (first < 0x80) return first
            val count = first and 0x7F
            if (count == 0 || count > 4) throw TrustException(Failure.BAD_SIGNATURE, "DER 长度非法")
            var value = 0
            repeat(count) { value = (value shl 8) or readByte() }
            return value
        }

        fun readInteger(): BigInteger {
            expect(0x02, "DER 里不是 INTEGER")
            val length = readLength()
            if (length <= 0 || length > 33 || position + length > der.size) {
                throw TrustException(Failure.BAD_SIGNATURE, "DER INTEGER 长度非法")
            }
            val raw = der.copyOfRange(position, position + length)
            position += length
            return BigInteger(1, raw)
        }
    }

    // ------------------------------------------------------------------
    // 读盘：候选 / 副本
    // ------------------------------------------------------------------

    private fun readCandidate(path: File?): ByteArray? {
        if (path == null) return null
        if (!path.exists()) return null
        return try {
            path.readBytes()
        } catch (e: Exception) {
            throw TrustException(Failure.MALFORMED, "读取 manifest ${path.name} 失败：${e.message}")
        }
    }

    private fun readLastGood(options: Options, nowMs: Long): Verified? {
        val path = options.storePath ?: return null
        if (!path.exists()) return null
        val text = try {
            path.readBytes()
        } catch (e: Exception) {
            return null
        }
        return try {
            verify(text, options.keys, nowMs)
        } catch (e: TrustException) {
            // 验不过也**不删**：它可能是运维改错公钥表而不是被篡改，删掉就把证据消灭了。
            null
        }
    }

    private fun lastGoodProblem(options: Options): String {
        val path = options.storePath ?: return "没有配置副本路径"
        if (!path.exists()) return "副本 ${path.name} 不存在"
        return "副本 ${path.name} 未通过验签"
    }

    private fun persist(path: File?, document: ByteArray) {
        if (path == null) return
        try {
            path.parentFile?.mkdirs()
            val temp = File(path.parentFile, path.name + ".tmp")
            temp.writeBytes(document)
            if (!temp.renameTo(path)) {
                temp.copyTo(path, overwrite = true)
                temp.delete()
            }
        } catch (e: Exception) {
            // 落盘失败不该让本次启动失联（这次仍用候选），但下一次没有回退源——界面要能看见。
            throw TrustException(Failure.MALFORMED, "写副本 ${path.name} 失败：${e.message}")
        }
    }

    private fun fileExists(path: File?): Boolean = path != null && path.exists()

    // ------------------------------------------------------------------
    // 结构细节
    // ------------------------------------------------------------------

    private val MANIFEST_FIELDS = setOf(
        "schema", "version", "endpoints", "valid_from", "valid_until", "signing_key_id", "signature",
    )
    private val ENDPOINT_FIELDS = setOf("host", "port", "pins", "session_pins")

    private fun requireFields(raw: Map<*, *>, allowed: Set<String>, where: String) {
        raw.keys.forEach { name ->
            if (name !is String || name !in allowed) {
                throw TrustException(
                    Failure.MALFORMED,
                    "$where 的未知字段 \"$name\"（签名 manifest 只认字段表；新字段必须升 schema）",
                )
            }
        }
    }

    /** 带小数秒的时间一律拒绝：规范化只到秒，丢精度还是进位三端很难写一致。 */
    private fun rejectFractionalSeconds(root: Map<*, *>) {
        for (field in listOf("valid_from", "valid_until")) {
            val text = root[field] as? String ?: continue
            if (text.contains('.')) {
                throw TrustException(Failure.MALFORMED, "$field 带小数秒（规范化只到秒）")
            }
        }
    }

    private fun joinReasons(base: TrustException?, where: String, extra: TrustException): TrustException =
        TrustException(Failure.NO_VERIFIED_MANIFEST, "${base?.message ?: "-"}；$where：${extra.message}")

    private fun iso(epochMs: Long): String =
        java.text.SimpleDateFormat("yyyy-MM-dd'T'HH:mm:ss'Z'", java.util.Locale.US)
            .apply { timeZone = java.util.TimeZone.getTimeZone("UTC") }
            .format(java.util.Date(epochMs))

    /** hex → 字节。公开给内置公钥表与测试复用：各写一份必然有一处写歪（写歪 = 验签失败）。 */
    internal fun hexToBytes(text: String): ByteArray? {
        if (text.length % 2 != 0) return null
        val out = ByteArray(text.length / 2)
        for (index in out.indices) {
            val high = Character.digit(text[index * 2], 16)
            val low = Character.digit(text[index * 2 + 1], 16)
            if (high < 0 || low < 0) return null
            out[index] = ((high shl 4) or low).toByte()
        }
        return out
    }
}

/**
 * 最小 JSON 解析器：**必须**拒绝重复键（契约 §2.3）。
 *
 * 为什么不用 `JSONObject`/`Json.parse`：它们都静默取最后一个同名键，
 * 于是「验签时看到的」与「解析后生效的」可以是两个不同的值。这个入口只服务于
 * 要被信任的那份文档，所以宁可自己走一遍 token 也不复用宽松解析。
 */
internal object MiniJson {
    fun parse(text: String): Any? {
        val parser = Parser(text)
        val value = parser.parseValue()
        parser.skipWhitespace()
        if (!parser.atEnd()) throw ManifestTrust.TrustException(ManifestTrust.Failure.MALFORMED, "JSON 尾部有多余内容")
        return value
    }

    private class Parser(private val text: String) {
        private var index = 0

        fun atEnd() = index >= text.length

        fun skipWhitespace() {
            while (index < text.length && text[index].isWhitespace()) index++
        }

        fun parseValue(): Any? {
            skipWhitespace()
            if (atEnd()) fail("内容意外结束")
            return when (val ch = text[index]) {
                '{' -> parseObject()
                '[' -> parseArray()
                '"' -> parseString()
                't' -> literal("true", true)
                'f' -> literal("false", false)
                'n' -> literal("null", null)
                else -> if (ch == '-' || ch.isDigit()) parseNumber() else fail("非法字符 '$ch'")
            }
        }

        private fun parseObject(): Map<String, Any?> {
            expect('{')
            val out = LinkedHashMap<String, Any?>()
            skipWhitespace()
            if (peek() == '}') {
                index++
                return out
            }
            while (true) {
                skipWhitespace()
                val key = parseString()
                if (out.containsKey(key)) {
                    fail("重复键 \"$key\"（同名键会让验签内容与生效内容不一致）")
                }
                skipWhitespace()
                expect(':')
                out[key] = parseValue()
                skipWhitespace()
                when (val ch = next()) {
                    ',' -> continue
                    '}' -> return out
                    else -> fail("对象里出现 '$ch'")
                }
            }
        }

        private fun parseArray(): List<Any?> {
            expect('[')
            val out = ArrayList<Any?>()
            skipWhitespace()
            if (peek() == ']') {
                index++
                return out
            }
            while (true) {
                out.add(parseValue())
                skipWhitespace()
                when (val ch = next()) {
                    ',' -> continue
                    ']' -> return out
                    else -> fail("数组里出现 '$ch'")
                }
            }
        }

        private fun parseString(): String {
            expect('"')
            val out = StringBuilder()
            while (true) {
                if (atEnd()) fail("字符串未闭合")
                val ch = text[index++]
                when {
                    ch == '"' -> return out.toString()
                    ch == '\\' -> {
                        if (atEnd()) fail("转义序列未完成")
                        when (val escaped = text[index++]) {
                            '"', '\\', '/' -> out.append(escaped)
                            'b' -> out.append('\b')
                            'f' -> out.append('\u000C')
                            'n' -> out.append('\n')
                            'r' -> out.append('\r')
                            't' -> out.append('\t')
                            'u' -> {
                                if (index + 4 > text.length) fail("\\u 转义不完整")
                                val code = text.substring(index, index + 4).toIntOrNull(16)
                                    ?: fail("\\u 转义不是 4 位 hex")
                                out.append(code.toChar())
                                index += 4
                            }
                            else -> fail("非法转义 \\$escaped")
                        }
                    }
                    else -> out.append(ch)
                }
            }
        }

        private fun parseNumber(): Number {
            val start = index
            if (peek() == '-') index++
            while (!atEnd() && text[index].isDigit()) index++
            val isInteger = atEnd() || (text[index] != '.' && text[index] != 'e' && text[index] != 'E')
            if (!isInteger) fail("只接受整数（version/port 是整数字段）")
            val raw = text.substring(start, index)
            return raw.toLongOrNull() ?: fail("整数越界：$raw")
        }

        private fun literal(word: String, value: Any?): Any? {
            if (!text.startsWith(word, index)) fail("非法字面量")
            index += word.length
            return value
        }

        private fun expect(ch: Char) {
            if (next() != ch) fail("期望 '$ch'")
        }

        private fun peek(): Char {
            if (atEnd()) fail("内容意外结束")
            return text[index]
        }

        private fun next(): Char {
            if (atEnd()) fail("内容意外结束")
            return text[index++]
        }

        private fun fail(message: String): Nothing =
            throw ManifestTrust.TrustException(ManifestTrust.Failure.MALFORMED, message)
    }
}
