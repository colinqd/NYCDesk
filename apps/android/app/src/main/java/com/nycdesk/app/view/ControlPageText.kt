package com.nycdesk.app.view

import com.nycdesk.app.session.state.ControlLane
import com.nycdesk.app.session.state.LanePhase

/**
 * 控制页按钮上的**字**（零 `android.*`，JVM 单测钉死）。
 *
 * 用户 2026-12-12：「控制页的功能按钮和布局太难看，进行美化，减少无用的文字」。
 *
 * 「无用的文字」不是删字，是**同权重的字太多**：改前每一枚按钮是「远程桌面 · 关」加一行
 * 常显的灰色说明（「点一下进入远程桌面画面」这类），五枚叠起来像一份说明书。人扫一眼要的是
 * 「哪几条开着」；说明只在**点不动**的时候才有价值。
 *
 * 所以三条口径：
 *   1. 名字只说一次，状态不拼进名字（「摄像头 · 关」→ 名字「摄像头」+ 状态「关」两处各自对齐）；
 *   2. 常显的说明全部收进读屏（`contentDescription`），屏幕上**只有不可用时**才出现原因；
 *   3. 名字取最短的、够认的那个词（「文件互传」→「文件」）—— 按钮宽只有半屏。
 */
object ControlPageText {

    /** 状态词：屏幕上的小字，也是读屏句子里那一段。 */
    fun caption(phase: LanePhase): String = when (phase) {
        LanePhase.ON -> "开"
        LanePhase.OFF -> "关"
        LanePhase.UNAVAILABLE -> "不可用"
    }

    /**
     * 按钮上的名字。
     *
     * 「文件互传」在半屏宽的按钮里会折行，而那一行折下去之后，整张网格的高度就由它决定 ——
     * 一枚按钮的高度不齐，看着就是没做完。抽屉里仍叫「文件互传」（那里是整行，不缺宽度）。
     */
    fun shortLabel(lane: ControlLane): String = when (lane) {
        ControlLane.DESKTOP -> "远程桌面"
        ControlLane.AUDIO -> "声音"
        ControlLane.CAMERA -> "摄像头"
        ControlLane.MUTE -> "静音"
        ControlLane.FILE -> "文件"
    }

    /**
     * 「文件」那一行右侧按钮上的字（用户 2026-12-18）：动词，不是状态词。
     *
     * 四个通道是开关（开/关），文件是一个**要去操作的地方** —— 按钮上写「打开」，
     * 写「开/关」会让人以为那里有一条可以长期打开的通道（实际是进页面前顺手打开）。
     */
    const val FILE_ACTION_LABEL = "打开"

    /** 「文件」那一行的读屏文案：说出去做什么，不要说它现在是什么状态。 */
    fun fileActionDescription(): String = "文件：打开文件管理"

    /**
     * 「文件」那一行右侧的**第二个**按钮：打开文件面板（NYCD-328 阶段四补）。
     *
     * 为什么必须有它：文件面板承载着「文件通道走的是独立连接还是会话通道」和
     * 「远端剪贴板：文本 N 字节」两行状态，而它在底栏没有槽位（`SessionDock.slots()`
     * 七个槽位里没有 `FILE`），会话控制页的「打开」又只进全屏文件管理页 ——
     * 于是那两行字**用户一次也看不到**。入口和状态必须在一起，否则状态等于不存在。
     */
    const val FILE_PANEL_LABEL = "面板"

    /**
     * 第二个按钮的读屏文案：说清它和「打开」不是同一个地方，**也**说清它会进画面。
     *
     * 文件面板是画面页上的浮层（按底栏定位，而底栏只在画面页存在），所以这个按钮
     * 会先把用户带进画面。不说出来的话，用户点「面板」却看到画面亮起来，会以为点错了。
     */
    fun filePanelDescription(): String = "文件：进入画面并打开文件面板（通道状态与剪贴板）"

    /**
     * 屏幕上要不要出现那行原因。
     *
     * 只有「不可用」要：那正是用户点不动、必须知道为什么的一刻。开/关两态的说明是常识别，
     * 占着高度只会让五枚按钮各多一行灰字（改前就是这样）。
     */
    fun hintVisible(phase: LanePhase): Boolean = phase == LanePhase.UNAVAILABLE
}
