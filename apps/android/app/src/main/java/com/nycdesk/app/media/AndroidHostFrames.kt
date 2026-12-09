package com.nycdesk.app.media

import android.app.Activity
import android.content.Context
import android.content.Intent
import android.media.projection.MediaProjection
import android.media.projection.MediaProjectionManager
import com.nycdesk.app.net.host.FrameSource
import com.nycdesk.app.net.host.HostEngine

/**
 * 会话宿主的采集端工厂：把系统授权结果变成一台 [AndroidFrameSource]。
 *
 * 191 的接缝是 `HostEngine.HostFrames.create(projectionData: Intent?)`，而全仓在此之前
 * **没有一处调用 `getMediaProjection()`** —— 授权对话框能弹出来，但没人把结果换成
 * `MediaProjection`。这一层就是那一跳，接线方只需一行：`hostEngine.frames = AndroidHostFrames(this)`。
 *
 * 两条约束决定了这里的形状：
 *   * `getMediaProjection()` 必须在 `mediaProjection` 类型的前台服务**真的进入前台**之后调用
 *     （Android 14 起系统直接拒绝）。`HostService.start(...)` 只是发出 start 请求，服务是在
 *     另一条线程上 `startForeground` 的；在 `create()` 里立刻取会在模拟机上拿到 null
 *     （表现就是「已连接、零帧、随后断开」）。所以这里只传一个**惰性**供应函数，
 *     真正取 projection 的时机是会话建立后的 `FrameSource.start()`。
 *   * [needsUserConsent] 恒为 true：授权只在本进程本次会话内有效（规格 §3），撤销之后同一个
 *     `MediaProjection` 永久失效，复用只会再黑一次。每次开会话重新问一次是唯一不会骗人的选择。
 *
 * 失败不抛：拿不到 projection 就把 `{ null }` 交给 [AndroidFrameSource]，它的 `start()` 会以
 * 「缺少屏幕共享授权（MediaProjection）」上报，`needsUserConsent()` 保持 true，UI 还能再弹一次。
 */
class AndroidHostFrames(
    private val context: Context,
    private val obtainProjection: (Intent) -> MediaProjection? = { data ->
        context.getSystemService(MediaProjectionManager::class.java)
            ?.getMediaProjection(Activity.RESULT_OK, data)
    },
) : HostEngine.HostFrames {

    override fun needsUserConsent(): Boolean = true

    override fun create(projectionData: Intent?): FrameSource {
        // 191 的 onProjectionResult 只在 RESULT_OK 且 data 非空时保存 data，所以到这里非空即已授权。
        // 每次调用都重新问一次系统：第一次可能因为前台服务尚未就绪而拿不到，等真正要开采集时
        // 再问就能拿到。`getMediaProjection` 对同一个 Intent 是幂等的。
        val data = projectionData ?: return AndroidFrameSource(context) { null }
        return AndroidFrameSource(context) {
            runCatching { obtainProjection(data) }.getOrNull()
        }
    }
}
