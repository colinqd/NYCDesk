package com.nycdesk.app.input

/**
 * 「我按下、但还没抬起的远端按键」的本地账本（COL-86）。
 *
 * 为什么需要它：远端被按着的键只有一个后果——系统自动重复，一直出那个字符。用户看到的
 * 是「连续 aaaa…」，而两端日志都干净（每条 down 都发出去了，只是 up 没了）。所以客户端
 * 必须自己对得上账：凡是「发出过 down」的键都记下来，任何中断（失焦、面板收起、切后台、
 * 发送异常）都拿它当依据把远端清空。
 *
 * 纯数据、零 `android.*`：这个不变量只能在 JVM 单测里钉死 —— 真机上看一眼「有没有卡住的
 * 键」要等它真的开始刷字符。
 */
class RemoteKeyLatch {
    private val down = LinkedHashSet<Int>()

    /** 记一条按键。重复的 down 幂等（连发 down 不该让账本长出两条）。 */
    fun note(scanCode: Int, isDown: Boolean) {
        if (isDown) down.add(scanCode) else down.remove(scanCode)
    }

    /** 当前仍认为按着的键（测试与日志用）。 */
    val held: Set<Int> get() = down

    /** 是否有任何键可能还按着 —— 决定释放动作要不要真的发出去。 */
    fun anyHeld(): Boolean = down.isNotEmpty()

    fun clear() {
        down.clear()
    }
}
