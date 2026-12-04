package com.nycdesk.app.net

/**
 * 输入框里的「pin」到底是**用户手填的**，还是应用自己填进去的。
 *
 * 这个区分决定一条安全语义：手填的 pin 是用户对这台服务器的**显式指令**（换服务器、轮换中的
 * 新 pin、自建服务器自签证书），必须压过配置层与对端下发的值；而应用自己预填/还原进来的值
 * 没有任何人做过判断，它只是「上次某个地址的旧值」。
 *
 * 为什么这不能靠"输入框里有内容"判断：pin 跟地址走，而地址是可以换的。旧地址留下的 pin
 * 停在框里时，换一台服务器（或换一台手机、或覆盖安装后仍沿用旧数据）就会拿着旧身份去握手，
 * 表现是一条 `TLS_PIN_MISMATCH`——而用户从没为**这台**服务器填过任何东西。
 *
 * 因此两件事必须一起成立（[typed] 是它们的唯一实现）：
 *   1. 空 = 没填；
 *   2. 与「应用自己填进去的那个值」逐字符相同 = 也当没填（见 [prefilled]）。
 */
object PinField {

    /**
     * @param boxText 输入框当前内容（含用户手敲的空白）
     * @param prefilled 应用自己填进这个框的值：配置层/签名 manifest 预填的 pin、上次沿用下来的
     *   自动值；`null` = 这个框里没有任何自动来源
     * @return 用户**真正手填**的 pin；`null` = 没有显式 pin，由配置层/对端下发/TOFU 决定
     */
    fun typed(boxText: String?, prefilled: String?): String? {
        val text = boxText?.trim().orEmpty()
        if (text.isEmpty()) return null
        if (text == prefilled?.trim()) return null
        return text
    }
}
