package com.nycdesk.app.protocol

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

class JsonTest {

    @Test
    fun parse_scalarsAndNested() {
        val root = Json.parse(
            """{"id":112,"body":{"nonce":7,"ok":true,"name":"n","nothing":null,"arr":[1,2]}}""",
        ) as Map<*, *>
        assertEquals(112L, root.long("id"))
        val body = root.obj("body")!!
        assertEquals(7L, body.long("nonce"))
        assertEquals(true, body["ok"])
        assertEquals("n", body.str("name"))
        assertNull(body["nothing"])
        assertEquals(listOf(1L, 2L), body["arr"])
    }

    @Test
    fun stringify_roundTripsEscapesAndOrder() {
        val value = Json.obj(
            "text" to "a\"b\\c\n\t",
            "n" to 42L,
            "b" to false,
            "list" to listOf("x", 1L),
        )
        val wire = Json.stringify(value)
        assertEquals("""{"text":"a\"b\\c\n\t","n":42,"b":false,"list":["x",1]}""", wire)
        assertEquals(value, Json.parse(wire))
    }

    @Test(expected = IllegalArgumentException::class)
    fun parse_rejectsTrailingGarbage() {
        Json.parse("""{"a":1} trailing""")
    }
}
