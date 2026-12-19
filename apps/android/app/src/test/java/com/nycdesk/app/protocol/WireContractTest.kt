package com.nycdesk.app.protocol

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File

/**
 * R-05 跨语言 wire 契约：Kotlin 手写构造的报文对着 `tests/contract/fixtures/kotlin/` 断言。
 *
 * 为什么需要这一层（#79 / R-02 的根因）：协议一族原本有四份各自实现的判别表，Kotlin 的用例
 * 只对照自己写死的期望值。于是「必填键少一个」（`ok`）在一端全绿，真机上表现为静默丢弃 +
 * 超时。夹具由 `protocol/codegen/emit_wire.py` 从 schema 产出，是 Kotlin 与 native 共用的
 * **同一份事实**：这里断言构造的 JSON 键集 ⊇ required，native 那边把同一份 valid 喂进
 * `Decode<Msg>Ex`。任何一端少键都会在那一端先红。
 *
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

    private val wireOutDir = File("build/wire-kotlin")

    /** 一条消息的 Kotlin 生产端：夹具名 + 构造函数（构造器就是被检查的对象本身）。 */
    private class Producer(val fixture: String, val build: () -> String)

    private fun producers(): List<Producer> = listOf(
        Producer("session.file_list.json") { FileBrowseMsg.listRequest("docs") },
        Producer("session.file_get.json") { FileBrowseMsg.getRequest("a.txt", 0L) },
        Producer("session.file_offer.json") {
            FileMsg.offer("t-1", "a.txt", 5L, ByteArray(32))
        },
        Producer("session.file_accept.json") { FileMsg.accept("t-1", 0L, 4096L) },
        Producer("session.file_reject.json") {
            FileMsg.reject("t-1", FileRejectReason.NoSpace)
        },
        Producer("session.file_chunk.json") { FileMsg.chunk("t-1", 0L, byteArrayOf(1, 2, 3)) },
        Producer("session.file_done.json") { FileMsg.done("t-1", 3L, ByteArray(32), true) },
        Producer("session.file_cancel.json") { FileMsg.cancel("t-1", "用户取消") },
        Producer("session.file_mkdir.json") { FileOpsMsg.mkdirRequest("docs", false) },
        Producer("session.file_delete.json") { FileOpsMsg.deleteRequest("docs", true) },
        Producer("session.file_move.json") { FileOpsMsg.moveRequest("a.txt", "backup/a.txt") },
        Producer("session.file_rename.json") { FileOpsMsg.renameRequest("a.txt", "b.txt") },
        Producer("session.file_stat.json") { FileOpsMsg.statRequest(listOf("a.txt")) },
        Producer("session.file_copy_start.json") {
            FileOpsMsg.copyRequest("c-1", listOf("a.txt"), "backup", true, FileOpsMsg.Conflict.OVERWRITE)
        },
    )

    private fun fixture(name: String): Map<*, *> {
        val file = File(fixtureDir, name)
        assertTrue("找不到夹具 ${file.path}", file.isFile)
        val parsed = Json.parse(file.readText())
        assertNotNull("夹具 $name 顶层不是对象", parsed as? Map<*, *>)
        return parsed as Map<*, *>
    }

    private fun required(fixture: Map<*, *>): List<String> =
        (fixture["required"] as? List<*>)?.map { it.toString() } ?: emptyList()

    private fun emit(name: String, body: String): Map<*, *> {
        wireOutDir.mkdirs()
        File(wireOutDir, name).writeText(body)
        val parsed = Json.parse(body)
        assertNotNull("$name 构造结果不是对象", parsed as? Map<*, *>)
        return parsed as Map<*, *>
    }

    @Test
    fun builtJsonCoversRequiredKeys() {
        val problems = mutableListOf<String>()
        for (producer in producers()) {
            val fixture = fixture(producer.fixture)
            val body = producer.build()
            val built = emit(producer.fixture, body)
            assertEquals(producer.fixture, fixture["namespace"].toString() + "." +
                fixture["message"].toString() + ".json")
            val missing = required(fixture).filterNot { built.containsKey(it) }
            if (missing.isNotEmpty()) {
                problems += "${producer.fixture} 缺必填键 $missing（实际键 ${built.keys.map { it.toString() }.sorted()}）"
            }
        }
        assertTrue(problems.joinToString("；"), problems.isEmpty())
    }

    @Test
    fun enumFieldsUseSchemaWireNames() {
        val problems = mutableListOf<String>()
        for (producer in producers()) {
            val fixture = fixture(producer.fixture)
            val built = emit(producer.fixture, producer.build())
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
    fun fixturesCoverEveryKotlinProducer() {
        // 反向断言：夹具目录里**手机作为生产者**的消息都必须有构造器在册（防止新增消息只写夹具）。
        // 两条例外是 server_to_client 的进度/结束：Android 只解析，不构造。
        val known = producers().map { it.fixture }.toSet()
        val inboundOnly = setOf("session.file_copy_progress.json", "session.file_copy_done.json")
        val produced = fixtureDir.listFiles { file -> file.name.startsWith("session.file_") }
            ?.map { it.name }
            ?.toSet()
            ?: emptySet()
        val uncovered = produced - known - inboundOnly
        assertTrue("缺少 Kotlin 生产端覆盖：${uncovered.sorted()}", uncovered.isEmpty())
    }
}
