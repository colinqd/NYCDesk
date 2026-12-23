@file:Suppress("TooManyFunctions") // 拆分自 MainActivity 的扩展函数文件；按内聚切分后仍超过单文件 11 个函数的上限。

package com.nycdesk.app

import android.app.*
import android.content.*
import android.content.pm.*
import android.content.res.*
import android.graphics.*
import android.graphics.drawable.*
import android.media.*
import android.media.projection.*
import android.net.*
import android.os.*
import android.provider.*
import android.text.*
import android.util.Log
import android.view.*
import android.view.animation.*
import android.view.inputmethod.*
import android.widget.*
import android.window.*
import com.nycdesk.app.capture.*
import com.nycdesk.app.clipboard.*
import com.nycdesk.app.connect.*
import com.nycdesk.app.crypto.*
import com.nycdesk.app.files.*
import com.nycdesk.app.input.*
import com.nycdesk.app.media.*
import com.nycdesk.app.net.*
import com.nycdesk.app.net.host.*
import com.nycdesk.app.protocol.*
import com.nycdesk.app.session.*
import com.nycdesk.app.view.*
import java.io.*
import java.net.*
import java.util.*
import java.util.concurrent.*
import java.util.concurrent.atomic.*
import kotlin.math.*

/**
 * 把文件传输挂到这一次会话上：入站消息走读线程回调，出站走 [SessionFileTransport]。
 *
 * 为什么每条会话重建一个控制器：写队列属于 SessionClient（一个连接一个实例），
 * 复用一个控制器会让上一场的进度条接着下一场跑。
 */
internal fun MainActivity.attachFileTransfer(client: SessionClient) {
    fileTransfer?.stop()
    closeFileChannel()
    remoteBrowser = null
    fileManagerPage.onSessionEnded()
    // 传输先挂在会话内文件族上；文件通道的公告稍后才到（认证完成之后），
    // 到了再切过去。控制器不重建 —— 重建会让在途的那一条丢掉。
    val switching = SwitchingFileTransport(SessionFileTransport(client))
    val controller = FileTransferController(
        transport = switching,
        onChanged = { snapshot -> runOnUiThread { filePane.render(snapshot) } },
        // 下载落盘在**应用专属**目录：不需要任何存储权限，卸载 App 一并清掉，
        // 而且路径用户能在文件管理器里找到（界面上会把它原样显示出来）。
        downloads = getExternalFilesDir(Environment.DIRECTORY_DOWNLOADS),
    )
    val browser = RemoteFileBrowser(
        transport = SessionFileTransport(client),
        onChanged = { runOnUiThread { fileManagerPage.refreshRemote() } },
    )
    // 远端写操作（建/删/改名/移动）：同一会话、同一传输通道。应答从 onFileOps 进来，
    // 能力层按「一次只等一条」配对（契约 §4：应答回显 path，按请求顺序返回）。
    fileOps = FmRemoteOperations(SessionFileTransport(client), main)
    client.onFileOps = { message -> fileOps?.onMessage(message) }
    remoteBrowser = browser
    client.onFileMessage = { message -> controller.onFileInbound(message) }
    // 独立文件通道（schema_rev 33）：公告到了就另起一条连接。拨号会等 TCP + TLS，
    // 绝不能放在会话读线程上 —— 那会把入站帧处理推迟到握手结束。
    client.onFileChannel = { announce ->
        Log.i(
            TAG,
            "file_channel_announce available=${announce.available} port=${announce.port} " +
                "reason=${announce.reason}",
        )
        if (!announce.available || announce.port <= 0 || announce.token.isEmpty()) {
            closeFileChannel()
            switching.fallBackToSession()
            runOnUiThread { filePane.renderFileChannel("文件通道不可用：" + announce.reason) }
        } else {
            startFileChannel(client, announce, switching, controller)
        }
    }
    // 浏览应答与"取哪个文件"的失败回包：前者进浏览器，后者落成传输面板里的一行
    // （用户点的是列表里的「下载」，失败就该在列表附近说清楚，而不是静默）。
    client.onFileBrowse = { message ->
        when (message) {
            is com.nycdesk.app.protocol.FileBrowseMsg.Inbound.List -> browser.onMessage(message)
            is com.nycdesk.app.protocol.FileBrowseMsg.Inbound.GetFailed -> {
                val failure = message.failure
                runOnUiThread {
                    controller.onDownloadFailure(failure.path, failure.errorCode, failure.message)
                }
            }
        }
    }
    controller.start()
    fileTransfer = controller
    attachClipboard(client)
    filePane.render(FileTransferSnapshot())
    fileManagerPage.refreshRemote()
}

/**
 * 把剪贴板挂到这一次会话上（schema_rev 34）。
 *
 * 延迟渲染：本端复制只推「有哪些格式」，对端要粘贴时才 `clipboard_get` 拉内容。
 * 所以这里没有"同步开关"—— 通知是自动的，内容传输永远由用户的粘贴动作触发。
 */
internal fun MainActivity.attachClipboard(client: SessionClient) {
    detachClipboard()
    val backend = AndroidClipboardBackend(this)
    val channel = ClipboardChannel(
        backend = backend,
        onSend = { message -> client.sendClipboard(message) },
        onAssembled = { data -> onClipboardAssembled(data) },
    )
    client.onClipboardNotice = { notice ->
        Log.i(TAG, "clipboard_notice seq=${notice.seq} formats=${notice.formats}")
        channel.onNotice(notice)
        runOnUiThread { filePane.renderFileChannel(ClipboardStatusText.remote(notice)) }
    }
    client.onClipboardGet = { request -> channel.onGet(request) }
    client.onClipboardData = { data -> channel.onData(data) }
    clipboard = channel
    // 本端剪贴板变了就推一条通知。200ms 一拍与 native 同值：GetClipboardSequenceNumber
    // 很便宜，但不必每毫秒问一次。
    val poller = Thread({
        while (!Thread.currentThread().isInterrupted) {
            try {
                channel.poll(System.currentTimeMillis())
                Thread.sleep(200)
            } catch (_: InterruptedException) {
                return@Thread
            }
        }
    }, "nycdesk-clipboard-poll")
    poller.isDaemon = true
    clipboardPoller = poller
    poller.start()
}

/**
 * 摘掉剪贴板通道：停轮询线程、摘系统监听器、清掉引用。
 *
 * 为什么必须显式做：`AndroidClipboardBackend` 在系统 `ClipboardManager` 上注册了监听器
 * （持有 Activity），不摘就是每场会话泄漏一个；断线后 poller 不停还会每 200ms 空转并
 * 往已关闭的 client 推通知（F-06）。
 */
internal fun MainActivity.detachClipboard() {
    val poller = clipboardPoller
    clipboardPoller = null
    poller?.interrupt()
    val channel = clipboard
    clipboard = null
    channel?.close()
    if (poller != null && poller !== Thread.currentThread()) {
        try {
            poller.join(CLIPBOARD_POLLER_JOIN_MS)
        } catch (_: InterruptedException) {
            Thread.currentThread().interrupt()
        }
    }
}

/**
 * 远端剪贴板的内容拼好了：**写进本机剪贴板**，再把结果画到状态行上。
 *
 * 为什么必须在这里写：`ClipboardChannel.onData` 只负责拼装，`applyLocal` 是另一个动作
 * （它的注释写着"用户点'粘贴到本机'时"）。2026-12-22 之前这里只画状态行、不写剪贴板 ——
 * 于是就算内容真的到了，用户也粘贴不出来，而界面上看起来一切正常。
 */
internal fun MainActivity.onClipboardAssembled(data: com.nycdesk.app.protocol.ClipboardMsg.Data) {
    Log.i(TAG, "clipboard_data format=${data.format} total=${data.total} err=${data.errorCode}")
    val channel = clipboard
    val applied = data.errorCode.isEmpty() && channel != null && channel.applyLocal(data)
    runOnUiThread {
        filePane.renderFileChannel(
            if (data.errorCode.isEmpty() && !applied) {
                "剪贴板：写不进本机剪贴板"
            } else {
                ClipboardStatusText.arrived(data)
            },
        )
        if (applied) {
            Toast.makeText(
                this,
                "已粘贴远端剪贴板（${data.total} 字节）",
                Toast.LENGTH_SHORT,
            ).show()
        }
    }
}

/**
 * 「粘贴远端剪贴板」：向被控端要它最近公告的那一版内容。
 *
 * 两种"要不到"必须说清是哪一种 —— 通道没建、远端没有可粘贴的东西。
 * 合成一句"粘贴失败"会让用户不知道是自己点错了还是对面没东西。
 */
internal fun MainActivity.pasteRemoteClipboard() {
    val channel = clipboard
    if (channel == null) {
        Toast.makeText(this, "剪贴板通道没有建立", Toast.LENGTH_SHORT).show()
        return
    }
    if (!channel.pasteRemote()) {
        Toast.makeText(this, "远端剪贴板里没有可粘贴的内容", Toast.LENGTH_SHORT).show()
        return
    }
    Log.i(TAG, "clipboard_get sent")
}

/**
 * 另起一条文件通道连接（schema_rev 33）。
 *
 * 拨号会等 TCP + TLS 握手，**绝不能**放在会话读线程上 —— 那会把入站帧处理推迟到
 * 握手结束，表现是"连上文件通道的瞬间画面卡一下"。所以这里起一条一次性线程。
 *
 * 连不上不是错误：退回会话内文件族，功能仍然可用（只是与画面共用一条链路），
 * 而这件事必须在文件面板上写出来 —— 否则"传大文件时画面卡"会重新出现而没人知道为什么。
 */
internal fun MainActivity.startFileChannel(
    client: SessionClient,
    announce: com.nycdesk.app.protocol.FileChannelMsg.Announce,
    switching: SwitchingFileTransport,
    controller: FileTransferController,
) {
    val dial = client.fileChannelDial()
    val pin = pinnedFileChannelPin(dial.pinHex)
    if (pin == null) {
        // 空 pin 的会话（TlsUnpinned，身份只由配对码 SRP 认）没有可钉住的宿主证书；
        // 文件通道协议上只有一次性令牌、没有宿主身份证明，拨过去就是只加密不认证宿主。
        // 不拨这条连接，继续用会话内文件族（那条连接已被 SRP 认证）。
        Log.i(TAG, "file_channel skipped reason=host_not_pinned")
        runOnUiThread {
            filePane.renderFileChannel("空 pin 会话不认证宿主，独立文件通道已禁用（已走会话通道）")
        }
        return
    }
    // 重复公告（宿主重发/重连换 token）：先关掉旧通道并退回会话通道，旧连接晚些断开时
    // 不许把已经切到新通道的 active 打回会话通道（F-07）。
    val generation = beginFileChannel()
    switching.fallBackToSession()
    lateinit var transport: FileChannelTransport
    transport = FileChannelTransport(
        config = FileChannelTransport.Config(
            host = dial.host,
            port = announce.port,
            token = announce.token,
            pinHex = pin,
        ),
        callbacks = FileChannelTransport.Callbacks(
            onInbound = { message ->
                if (fileChannelGeneration.get() == generation) controller.onFileInbound(message)
            },
            onTaskStatus = { status ->
                if (fileChannelGeneration.get() == generation) controller.onTaskStatus(status)
            },
            onClosed = { reason ->
                val current = synchronized(fileChannelLock) {
                    if (fileChannelGeneration.get() != generation) {
                        false
                    } else {
                        if (fileChannelTransport === transport) fileChannelTransport = null
                        true
                    }
                }
                if (current) {
                    switching.fallBackToSession(transport)
                    runOnUiThread {
                        filePane.renderFileChannel("文件通道已断开（$reason），已退回会话通道")
                    }
                }
            },
        ),
    )
    synchronized(fileChannelLock) {
        if (fileChannelGeneration.get() != generation) {
            // 拨号前会话已结束/被更新的公告替换：不要挂上去。
            transport.close()
            return
        }
        fileChannelTransport = transport
    }
    val thread = Thread({
        val ok = transport.connect()
        runOnUiThread { finishFileChannelConnect(transport, switching, generation, ok) }
    }, "nycdesk-file-channel-connect")
    thread.isDaemon = true
    thread.start()
}

/** 拨号结束（主线程）：判代次与切换在同一把锁里，迟到的连接直接关掉。 */
internal fun MainActivity.finishFileChannelConnect(
    transport: FileChannelTransport,
    switching: SwitchingFileTransport,
    generation: Long,
    ok: Boolean,
) {
    // 判代次与切换必须在同一把锁里：否则新公告可以在判完之后插进来，把已经
    // 关掉的旧通道重新设成 active（或把新通道的引用清成 null）。
    val current = synchronized(fileChannelLock) {
        if (fileChannelGeneration.get() != generation || fileChannelTransport !== transport) {
            false
        } else {
            if (ok) {
                switching.useFileChannel(transport)
            } else {
                fileChannelTransport = null
            }
            true
        }
    }
    if (!current) {
        // 迟到的连接：已被更新的公告替换或会话已结束，关掉它，别覆盖新通道。
        transport.close()
        return
    }
    if (ok) {
        filePane.renderFileChannel("文件通道已连接（文件不再占用画面链路）")
    } else {
        filePane.renderFileChannel("文件通道连不上（${transport.failure}），已退回会话通道")
    }
}

/** 换掉当前文件通道：递增代次并 close 旧的（旧回调/旧拨号线程据此失效）。 */
internal fun MainActivity.beginFileChannel(): Long {
    val old: FileChannelTransport?
    val next: Long
    synchronized(fileChannelLock) {
        old = fileChannelTransport
        fileChannelTransport = null
        next = fileChannelGeneration.incrementAndGet()
    }
    old?.close()
    return next
}

/** 会话结束/重建：关掉当前文件通道并让所有在途拨号失效。 */
internal fun MainActivity.closeFileChannel() {
    beginFileChannel()
}
