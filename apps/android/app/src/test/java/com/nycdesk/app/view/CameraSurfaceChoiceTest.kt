package com.nycdesk.app.view

import org.junit.Assert.assertEquals
import org.junit.Test

/**
 * 摄像头帧只能绑一块 Surface；绑错（或两块都绑）就是用户报的「点了没图像」。
 */
class CameraSurfaceChoiceTest {

    @Test
    fun cameraOffBindsNothing() {
        assertEquals(
            CameraSurfaceTarget.NONE,
            chooseCameraSurfaceTarget(
                cameraOn = false,
                controlPageVisible = true,
                picturePageVisible = true,
            ),
        )
    }

    @Test
    fun controlPageGetsPreviewEvenBeforeEnteringPicture() {
        assertEquals(
            CameraSurfaceTarget.CONTROL_PREVIEW,
            chooseCameraSurfaceTarget(
                cameraOn = true,
                controlPageVisible = true,
                picturePageVisible = false,
            ),
        )
    }

    @Test
    fun pictureLayerGetsStreamAfterLeavingControlPage() {
        assertEquals(
            CameraSurfaceTarget.PICTURE_PANEL,
            chooseCameraSurfaceTarget(
                cameraOn = true,
                controlPageVisible = false,
                picturePageVisible = true,
            ),
        )
    }

    @Test
    fun controlPageWinsWhenBothVisible() {
        // 切换的那一帧两块都可能可见：必须是控制页拿到，否则用户看着按钮却拿不到帧。
        assertEquals(
            CameraSurfaceTarget.CONTROL_PREVIEW,
            chooseCameraSurfaceTarget(
                cameraOn = true,
                controlPageVisible = true,
                picturePageVisible = true,
            ),
        )
    }

    @Test
    fun neitherLayerVisibleBindsNothing() {
        assertEquals(
            CameraSurfaceTarget.NONE,
            chooseCameraSurfaceTarget(
                cameraOn = true,
                controlPageVisible = false,
                picturePageVisible = false,
            ),
        )
    }
}
