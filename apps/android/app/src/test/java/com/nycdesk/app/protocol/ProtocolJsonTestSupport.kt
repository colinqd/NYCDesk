package com.nycdesk.app.protocol

/**
 * 协议线格式单测的公共解析夹具。
 *
 * 为什么抽出来：`ClipboardMsgTest` / `FileBrowseMsgTest` / `FileChannelMsgTest` / `FileMsgTest`
 * 各抄了一份 `keys`，`ClipboardMsgTest` 与 `MsgVideoFeedbackTest` 各抄了一份 `body`。
 * 键集合断言是这些用例的共同语言，抄多份时改一份漏一份会让同一口径的用例悄悄分叉。
 */
internal fun keys(json: String): Set<String> =
    (Json.parse(json) as Map<*, *>).keys.map { it as String }.toSet()

internal fun body(json: String): Map<*, *> {
    val root = Json.parse(json) as? Map<*, *> ?: error("不是对象：$json")
    return root
}
