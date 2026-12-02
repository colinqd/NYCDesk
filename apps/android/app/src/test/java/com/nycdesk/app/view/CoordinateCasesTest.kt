package com.nycdesk.app.view

import com.nycdesk.app.protocol.Json
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.junit.runners.Parameterized
import java.io.File
import kotlin.math.abs
import kotlin.math.max
import kotlin.math.min

/**
 * 三端坐标一致性的 Kotlin 一端：期望值全部来自 `tests/fixtures/geometry/coordinate_cases.json`。
 *
 * 这里不做任何“把期望值算一遍”的事——用例文件才是单一事实源，测试只负责把同一组几何
 * 输入喂给 [RemoteViewport]，再与文件里的数字比对。若某条用例在这里对不上，说明
 * Android 端的落点换算与桌面端（Dart）或宿主端（C++）分叉，而不是期望值写错了。
 *
 * Android 的 [RemoteViewport] 没有“三档缩放”这个概念：它只有 contain + 捏合倍数。
 * 三档在这里被换算成捏合倍数（fit=1、fill=cover/contain、actual=1/(dpr*contain)），
 * scroll 被换算成捏合锚点。这是端内 API 的差异，不是几何口径的差异——换算过程本身
 * 也被断言（内容矩形与原点必须与文件一致），所以换算错了会红。
 *
 * 归一值按整数精确比对（容差 0）：放宽到 ±1 会把「三端口径差一格」这种错位吸收掉，
 * 而那正是本文件要防的事。
 */
@RunWith(Parameterized::class)
class CoordinateCasesTest(private val case: CoordinateCase) {

    companion object {
        @JvmStatic
        @Parameterized.Parameters(name = "{0}")
        fun cases(): List<CoordinateCase> = loadCases()
    }

    @Test
    fun `落点归一与内容矩形符合单一事实源`() {
        val viewport = case.body.obj("viewport")
        val frame = case.body.obj("frame")
        val expected = case.body.obj("expect")
        val expectedContent = expected.obj("content")
        val expectedOrigin = expected.obj("origin")
        val scroll = case.body.obj("scroll")
        val point = case.body.obj("point")
        val mode = case.body["mode"] as String

        val vw = viewport.num("w")
        val vh = viewport.num("h")
        val fw = frame.num("w")
        val fh = frame.num("h")
        val contentW = expectedContent.num("w")
        val contentH = expectedContent.num("h")

        // 三档 → 捏合倍数：RemoteViewport 的 scale 是「相对**桌面** contain 的倍数」。
        // 裁剪用例里 frame 只是桌面的一块，基准必须是 desktop（没有 desktop 字段时等于整帧）。
        val source = case.body["source"] as? Map<*, *>
        val desktop = case.body["desktop"] as? Map<*, *>
        val desktopW = desktop?.let { (it["w"] as Number).toDouble() } ?: fw
        val desktopH = desktop?.let { (it["h"] as Number).toDouble() } ?: fh
        val containScale = min(vw / desktopW, vh / desktopH)
        val baseScale = when (mode) {
            "fit" -> containScale
            "fill" -> max(vw / desktopW, vh / desktopH)
            "actual" -> 1.0 / case.body.num("dpr")
            else -> throw IllegalArgumentException("未知 mode：$mode")
        }
        val pinchScale = baseScale * case.body.num("zoom") / containScale

        val viewportState = RemoteViewport()
        viewportState.setRemoteSize(desktopW.toInt(), desktopH.toInt())
        viewportState.reset()
        // 裁剪模式（schema_rev 22）：用例带 source 时，这一帧只覆盖桌面的一部分。
        // 传的是**像素**（source / desktop），与生产路径完全一致 —— 生产里这两个数来自
        // viewport_ack 的 crop_* / source_*。
        if (source != null) {
            viewportState.setSource(
                SourceRect.fromCrop(
                    sourceWidth = (desktop!!["w"] as Number).toInt(),
                    sourceHeight = (desktop["h"] as Number).toInt(),
                    cropX = (source["left"] as Number).toInt(),
                    cropY = (source["top"] as Number).toInt(),
                    cropWidth = (source["w"] as Number).toInt(),
                    cropHeight = (source["h"] as Number).toInt(),
                ),
            )
        }

        if (abs(pinchScale - 1.0) > 1e-9) {
            // scroll 是“相对居中的平移量”，换算成捏合锚点：offset = base.offset - B*(s-1)*(a-0.5)。
            val base = viewportState.fit(vw, vh)
            val anchorX = 0.5 + scroll.num("x") / (base.contentWidth * (pinchScale - 1.0))
            val anchorY = 0.5 + scroll.num("y") / (base.contentHeight * (pinchScale - 1.0))
            assertTrue(
                "${case.id} 锚点超出捏合可达范围：($anchorX, $anchorY)",
                anchorX in 0.0..1.0 && anchorY in 0.0..1.0,
            )
            val focusX = base.offsetX + anchorX * base.contentWidth
            val focusY = base.offsetY + anchorY * base.contentHeight
            assertTrue(
                "${case.id} 捏合没有生效（倍数 $pinchScale）",
                viewportState.applyPinch(vw, vh, focusX, focusY, pinchScale),
            )
        } else {
            assertEquals("${case.id} 倍数为 1 时不允许 scroll", 0.0, scroll.num("x"), 1e-9)
            assertEquals("${case.id} 倍数为 1 时不允许 scroll", 0.0, scroll.num("y"), 1e-9)
        }

        val fit = viewportState.fit(vw, vh)
        // 裁剪用例断言的是 frame_rect（桌面基准下这一帧画在哪儿）；content/origin 那两项是
        // 「帧 fit」口径（Dart 桌面端仍在用，Android 在放大裁剪时不再按那个口径摆放）。
        val frameRect = expected["frame_rect"] as? Map<*, *>
        if (frameRect != null) {
            assertEquals("${case.id} 帧宽", (frameRect["w"] as Number).toDouble(), fit.contentWidth, 1e-3)
            assertEquals("${case.id} 帧高", (frameRect["h"] as Number).toDouble(), fit.contentHeight, 1e-3)
            assertEquals("${case.id} 帧原点 x", (frameRect["left"] as Number).toDouble(), fit.offsetX, 1e-3)
            assertEquals("${case.id} 帧原点 y", (frameRect["top"] as Number).toDouble(), fit.offsetY, 1e-3)
        } else {
            assertEquals("${case.id} 内容宽", contentW, fit.contentWidth, 1e-3)
            assertEquals("${case.id} 内容高", contentH, fit.contentHeight, 1e-3)
            assertEquals("${case.id} 内容原点 x", expectedOrigin.num("x"), fit.offsetX, 1e-3)
            assertEquals("${case.id} 内容原点 y", expectedOrigin.num("y"), fit.offsetY, 1e-3)
        }

        val (normX, normY) = fit.normalize(point.num("x"), point.num("y"))
        assertEquals("${case.id} 归一 x", expected.int("normX"), normX)
        assertEquals("${case.id} 归一 y", expected.int("normY"), normY)
    }
}

/** 用例 id 进 JUnit 报告，失败时能直接定位到 JSON 里的哪一条。 */
data class CoordinateCase(val id: String, val body: Map<String, Any?>) {
    override fun toString(): String = id
}

@Suppress("UNCHECKED_CAST")
private fun Map<String, Any?>.obj(key: String): Map<String, Any?> = this[key] as Map<String, Any?>

private fun Map<String, Any?>.num(key: String): Double = (this[key] as Number).toDouble()

private fun Map<String, Any?>.int(key: String): Int = (this[key] as Number).toInt()

/** 从工作目录向上找用例文件：Gradle 的单测工作目录是模块目录，不同跑法层级不同。 */
@Suppress("UNCHECKED_CAST")
private fun loadCases(): List<CoordinateCase> {
    var directory: File? = File("").absoluteFile
    repeat(8) {
        val candidate = File(directory, "tests/fixtures/geometry/coordinate_cases.json")
        if (candidate.isFile) {
            val document = Json.parse(candidate.readText(Charsets.UTF_8)) as Map<String, Any?>
            return (document["cases"] as List<*>).map { item ->
                val body = item as Map<String, Any?>
                CoordinateCase(body["id"] as String, body)
            }
        }
        directory = directory?.parentFile
    }
    throw IllegalStateException("找不到 tests/fixtures/geometry/coordinate_cases.json（cwd=${File("").absolutePath}）")
}
