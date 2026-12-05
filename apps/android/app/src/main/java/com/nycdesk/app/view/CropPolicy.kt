package com.nycdesk.app.view

/**
 * 上报给被控端的可视区是「整块桌面」还是「当前看的那一块」（schema_rev 22 的裁剪开关）。
 *
 * 为什么默认必须是 [Full]（2026-12-05 真机「拖放显示不全」）：裁剪意味着**被控端只发它以为
 * 你在看的那一块**。用户一平移，露出的是还没被编码过的像素，而新的一帧要等一次
 * `viewport_out → ack → 强制 IDR` 的往返（现场中继 RTT 869 ms）才有内容 —— 拖动的整段时间里
 * 新露出的那块是空的。整帧下发时这个洞**在结构上不存在**：桌面的每个像素都在手里，
 * 平移只是换一块采样，一个新包都不用发。
 */
enum class ViewportMode {
    /** 整帧：被控端发整块桌面，客户端自己缩放/裁剪给自己看（默认）。 */
    Full,

    /** 裁剪：被控端只发可视区那一块。只在带宽装不下整帧**且**用户已经静止时成立。 */
    Cropped,
}

/**
 * 「这一份几何该按整帧还是要裁剪」的判据（纯函数，可 JVM 穷举）。
 *
 * 两个条件缺一不可，而且都必须是**可观测的事实**：
 *   * 静止 [IDLE_FOR_CROP_MS]：裁剪的代价是「一动手就要等一个往返」。用户静止时没有动手，
 *     这个代价为零；只要他还在动，裁剪就是在给他挖洞。
 *   * 码率装不下 [FULL_FRAME_MIN_KBPS]：被控端的自适应目标码率是它自己对链路的判断。
 *     目标为 0 = 自适应没启用/还没回报，那不是"带宽不足"的证据，按整帧走。
 *
 * 为什么不用"分辨率降到多少档"当判据：档位是被控端的实现细节，而"整帧在这个码率下还剩
 * 多少画质"是主控端可以直接算的账 —— 6 Mbps 下整帧 1920×1080 的画质下降是可接受的代价，
 * 空洞不是（见 [ViewportMode.Full]）。
 */
object CropPolicy {

    /** 用户静止多久才允许降级成裁剪。低于一次往返（现场 869 ms）就没有意义了。 */
    const val IDLE_FOR_CROP_MS: Long = 2_000L

    /**
     * 低于这个目标码率才认为「整帧装不下」。
     *
     * 2500 kbps 对应 1920×1080@30 的静态桌面：整帧在这一档以下会明显糊，而裁剪能把它救回来；
     * 高于它时裁剪省下的带宽换不来用户能看见的收益，代价却是每次平移一个往返。
     */
    const val FULL_FRAME_MIN_KBPS: Int = 2_500

    data class Decision(val mode: ViewportMode, val reason: String) {
        val cropped: Boolean get() = mode == ViewportMode.Cropped
    }

    fun decide(idleMs: Long, targetKbps: Int): Decision {
        // 目标码率 0 = 自适应没启用或还没回报：没有"带宽不足"的证据，按整帧走。
        if (targetKbps <= 0) return Decision(ViewportMode.Full, "no_target")
        if (targetKbps >= FULL_FRAME_MIN_KBPS) return Decision(ViewportMode.Full, "bandwidth_ok")
        if (idleMs < IDLE_FOR_CROP_MS) return Decision(ViewportMode.Full, "active")
        return Decision(ViewportMode.Cropped, "idle_low_bandwidth")
    }
}
