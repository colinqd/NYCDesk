package com.nycdesk.app.view

/**
 * 「这一刻该不该去建摄像头解码器」——纯判据，JVM 单测钉死。
 *
 * 为什么需要它（2026-12-09 实测）：关掉摄像头再打开，小窗回来了但**永远等不到画面**，
 * 日志是 `camera_no_frame … decoder=false`。原因是关的时候 `DecoderSlot.release()` 把解码器
 * 拆了，而 SurfaceView 的 Surface **没有跟着销毁**（面板只是 GONE），于是再打开时
 * `surfaceCreated` 不会再回调一次 —— 建解码器的唯一入口就此错过。
 *
 * 所以入口不能只有 `surfaceCreated` 一条：面板变可见时，如果 Surface 已经是有效的，
 * 就直接用它建。三条同时成立才动手：
 *   * 面板可见（不可见的 Surface 上解码只是白烧 CPU）；
 *   * Surface 有效（无效的 Surface 上 configure 会抛，或者渲染到没人看的地方）；
 *   * 当前没有解码器（有就复用 —— 重建会丢 GOP，画面要等下一个 IDR）。
 */
object CameraSurfaceGate {

    fun shouldLaunch(panelVisible: Boolean, surfaceValid: Boolean, hasDecoder: Boolean): Boolean =
        panelVisible && surfaceValid && !hasDecoder

    /**
     * 面板刚被关掉时的判据：要拆解码器，但**只在它绑的是这个小窗的 Surface 时**拆
     * （`DecoderSlot.releaseIf` 负责身份比较，这里只回答"该不该动手"）。
     */
    fun shouldRelease(panelVisible: Boolean): Boolean = !panelVisible
}
