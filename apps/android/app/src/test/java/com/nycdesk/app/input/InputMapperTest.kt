package com.nycdesk.app.input

import org.junit.Assert.assertEquals
import org.junit.Test

/**
 * InputMapper 的 JVM 单测：不依赖 Android 框架、不依赖模拟器。
 */
class InputMapperTest {

    @Test
    fun absoluteBounds_mapToProtocolRange() {
        assertEquals(0, InputMapper.normalize(0.0))
        assertEquals(10000, InputMapper.normalize(1.0))
        assertEquals(5000, InputMapper.normalize(0.5))
        assertEquals(2500, InputMapper.normalize(0.25))
    }

    @Test
    fun absoluteOutOfRange_isClamped() {
        assertEquals(0, InputMapper.normalize(-0.25))
        assertEquals(0, InputMapper.normalize(-3.0))
        assertEquals(10000, InputMapper.normalize(1.0001))
        assertEquals(10000, InputMapper.normalize(42.0))
    }

    @Test
    fun absoluteRounding_isHalfAwayFromZero() {
        assertEquals(1235, InputMapper.normalize(0.123456)) // 1234.56
        assertEquals(1, InputMapper.normalize(0.00005)) // 0.5 → 1
        assertEquals(0, InputMapper.normalize(0.00004)) // 0.4 → 0
        assertEquals(10000, InputMapper.normalize(0.99999)) // 9999.9 → 10000
    }

    @Test
    fun nonFiniteInput_mapsToZero() {
        assertEquals(0, InputMapper.normalize(Double.NaN))
    }

    @Test
    fun absolutePoint_pairsBothAxes() {
        val point = InputMapper.normalizePair(0.5, 1.0)
        assertEquals(5000, point.x)
        assertEquals(10000, point.y)
        assertEquals(NormalizedPoint(0, 5000), InputMapper.normalizePair(-1.0, 0.5))
    }

    @Test
    fun relative_fractionalDeltasAccumulateBeforeRounding() {
        val accumulator = RelativeAccumulator()
        repeat(4) { accumulator.add(0.125, -0.05) }

        assertEquals(0.5, accumulator.accumulatedX, 1e-9)
        assertEquals(-0.2, accumulator.accumulatedY, 1e-9)
        assertEquals(NormalizedDelta(1, 0), accumulator.drain())
        assertEquals(0.0, accumulator.accumulatedX, 0.0)
        assertEquals(0.0, accumulator.accumulatedY, 0.0)
    }

    @Test
    fun relative_negativeDeltasRoundAwayFromZero() {
        val accumulator = RelativeAccumulator()
        accumulator.add(-0.5, -1.6)

        assertEquals(NormalizedDelta(-1, -2), accumulator.drain())
    }

    @Test
    fun relative_drainIsIdempotentAndResetClears() {
        val accumulator = RelativeAccumulator()
        accumulator.add(2.4, 3.6)
        assertEquals(NormalizedDelta(2, 4), accumulator.drain())
        assertEquals(NormalizedDelta(0, 0), accumulator.drain())

        accumulator.add(7.0, 8.0)
        accumulator.reset()
        assertEquals(NormalizedDelta(0, 0), accumulator.drain())
    }
}
