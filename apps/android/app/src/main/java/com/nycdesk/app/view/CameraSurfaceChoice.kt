package com.nycdesk.app.view

/** 当前该接摄像头帧的那一块 Surface。 */
enum class CameraSurfaceTarget {
    NONE,
    CONTROL_PREVIEW,
    PICTURE_PANEL,
}

/**
 * 摄像头帧该绑在哪一块 Surface 上 —— 纯判据，不碰 android.*。
 *
 * 用户 2026-12-11 报「摄像头按钮不好用，没有打开小窗口，也没有图像」。根因不在采集：
 * 宿主日志里 `camera_tx frames=272` 说明画面一直在发；问题是小窗**只建在画面层**
 * （`stage`），控制页上根本没有落点 —— 点了按钮，被控端摄像头真的开了，屏幕上却
 * 什么都不出现。
 *
 * 补上控制页预览之后，同一个会话里就有两块 Surface 都可能接流。规则只有一条：
 * **用户正在看的那一层拿流，而且只能有一块**。两块同时绑解码器时，帧会被写进看不见的
 * 那一条，症状与「点了没图像」一模一样，而这类错误在界面上完全看不出来 —— 所以判据
 * 必须是一个可以被单测钉死的函数，而不是两处 `if` 各写一半。
 *
 * 控制页优先于画面层：两者同时可见只发生在切换的一帧（`enterPictureUi` 先收起控制页），
 * 真出现了也必须是控制页那一块 —— 它上面有按钮，用户下一眼要看的是它。
 */
fun chooseCameraSurfaceTarget(
    cameraOn: Boolean,
    controlPageVisible: Boolean,
    picturePageVisible: Boolean,
): CameraSurfaceTarget = when {
    !cameraOn -> CameraSurfaceTarget.NONE
    controlPageVisible -> CameraSurfaceTarget.CONTROL_PREVIEW
    picturePageVisible -> CameraSurfaceTarget.PICTURE_PANEL
    else -> CameraSurfaceTarget.NONE
}
