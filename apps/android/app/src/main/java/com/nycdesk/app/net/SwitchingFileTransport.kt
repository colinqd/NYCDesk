package com.nycdesk.app.net

/**
 * 在「会话内文件族」与「独立文件通道」之间切换的 [FileTransport]。
 *
 * 为什么需要这一层：`FileTransferController` 在会话建立时就被创建（它要立刻能收 offer），
 * 而文件通道的公告是**稍后**才到的 —— 会话认证完成之后被控端才下发端口与令牌。控制器
 * 不该为了这件事重建成两个实例（那会让上一场的进度条接着下一场跑，也会让"正在传的那一条"
 * 在切换瞬间丢掉）。
 *
 * 切换口径：
 *   * 默认走会话内文件族（老宿主、中继模式、文件端口绑不上都落在这里）；
 *   * 文件通道连上之后**新起的**传输走它；已经在途的那一条不迁移（迁移等于把一条正在
 *     校验的传输拆成两半，而两端的 `.part` 与 sha256 状态都在各自手里）。
 *
 * 线程纪律：切换由会话读线程调用，发送由控制器线程调用 —— 所以 [active] 是 @Volatile。
 */
class SwitchingFileTransport(
    private val session: FileTransport,
) : FileTransport {

    @Volatile private var active: FileTransport = session

    /** 现在是不是走独立文件通道（诊断与界面文案用）。 */
    val onFileChannel: Boolean get() = active !== session

    /** 文件通道连上了：之后的发送都走它。 */
    fun useFileChannel(transport: FileTransport) {
        active = transport
    }

    /**
     * 文件通道断了：退回会话内文件族（功能不消失，只是与画面共用一条链路）。
     *
     * [transport] 非空时只在它仍是当前通道时才回退：重复公告会换掉旧通道，旧通道晚些
     * 断开时不许把已经切到新通道的 [active] 打回会话通道（F-07）。
     */
    fun fallBackToSession(transport: FileTransport? = null) {
        if (transport == null || active === transport) {
            active = session
        }
    }

    override fun sendControl(json: String): Boolean = active.sendControl(json)

    override fun sendBulk(json: String): Boolean = active.sendBulk(json)

    override fun inputPending(): Boolean = active.inputPending()

    override fun linkBytesPerSecond(): Long = active.linkBytesPerSecond()
}
