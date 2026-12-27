package com.nycdesk.app.protocol

import com.nycdesk.app.crypto.Srp6a
import com.nycdesk.app.input.NormalizedPoint
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File
import java.math.BigInteger

/**
 * R-05 跨语言 wire 契约：Kotlin 手写构造的报文对着 `tests/contract/fixtures/kotlin/` 断言。
 *
 * 为什么需要这一层（#79 / R-02 的根因）：协议一族有四份各自实现的判别表，Kotlin 的用例
 * 只对照自己写死的期望值。于是「必填键少一个」（`ok`）在一端全绿，真机上表现为静默丢弃 +
 * 超时。夹具由 `protocol/codegen/emit_wire.py` 从 schema 产出，是 Kotlin 与 native 共用的
 * **同一份事实**：这里断言构造的 JSON 键集 ⊇ required，native 那边把同一份 valid 喂进
 * `Decode<Msg>Ex`。任何一端少键都会在那一端先红。
 *
 * 覆盖声明必须与实际一致（人审 NYCD-297 的 medium）：本文件把**每一个**夹具消息要么挂到
 * 一个生产端（`producers`），要么登记进 `INBOUND_ONLY` 并写明理由；`everyProtocolProducerIsRegistered`
 * 再扫 `app/protocol` 下的 `*.kt` 里每一个 `Json.stringify` 的宿主函数，没登记的新生产点直接红。
 * 另外把构造结果写到 `build/wire-kotlin/`：native 的 `protocol_codec_kotlin_wire_replay`
 * 读取同一批文件，把「Kotlin 造出来的字节」真正送进 C++ 解码器（证伪实验的载体）。
 */
class WireContractTest {
    private val fixtureRoots = listOf(
        File("../../../tests/contract/fixtures/kotlin"), // apps/android/app → repo 根
        File("tests/contract/fixtures/kotlin"),
    )

    private val fixtureDir: File = fixtureRoots.firstOrNull { it.isDirectory }
        ?: throw AssertionError("找不到 wire 夹具目录 tests/contract/fixtures/kotlin")

    private val sourceDir = File("src/main/java/com/nycdesk/app/protocol")

    private val wireOutDir = File("build/wire-kotlin")

    /** 一条消息的 Kotlin 生产端：夹具 + 生产点（file::fun，便于豁免清单对齐）+ 构造器。 */
    private class Producer(val fixture: String, val point: String, val build: () -> String)

    private fun producers(): List<Producer> = signalingProducers() + sessionProducers() + fileProducers()

    // 分开成三个：detekt LongMethod 阈值 80，一张 40 条的清单塞在一个函数里会是一条新告警。
    private fun signalingProducers(): List<Producer> = listOf(
        // ---- 信令（信封 {id, body}；断言与回放都用 body）----
        Producer("signaling.register.json", "protocol/Msg.kt::register") {
            Msg.register("dev-1", ByteArray(8))
        },
        Producer("signaling.lookup.json", "protocol/Msg.kt::lookup") { Msg.lookup("123456") },
        Producer("signaling.connect.json", "protocol/Msg.kt::connect") {
            Msg.connect("s-1", "dev-1", ByteArray(8))
        },
        Producer("signaling.relay.json", "protocol/Msg.kt::relayRequest") { Msg.relayRequest("s-1") },
        Producer("signaling.ping.json", "protocol/Msg.kt::ping") { Msg.ping(1L, 1700000000000L) },
        Producer("signaling.punch_offer.json", "protocol/Msg.kt::punchOffer") {
            Msg.punchOffer(
                "s-1",
                PunchEndpoint(observedAddr = "192.168.1.10", observedPort = 24800, supports = true),
            )
        },
    )

    private fun sessionProducers(): List<Producer> = listOf(
        // ---- 会话：握手 ----
        Producer("session.hello.json", "crypto/Srp6a.kt::encodeHello") {
            Srp6a().encodeHello(BigInteger.ONE, ByteArray(8), "dev-1")
        },
        Producer("session.auth_response.json", "crypto/Srp6a.kt::encodeAuthResponse") {
            Srp6a().encodeAuthResponse(ByteArray(32), ByteArray(8), "dev-1")
        },
        // ---- 会话：输入 ----
        Producer("session.input.json", "protocol/Msg.kt::inputFrame") {
            Msg.inputFrame(1L, Msg.KIND_MOUSE_MOVE)
        },
        Producer("session.input.json", "protocol/Msg.kt::mouseMove") {
            Msg.mouseMove(1L, NormalizedPoint(5000, 5000))
        },
        Producer("session.input.json", "protocol/Msg.kt::mouseButton") {
            Msg.mouseButton(1L, NormalizedPoint(5000, 5000), Msg.BUTTON_LEFT, true)
        },
        Producer("session.input.json", "protocol/Msg.kt::mouseWheel") { Msg.mouseWheel(1L, 120) },
        Producer("session.input.json", "protocol/Msg.kt::mouseHWheel") { Msg.mouseHWheel(1L, 120) },
        Producer("session.input.json", "protocol/Msg.kt::mouseRelative") { Msg.mouseRelative(1L, 4, 4) },
        Producer("session.input.json", "protocol/Msg.kt::releaseAll") { Msg.releaseAll(1L) },
        Producer("session.input.json", "protocol/Msg.kt::key") { Msg.key(1L, 0x1E, true) },
        Producer("session.text.json", "protocol/Msg.kt::text") { Msg.text(1L, "hello") },
        // ---- 会话：控制 ----
        Producer("session.start.json", "protocol/Msg.kt::start") { Msg.start("s-1", 0) },
        Producer("session.keyframe_request.json", "protocol/Msg.kt::keyframeRequest") {
            Msg.keyframeRequest()
        },
        Producer("session.viewport.json", "protocol/Msg.kt::viewport") {
            Msg.viewport(1L, 0, 0, 5000, 5000, 1920, 1080, 1.0)
        },
        Producer("session.video_feedback.json", "protocol/Msg.kt::videoFeedback") {
            Msg.videoFeedback(1024L, 1000L, 30L, 0L)
        },
        Producer("session.lock_screen.json", "protocol/Msg.kt::lockScreen") { Msg.lockScreen(1L) },
        Producer("session.privacy_screen.json", "protocol/Msg.kt::privacyScreen") {
            Msg.privacyScreen(1L, true)
        },
        Producer("session.unlock.json", "protocol/Msg.kt::unlock") { Msg.unlock(1L, "123456") },
        Producer("session.unlock_service_get.json", "protocol/Msg.kt::unlockServiceGet") {
            Msg.unlockServiceGet(1L)
        },
        Producer("session.unlock_service_set.json", "protocol/Msg.kt::unlockServiceSet") {
            Msg.unlockServiceSet(1L, true)
        },
        Producer("session.cursor_shape_request.json", "protocol/CursorMsg.kt::shapeRequest") {
            CursorMsg.shapeRequest(7L)
        },
        Producer("session.audio_start.json", "protocol/AudioMsg.kt::start") { AudioMsg.start() },
        Producer("session.audio_stop.json", "protocol/AudioMsg.kt::stop") { AudioMsg.stop("mic-1") },
        Producer("session.audio_state.json", "protocol/AudioMsg.kt::state") {
            AudioMsg.state(AudioMsg.STATE_DENIED, errorCode = AudioMsg.ERROR_DENIED)
        },
        Producer("session.host_audio.json", "protocol/HostAudioMsg.kt::request") {
            HostAudioMsg.request(true, 1L)
        },
        Producer("session.camera_start.json", "protocol/Msg.kt::cameraStart") { Msg.cameraStart() },
        Producer("session.camera_stop.json", "protocol/Msg.kt::cameraStop") { Msg.cameraStop("cam-1") },
    )

    private fun fileProducers(): List<Producer> = listOf(
        // ---- 会话：文件族 ----
        Producer("session.file_offer.json", "protocol/FileMsg.kt::offer") {
            FileMsg.offer("t-1", "a.txt", 5L, ByteArray(32))
        },
        Producer("session.file_accept.json", "protocol/FileMsg.kt::accept") {
            FileMsg.accept("t-1", 0L, 4096L)
        },
        Producer("session.file_reject.json", "protocol/FileMsg.kt::reject") {
            FileMsg.reject("t-1", FileRejectReason.NoSpace)
        },
        Producer("session.file_chunk.json", "protocol/FileMsg.kt::chunk") {
            FileMsg.chunk("t-1", 0L, byteArrayOf(1, 2, 3))
        },
        Producer("session.file_done.json", "protocol/FileMsg.kt::done") {
            FileMsg.done("t-1", 3L, ByteArray(32), true)
        },
        Producer("session.file_cancel.json", "protocol/FileMsg.kt::cancel") {
            FileMsg.cancel("t-1", "用户取消")
        },
        // ---- 独立文件通道（schema_rev 33）：Android 作为主控端只造这三条 ----
        Producer("session.file_channel_hello.json", "protocol/FileChannelMsg.kt::hello") {
            FileChannelMsg.hello("a".repeat(64))
        },
        Producer("session.file_resume.json", "protocol/FileChannelMsg.kt::resume") {
            FileChannelMsg.resume("t-1", 4096L)
        },
        Producer("session.file_task_control.json", "protocol/FileChannelMsg.kt::control") {
            FileChannelMsg.control("t-1", FileChannelMsg.Action.PAUSE)
        },
        // ---- 剪贴板（schema_rev 34）：Android 已接入，三条都是双向的 ----
        Producer("session.clipboard.json", "protocol/ClipboardMsg.kt::notice") {
            ClipboardMsg.notice(
                ClipboardMsg.Notice(seq = 7, formats = listOf(ClipboardMsg.Format.TEXT), textBytes = 12),
            )
        },
        Producer("session.clipboard_get.json", "protocol/ClipboardMsg.kt::get") {
            ClipboardMsg.get(ClipboardMsg.Get(seq = 7, format = ClipboardMsg.Format.TEXT))
        },
        Producer("session.clipboard_data.json", "protocol/ClipboardMsg.kt::data") {
            ClipboardMsg.data(
                ClipboardMsg.Data(
                    seq = 7,
                    format = ClipboardMsg.Format.TEXT,
                    offset = 0,
                    total = 5,
                    isFinal = true,
                    text = "hello",
                ),
            )
        },
        Producer("session.file_list.json", "protocol/FileBrowseMsg.kt::listRequest") {
            FileBrowseMsg.listRequest("docs")
        },
        Producer("session.file_get.json", "protocol/FileBrowseMsg.kt::getRequest") {
            FileBrowseMsg.getRequest("a.txt", 0L)
        },
        Producer("session.file_mkdir.json", "protocol/FileOpsMsg.kt::mkdirRequest") {
            FileOpsMsg.mkdirRequest("docs", false)
        },
        Producer("session.file_delete.json", "protocol/FileOpsMsg.kt::deleteRequest") {
            FileOpsMsg.deleteRequest("docs", true)
        },
        Producer("session.file_move.json", "protocol/FileOpsMsg.kt::moveRequest") {
            FileOpsMsg.moveRequest("a.txt", "backup/a.txt")
        },
        Producer("session.file_rename.json", "protocol/FileOpsMsg.kt::renameRequest") {
            FileOpsMsg.renameRequest("a.txt", "b.txt")
        },
        Producer("session.file_stat.json", "protocol/FileOpsMsg.kt::statRequest") {
            FileOpsMsg.statRequest(listOf("a.txt"))
        },
        Producer("session.file_copy_start.json", "protocol/FileOpsMsg.kt::copyRequest") {
            FileOpsMsg.copyRequest("c-1", listOf("a.txt"), "backup", true, FileOpsMsg.Conflict.OVERWRITE)
        },
    )

    /**
     * 显式豁免：Android **不构造**的消息（只解析），逐条给理由。
     *
     * 这里不许出现「看起来全覆盖其实只盖一族」：`coverageDeclarationMatchesFixtures` 断言
     * 夹具集合 == 覆盖集合 ∪ 本表，新增消息不登记就红。
     */
    private val INBOUND_ONLY: Map<String, String> = mapOf(
        // 被控端（Android 作被控端）在自己的握手/回包里内联构造，本批不覆盖。
        "session.auth_challenge.json" to "HostSession.kt:321 内联握手帧（被控端方向）；下一批抽 builder",
        "session.camera_list.json" to "HostSession.kt:382 内联回包（被控端方向）；下一批抽 builder",
        "session.audio_list.json" to "HostSession.kt:388 内联回包（被控端方向）；下一批抽 builder",
        "session.camera_state.json" to "HostSession.kt:503/512/521 内联回包（被控端方向）；下一批抽 builder",
        "session.host_audio_state.json" to "HostSession.kt:553/571 内联回包（被控端方向）；下一批抽 builder",
        // 被控端 / 信令服务下发，Android 只解析。
        "session.config.json" to "被控端下发（host → client），Android 只解析",
        // 文件通道的三条被控端下发消息：Android 只解析（公告/令牌校验结果/任务状态）。
        "session.file_channel.json" to "被控端下发（host → client），Android 只解析",
        "session.file_channel_ready.json" to "被控端下发（host → client），Android 只解析",
        "session.file_task_status.json" to "被控端下发（host → client），Android 只解析",
        "session.stats.json" to "被控端上报，Android 只解析",
        "session.input_stats.json" to "被控端上报，Android 只解析",
        "session.input_ack.json" to "被控端回包，Android 只解析",
        "session.lock_screen_ack.json" to "被控端回包，Android 只解析",
        "session.privacy_screen_ack.json" to "被控端回包，Android 只解析",
        "session.lock_state.json" to "被控端上报的锁状态，Android 只解析",
        // schema_rev 32：起共享由被控端的锁屏事件触发，主控端从没发过请求 —— 只有解析方。
        "session.lock_share_state.json" to "被控端上报的锁屏画面共享状态，Android 只解析",
        // schema_rev 36（NYCD-433 任务 B）：画面开关由 desktop_ui 的 lane 驱动（主控端→被控端），
        // Android 主控端没有这个入口，只解析（双向消息里被控端方向是 PR-2 之后的事）。
        "session.video_enable.json" to "画面开关，desktop_ui lane 驱动；Android 不发，只解析",
        // schema_rev 33（独立文件通道）：Android 已接入（NYCD-328 阶段三）。
        // hello / file_resume / file_task_control 三条已转成生产端（见 fileProducers）；
        // 剩下这三条是**被控端下发**，Android 只解析。
        "session.file_channel.json" to "被控端下发（host → client），Android 只解析",
        "session.file_channel_ready.json" to "被控端回包，Android 只解析",
        "session.file_task_status.json" to "被控端推送的任务状态，Android 只解析",
        "session.unlock_ack.json" to "被控端回包，Android 只解析",
        "session.unlock_service_state.json" to "被控端上报的服务状态，Android 只解析",
        "session.viewport_ack.json" to "被控端回包，Android 只解析",
        "session.cursor.json" to "被控端推送的连续状态（host → client），Android 只解析",
        "session.cursor_shape.json" to "被控端推送的位图（host → client），Android 只解析",
        "session.cursor_fallback.json" to "被控端退避事件（host → client），Android 只解析",
        "session.file_copy_progress.json" to "server_to_client 复制进度，Android 只解析",
        "session.file_copy_done.json" to "server_to_client 复制结束，Android 只解析",
        "session.bye.json" to "会话结束由关流表达；Android 无构造点",
        "session.error.json" to "被控端下发，Android 只解析",
        "session.grant.json" to "租约消息当前无 Android 生产者（租约未在手机侧接线）；无构造点",
        "signaling.candidate.json" to "候选由信令服务器按注册候选生成；Android 无构造点",
        "signaling.error.json" to "信令服务下发，Android 只解析",
        "signaling.register_reply.json" to "信令回包，Android 只解析",
        "signaling.lookup_reply.json" to "信令回包，Android 只解析",
        "signaling.connect_reply.json" to "信令回包，Android 只解析",
        "signaling.candidate_reply.json" to "信令回包，Android 只解析",
        "signaling.ping_reply.json" to "信令回包，Android 只解析",
        "signaling.punch_reply.json" to "信令回包，Android 只解析",
        "signaling.peer_state.json" to "信令服务下发的事件，Android 只解析",
    )

    /** 只做信封/分发、不直接对应一条消息的辅助构造器（扫描时豁免）。 */
    private val HELPER_POINTS = setOf("protocol/Msg.kt::envelope")

    private fun fixture(name: String): Map<*, *> {
        val file = File(fixtureDir, name)
        assertTrue("找不到夹具 ${file.path}", file.isFile)
        val parsed = Json.parse(file.readText())
        assertTrue("夹具 $name 顶层不是对象", parsed is Map<*, *>)
        return parsed as Map<*, *>
    }

    private fun required(fixture: Map<*, *>): List<String> =
        (fixture["required"] as? List<*>)?.map { it.toString() } ?: emptyList()

    /** 构造一条报文：写到 `build/wire-kotlin/`（native 回放用），返回**线上 body**。
     *
     * 信令消息线上是 `{id, body}` 信封，夹具与解码器都只认 body —— 这里剥掉信封，
     * 免得回放把一个信封喂给 `DecodeSignaling*Ex` 得到「消息体不是对象」。
     */
    private fun emit(fixture: Map<*, *>, name: String, body: String): Map<*, *> {
        assertEquals(name, fixture["namespace"].toString() + "." + fixture["message"].toString() + ".json")
        val parsed = Json.parse(body)
        assertTrue("$name 构造结果不是对象", parsed is Map<*, *>)
        val root = parsed as Map<*, *>
        val wire = if (fixture["namespace"] == "signaling") {
            val inner = root["body"]
            assertTrue("$name 信令报文缺 body 信封", inner is Map<*, *>)
            Json.stringify(inner)
        } else {
            body
        }
        wireOutDir.mkdirs()
        File(wireOutDir, name).writeText(wire)
        return Json.parse(wire) as Map<*, *>
    }

    @Test
    fun builtJsonCoversRequiredKeys() {
        val problems = mutableListOf<String>()
        for (producer in producers()) {
            val fixture = fixture(producer.fixture)
            val built = emit(fixture, producer.fixture, producer.build())
            val missing = required(fixture).filterNot { built.containsKey(it) }
            if (missing.isNotEmpty()) {
                problems += "${producer.point}（${producer.fixture}）缺必填键 $missing"
                problems += "实际键 ${built.keys.map { it.toString() }.sorted()}"
            }
        }
        assertTrue(problems.joinToString("；"), problems.isEmpty())
    }

    @Test
    fun enumFieldsUseSchemaWireNames() {
        val problems = mutableListOf<String>()
        for (producer in producers()) {
            val fixture = fixture(producer.fixture)
            val built = emit(fixture, producer.fixture, producer.build())
            val enumFields = fixture["enum_fields"] as? Map<*, *> ?: emptyMap<Any?, Any?>()
            for ((field, spec) in enumFields) {
                val row = spec as? Map<*, *> ?: continue
                val wire = (row["wire"] as? List<*>)?.map { it.toString() } ?: emptyList()
                val value = built[field]
                // 可选枚举字段不出现是合法的（缺键 == 默认值）；出现了就必须是 schema 的 wire 名。
                if (value == null) {
                    continue
                }
                if (!wire.contains(value.toString())) {
                    problems += "${producer.fixture}.$field=${value} 不在 $wire"
                }
            }
        }
        assertTrue(problems.joinToString("；"), problems.isEmpty())
    }

    @Test
    fun coverageDeclarationMatchesFixtures() {
        // 覆盖声明与实际覆盖必须一致：每条夹具要么有生产端，要么登记豁免（且理由非空）。
        val covered = producers().map { it.fixture }.toSet()
        val declared = INBOUND_ONLY.keys
        val fixtures = fixtureDir.listFiles()
            ?.map { it.name }
            ?.filter { it.endsWith(".json") }
            ?.toSet()
            ?: emptySet()
        val problems = mutableListOf<String>()
        (fixtures - covered - declared).sorted().forEach {
            problems += "$it 既没有 Kotlin 生产端覆盖，也没有登记豁免"
        }
        (covered + declared - fixtures).sorted().forEach { problems += "$it 已登记但夹具不存在" }
        (covered intersect declared).sorted().forEach { problems += "$it 同时被覆盖与豁免登记" }
        INBOUND_ONLY.filter { it.value.isBlank() }.keys.forEach { problems += "$it 的豁免理由为空" }
        assertTrue(problems.joinToString("；"), problems.isEmpty())
        assertTrue("夹具集合为空：先跑 python protocol/codegen/gen.py", fixtures.isNotEmpty())
    }

    @Test
    fun everyProtocolProducerIsRegistered() {
        // 扫 `app/protocol` 下的 `*.kt`：每个 `Json.stringify(` 的宿主函数都必须是登记过的生产点（或信封辅助）。
        val registered = producers().map { it.point }.toSet() + HELPER_POINTS
        val unregistered = scannedProducers() - registered
        assertTrue("未登记的手写生产点：${unregistered.sorted()}", unregistered.isEmpty())
    }

    /** 从源码里抽「拥有 Json.stringify 的函数」：file::fun 形式的登记键。 */
    private fun scannedProducers(): Set<String> {
        assertTrue("找不到协议源码目录 ${sourceDir.path}", sourceDir.isDirectory)
        val funLine = Regex("""^\s*(?:private|internal|public)?\s*fun\s+([A-Za-z0-9_]+)""")
        val found = mutableSetOf<String>()
        val sources = sourceDir.listFiles()?.filter { it.extension == "kt" } ?: emptyList()
        for (file in sources) {
            var owner = ""
            for (line in file.readLines()) {
                val match = funLine.find(line)
                if (match != null) {
                    owner = match.groupValues[1]
                }
                if (line.contains("Json.stringify(") && owner.isNotEmpty()) {
                    found += "protocol/${file.name}::$owner"
                }
            }
        }
        return found
    }
}
