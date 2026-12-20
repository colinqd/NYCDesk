package com.nycdesk.app

import java.io.File
import com.nycdesk.app.support.MainActivitySource
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 摄像头帧只有**一块**画布在接（NYCD-263）。
 *
 * 用户 2026-12-14：「现在的播放画面位于控制页面的文件按钮下面…需要查清楚是否在别的地方进行了
 * 播放。如果是需要切换回来，并删除掉错误的画布。」—— 控制页流程里那块（通道卡最后一行
 * 「文件互传」下面）是**要用的**；画面页里那块浮动小窗是后来被骂的「以前的摄像头播放页面」，
 * 必须整段删掉。改前两处都能当播放面，帧交给哪一块取决于页面可见性。
 *
 * # 为什么断言源码而不是视图树
 *
 * 这两块画布都在 `MainActivity` 的 View 构造里（`buildControlPage` / `buildSessionPane`），
 * 而 JVM 单测建不出 Activity（`onCreate` 会起 socket、前台服务与权限）。仓库里已有同一条先例
 * （`ControllerPageTest`：「删掉的东西必须真的不在了」用读源码断言）。两条纪律照旧：
 *  1. 路径找不到**直接失败**，不 skip —— 一条永远绿的断言等于没有断言；
 *  2. 只断言「坏东西不在」不够，同一用例里必须断言「替代物在」，否则把整页删空也能绿。
 */
class CameraCanvasWiringTest {

    private val mainActivity: String = MainActivitySource.text

    /**
     * 两块录制器的状态机（R-16 第 2 步搬进 `capture/RecorderHost.kt`）。
     * 「谁消费哪一路流」「销毁时两块都要收尾」的断言一部分落在这个文件里。
     */
    private val recorder: String = MainActivitySource.textOf("capture/RecorderHost.kt")

    @Test
    fun floatingCameraWindowIsGoneWithItsGeometry() {
        // 画面页那块浮动小窗：构造它的方法、保存它的字段、拖动与几何判据一起删。
        assertFalse(
            "画面页的浮动摄像头小窗必须整段删掉（buildCameraPanel）",
            mainActivity.contains("buildCameraPanel"),
        )
        assertFalse("浮动小窗的字段不许留（cameraPanel）", mainActivity.contains("cameraPanel"))
        assertFalse("浮动小窗的 × 开关只属于它自己，一起删（onCameraToggled）", mainActivity.contains("onCameraToggled"))
        assertFalse("浮动小窗的几何判据不许留（CameraPreviewLayout）", mainActivity.contains("CameraPreviewLayout"))
        assertFalse("浮动小窗的可拖动位移判据不许留（CameraDock）", mainActivity.contains("CameraDock"))
        assertFalse(
            "旧浮窗的无障碍标识必须消失；新截图/录像错误文案允许包含「摄像头画面」",
            mainActivity.contains("contentDescription = \"摄像头画面\""),
        )
        // 只为它存在的两个纯几何文件也必须删掉：留着就是「默认关闭的坏路径」。
        for (relative in listOf("view/CameraDock.kt", "view/CameraPreviewLayout.kt", "view/CameraSurfaceChoice.kt")) {
            assertFalse("这个文件只为浮动小窗/两块画布挑选而存在，必须删除：$relative", sourceFileOrNull(relative) != null)
        }
    }

    private fun sourceFileOrNull(relative: String): File? =
        listOf(File("src/main/java/com/nycdesk/app/$relative"), File("app/src/main/java/com/nycdesk/app/$relative"))
            .firstOrNull { it.isFile }

    @Test
    fun controlPageCanvasIsTheOnlyCameraSurface() {
        // 好东西在：摄像头画面还在，但它是**浮窗**，挂在整块会话层上（两个页面共用）。
        assertTrue(
            "摄像头浮窗必须还在（buildCameraWindow）",
            mainActivity.contains("buildCameraWindow"),
        )
        assertTrue(
            "浮窗必须挂在两个页面的共同父容器上（sessionHost）",
            mainActivity.contains("host.addView(buildCameraWindow())"),
        )
        assertTrue(
            "浮窗必须能拖动/缩放并把位置持久化（attachCameraWindowGestures / persistCameraWindowPlace）",
            mainActivity.contains("attachCameraWindowGestures") &&
                mainActivity.contains("persistCameraWindowPlace"),
        )
        assertFalse(
            "画布不许再固定嵌回通道卡里（那样就又不能拖/不能缩放）",
            mainActivity.contains("lanesCard.body.addView(buildCameraCanvas())"),
        )
        // 摄像头画布是一块自绘容器（[CameraCanvasView]，内部 TextureView），远端桌面仍是 SurfaceView。
        // 两块各自只有一块：多出来任何一块都说明又有人建了第二个播放面。
        val canvases = Regex("CameraCanvasView\\(").findAll(mainActivity).count()
        assertEquals("摄像头画布必须只有一块（CameraCanvasView），实际 $canvases 块", 1, canvases)
        val surfaces = Regex("SurfaceView\\(this\\)").findAll(mainActivity).count()
        assertEquals("SurfaceView 只该剩远端桌面那一块，实际 $surfaces 块", 1, surfaces)
    }

    @Test
    fun frameDispatchDoesNotConsultAnyPageVisibility() {
        // 2026-12-14 的机制：帧分发按「画面页浮动小窗是否可见」来判，控制页那块画布永远
        // 拿不到帧。判据只剩「有没有绑着解码器」。
        val dispatch = mainActivity
            .substringAfter("sess.onCameraFrame = {", missingDelimiterValue = "")
            .substringBefore("sess.onFrame = {", missingDelimiterValue = "")
        assertTrue("没找到 sess.onCameraFrame 分发块：断言落在空串上会永远绿", dispatch.isNotEmpty())
        assertFalse("摄像头帧的分发不许再看窗口可见性", dispatch.contains("visibility"))
        assertTrue("分发块必须把帧交给唯一画布", dispatch.contains("cameraPlayback.submit(frame)"))
    }

    @Test
    fun cameraOverlayHasCaptureControlsAndSitsAboveDesktopVideo() {
        assertTrue("远端桌面 SurfaceView 必须留在窗口内容层下方", mainActivity.contains("setZOrderOnTop(false)"))
        assertTrue("桌面 SurfaceView 的媒体层级必须显式声明", mainActivity.contains("setZOrderMediaOverlay(true)"))
        assertTrue("摄像头浮窗必须提升到桌面视频之上", mainActivity.contains("cameraWindow.bringToFront()"))
        assertTrue("摄像头浮窗必须提供截图按钮", mainActivity.contains("barButton(\"截图\")"))
        assertTrue("摄像头浮窗必须提供录像/停止按钮", mainActivity.contains("barButton(\"录像\")"))
        assertTrue("截图必须保存摄像头 TextureView 内容", mainActivity.contains("CameraScreenshotStore.save(this, bitmap)"))
        // R-16 第 2 步：录制器本体搬进 capture/RecorderHost.kt，断言内容不变、读的文件换人。
        assertTrue("录像必须使用摄像头 H.264 流封装 MP4", recorder.contains("H264Mp4Recorder(") &&
                recorder.contains("H264Mp4Recorder.Kind.CAMERA"))
        assertTrue("录像帧必须来自摄像头第二路流", mainActivity.contains("recorderHost.offerCamera(frame)"))
    }

    @Test
    fun cameraAndDesktopRecordersConsumeOnlyTheirOwnVideoStreams() {
        val camera = mainActivity.substringAfter("sess.onCameraFrame = {")
            .substringBefore("sess.onFrame = {")
        val desktop = mainActivity.substringAfter("sess.onFrame = {")
            .substringBefore("videoPath.onFrame(frame)")
        // R-16 第 2 步：投递口换成 recorderHost 的两个方法，断言含义不变（各消费各的流）。
        assertTrue("摄像头录像必须消费摄像头流", camera.contains("recorderHost.offerCamera(frame)"))
        assertFalse("摄像头录像不得消费桌面流", desktop.contains("recorderHost.offerCamera(frame)"))
        assertTrue("远程桌面录屏必须消费桌面流", desktop.contains("recorderHost.offerScreen(frame)"))
        assertFalse("远程桌面录屏不得消费摄像头流", camera.contains("recorderHost.offerScreen(frame)"))
    }

    @Test
    fun activityDestroyFinalizesBothIndependentRecorders() {
        val destroy = mainActivity.substringAfter("override fun onDestroy()")
            .substringBefore("super.onDestroy()")
        assertTrue("Activity 销毁时必须两块一起收尾", destroy.contains("recorderHost.stopAll()"))
        // 收尾本体在 RecorderHost（R-16 第 2 步）：两块录制器各停一次，缺一个 MP4 就永远等不到发布。
        val stopAll = recorder.substringAfter("fun stopAll()").substringBefore("}")
        assertTrue("销毁收尾必须停摄像头录像", stopAll.contains("camera?.stop()"))
        assertTrue("销毁收尾必须停桌面录屏", stopAll.contains("screen?.stop()"))
    }

    @Test
    fun decoderBindAndFrameDeliveryAreObservableInLogs() {
        assertTrue(
            "解码器就绪时必须留一行可分辨的日志（surface 身份 + 已交付帧数）",
            mainActivity.contains("camera_decoder_bind"),
        )
        assertTrue(
            "「等不到首帧」那行必须带上真正交给解码器的帧数",
            mainActivity.contains("delivered="),
        )
        // 1 Hz 诊断行是延迟判据的可执行入口（reports/NYCD-263.md「延迟读数怎么读」）：
        // 四个字段少一个，判据就无法从日志上落地。
        for (field in listOf("camera_stat fps=", " in=", " delivered=", " queued=", " latency=")) {
            assertTrue("诊断行必须带字段：$field", mainActivity.contains(field))
        }
    }
}
