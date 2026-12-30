@file:Suppress("TooManyFunctions") // 拆分自 MainActivity 的扩展函数文件；按内聚切分后仍超过单文件 11 个函数的上限。

package com.nycdesk.app

import android.Manifest
import android.app.*
import android.content.*
import android.content.pm.*
import android.graphics.*
import android.media.*
import android.os.*
import android.text.*
import android.util.Log
import android.view.*
import android.view.inputmethod.*
import android.widget.*
import com.nycdesk.app.net.*
import com.nycdesk.app.protocol.*
import com.nycdesk.app.session.*
import com.nycdesk.app.session.state.*
import com.nycdesk.app.view.*
import java.util.*

/** 两个开关的界面投影：小字、强调色、读屏文案三者一起刷。 */
internal fun MainActivity.applyMediaUi() {
    applyCameraWindow()
    // 控制页的「声音 / 摄像头」与底栏是同一份状态（都读 [mediaSwitches]）：一处变，
    // 另一处必须在同一拍变，否则两个页面会各说各话。
    applyControlUi()
}

internal fun MainActivity.clearErrorIfMedia() {
    if (errorText.visibility == View.VISIBLE) errorText.visibility = View.GONE
}

/**
 * 被控端外放的**真实**静音状态（schema_rev 29，COL-255）。
 *
 * 交给 [sessionControl] 记账，不做乐观置位：`muted == null` 表示还没收到过，界面必须显示"未知"；
 * `unsupported` 表示被控端这一版没有实现（Linux 被控端），重试无用。
 */
internal fun MainActivity.onHostAudioState(state: RemoteControlInbound.HostAudioState) {
    // 控制页那一枚静音按钮只认这条回执：不支持/失败当场变灰并写明原因，不许转圈。
    sessionControl.onHostAudioState(state.ok, state.muted, state.errorCode, state.message, controlLink)
    applyControlUi()
    // 隐私屏联动开关那一行的读数以 host_audio_state.muted 为准。
    applyRemoteControlUi()
}

/**
 * 收到 `session.audio_state`（schema_rev 24）。
 *
 * 三件事，顺序有意义：
 *  1. 状态交给 [MediaSwitches]（它只认回执，不认点击）—— 界面因此不会在请求发出的一瞬间
 *     就写「已开」；
 *  2. 真正开起来（Streaming）时按回执里的 ASC 起解码器/播放器；**没有 ASC 就报错**，
 *     不猜一份 —— 猜错只会让对端静默不出声，那是最难查的一种失败；
 *  3. 停止/被拒/出错一律停播：声音不许在状态已经变了之后还在响。
 */
internal fun MainActivity.onAudioState(state: RemoteControlInbound.AudioState) {
    val changed = mediaSwitches.onState(
        MediaKind.AUDIO,
        state.audioId,
        state.state,
        state.errorCode,
        state.message,
    )
    when (state.state) {
        MediaSwitch.STATE_STREAMING -> {
            if (state.asc.isEmpty()) {
                mediaSwitches.audio.onState(
                    MediaSwitch.STATE_ERROR,
                    state.audioId,
                    AudioMsg.ERROR_NO_DEVICE,
                    "被控端没有给出 AudioSpecificConfig（编码器未就绪）",
                )
                stopAudioPlayback("no_asc")
            } else if (!audioAscReady) {
                audioPlayer.start(state.asc, state.sampleRate, state.channels)
                audioAscReady = true
                audioLastPlayed = 0L
                // 这一轮播放的起点：判「有没有声音」要有一个确定的时间轴
                // （见 [AudioPlaybackWatch]），否则「等了多久还没声」无从谈起。
                audioStartedAtMs = SystemClock.elapsedRealtime()
                audioWatch.reset()
                Log.i(
                    TAG,
                    "audio_playback_start sample_rate=" + state.sampleRate +
                        " channels=" + state.channels + " asc=" + state.asc.size + "B",
                )
            }
        }
        MediaSwitch.STATE_STOPPED -> stopAudioPlayback("peer_stopped")
        MediaSwitch.STATE_DENIED -> stopAudioPlayback("denied")
        MediaSwitch.STATE_ERROR -> stopAudioPlayback("peer_error")
        else -> Unit
    }
    if (changed) {
        applyMediaUi()
        val phase = mediaSwitches.audio.phase
        if (phase == MediaPhase.DENIED || phase == MediaPhase.ERROR) {
            showError(mediaSwitches.audio.hint())
        }
    }
    Log.i(
        TAG,
        "audio_state state=" + state.state + " error=" + state.errorCode +
            " device=" + state.audioId + " asc=" + state.asc.size + "B",
    )
}

/**
 * 每秒把「播放线程实际写出去的帧数」喂给开关，底栏小字显示成「声音 N/s」。
 *
 * 为什么用播出去的帧数而不是收到的包数：用户关心的是"有没有声音出来"。收到 48 包/秒但
 * 一帧都没播出去（解码器坏了 / 音频路由到不了）时，按收到的算会给出一个漂亮的读数 ——
 * 而那正是最需要看见的一种失败。
 */
@Suppress("CyclomaticComplexMethod", "ImplicitDefaultLocale") // 音频速率读数要同时判多路状态与采样率，格式化固定 Locale.US 与既有口径一致。
internal fun MainActivity.refreshAudioRate() {
    if (!audioAscReady) {
        mediaSwitches.audio.setRate(0)
        return
    }
    val played = audioPlayer.stats.framesPlayed
    val rate = if (played >= audioLastPlayed) (played - audioLastPlayed).toInt() else 0
    audioLastPlayed = played
    mediaSwitches.audio.setRate(rate)
    val stats = audioPlayer.stats
    // 「开着但没有声音」的三种成因分开判（没收到包 / 收到了但一帧没播 / 播过又停了）。
    // 判据在 [AudioPlaybackWatch]（纯 Kotlin、JVM 单测），这里只负责把结论挂到界面上。
    val problem = audioWatch.evaluate(
        SystemClock.elapsedRealtime(),
        audioStartedAtMs,
        stats.packetsReceived,
        stats.framesPlayed,
        audioPlayer.lastError,
    )
    if (problem != null && problem != mediaSwitches.audio.lastProblem) {
        Log.w(
            TAG,
            "audio_problem packets=" + stats.packetsReceived + " played=" + stats.framesPlayed +
                " error=" + (audioPlayer.lastError ?: "-") + " text=" + problem,
        )
        mediaSwitches.audio.noteProblem(problem)
        if (mediaSwitches.audio.isOn) showError(problem)
    } else if (problem == null && mediaSwitches.audio.lastProblem.isNotEmpty()) {
        mediaSwitches.audio.noteProblem("")
    }
    // 每 5 秒一行中间量：用户说「听不到」时，这三行数字能直接指出断在哪一跳
    // （收到 0 包 = 通道/对端；收到 N 包但 played=0 = 解码/输出；jitter=0 = 播放线程没跑）。
    if (++audioDiagTicks % 5 == 0) {
        Log.i(
            TAG,
            "audio_diag packets=" + stats.packetsReceived + " played=" + stats.framesPlayed +
                " silence=" + stats.silenceFrames + " gaps=" + stats.gapsSkipped +
                " late=" + stats.lateDropped + " overflow=" + stats.overflowDropped +
                " jitter_ms=" + stats.jitterMs + " playing=" + stats.playing +
                " music_vol=" + musicVolumeText() +
                " peak_dbfs=" + String.format("%.1f", stats.peakDbfs) +
                " lat_p50=" + stats.latencyP50Ms + "ms lat_p95=" + stats.latencyP95Ms + "ms" +
                " latency=[" + (stats.latency?.describe() ?: "-") + "]" +
                " rtt_ms=" + audioPlayer.rttMs +
                " error=" + (audioPlayer.lastError ?: "-"),
        )
    }
    // 媒体音量被调到 0（或手滑按了静音）时，其它三个判据都是"正常"的：
    // 包在收、帧在播、抖动水位也满 —— 用户听到的仍是静音。这一条单独说出来，
    // 否则最省事的那个原因会一直是最后一个被想到的。
    val muted = musicVolume() == 0
    if (muted && mediaSwitches.audio.isOn && mediaSwitches.audio.lastProblem.isEmpty()) {
        Log.w(TAG, "audio_volume music_stream=0 hint=按音量键调大")
        mediaSwitches.audio.noteProblem("系统媒体音量是 0（按音量键调大）")
    } else if (!muted && mediaSwitches.audio.lastProblem.startsWith("系统媒体音量")) {
        mediaSwitches.audio.noteProblem("")
    }
    audioPlayer.lastError?.let { error ->
        if (mediaSwitches.audio.phase == MediaPhase.ON && mediaSwitches.audio.lastProblem.isEmpty()) {
            Log.w(TAG, "audio_decoder_failed reason=" + error)
            mediaSwitches.audio.noteProblem("解码器/音频输出失败：" + error)
            stopAudioPlayback("decoder_error")
        }
    }
    applyMediaUi()
}

/**
 * 媒体流当前音量（null = 读不到）。
 *
 * 为什么读的是 `STREAM_MUSIC`：AudioAttributes 用的是 `USAGE_MEDIA`，它按定义由
 * 媒体流承载 —— 也就是说**音量键调的就是它**。读出来是为了在"明明在播却没声音"
 * 时说清原因；不读出来，用户只能看到一句"没声音"。
 */
internal fun MainActivity.musicVolume(): Int? {
    val manager = getSystemService(AudioManager::class.java) ?: return null
    return try {
        manager.getStreamVolume(AudioManager.STREAM_MUSIC)
    } catch (_: Exception) {
        null
    }
}

internal fun MainActivity.musicVolumeText(): String {
    val manager = getSystemService(AudioManager::class.java) ?: return "unknown"
    val pairs = try {
        manager.getStreamVolume(AudioManager.STREAM_MUSIC) to
            manager.getStreamMaxVolume(AudioManager.STREAM_MUSIC)
    } catch (_: Exception) {
        return "unknown"
    }
    return "" + pairs.first + "/" + pairs.second
}

/** 停播（幂等）：状态机已经在别处改好了，这里只负责把声音与账清零。 */
internal fun MainActivity.stopAudioPlayback(reason: String) {
    if (audioAscReady) {
        Log.i(TAG, "audio_playback_stop reason=" + reason)
    }
    audioPlayer.stop()
    audioAscReady = false
    audioLastPlayed = 0L
    audioStartedAtMs = 0L
    audioWatch.reset()
    mediaSwitches.audio.setRate(0)
}

/**
 * 「远程解锁」入口被点（底栏那一格与抽屉里的「远程解锁」行共用这一条）。
 *
 * 不可用**也要能点**：点了就给一句能照着做的原因（去开服务 / 去被控端登录 / 去本机键盘）。
 * 服务状态还没查到（[UnlockGate.SERVICE_UNKNOWN]）时顺手发一次查询 —— 那是用户这一次
 * 点击唯一能推进的事情。
 */
internal fun MainActivity.onUnlockSlotTapped() {
    val gate = remoteUnlock.gate()
    Log.i("NYCDESK", "dock_tap=unlock gate=$gate")
    when (gate) {
        UnlockGate.READY -> onUnlockTapped()
        UnlockGate.SERVICE_UNKNOWN -> {
            requestUnlockServiceState()
            showSessionNotice(remoteUnlock.gateReason())
        }
        else -> showSessionNotice(remoteUnlock.gateReason())
    }
    applyUnlockUi()
}

/**
 * 解锁入口：只有 [RemoteUnlockState.gate] 为 [UnlockGate.READY] 才允许走到这里；口令输入框
 * 一次性使用、不回填。
 *
 * 入口判据只认 gate()：底栏、抽屉与这里共用同一条 fail-closed 规则 —— 服务已停止 / 没人登录 /
 * 服务状态未知 / 未锁屏 / 次数用尽 / 在途时，既不许弹框也不许把记住的密码自动发出去
 * （NYCD-474 F2）。
 *
 * 输入类型用 TYPE_CLASS_TEXT|TYPE_TEXT_VARIATION_PASSWORD：Windows 账户口令可能含字母
 * 与符号，用数字键盘等于把一部分用户挡在门外；同时关掉自动纠错与建议（它们会把口令
 * 写进输入法的候选/学习库 —— 那等于把口令落盘到第三方应用里）。
 */
internal fun MainActivity.onUnlockTapped() {
    // 门禁是唯一判据（gate()）：服务停了 / 没人登录 / 服务状态未知 / 未锁屏 / 次数用尽 /
    // 在途 —— 一律 fail-closed 并给出能照做的原因，不许绕过底栏的 onUnlockSlotTapped()
    // 直接弹口令框或自动发送（NYCD-474 F2：抽屉行曾直接调到这里）。
    if (remoteUnlock.gate() != UnlockGate.READY) {
        showSessionNotice(remoteUnlock.gateReason())
        return
    }
    // 功能 1：记住过密码就直接发送，不再弹输入框（用户点名的「点解锁即自动解锁」）。
    // 记忆不可用（从未保存/密钥失效/开关关着）才走一次性输入。
    val remembered = unlockSecrets.recall()
    if (remembered != null) {
        note("解锁：使用记住的密码")
        sendUnlockAttempt(remembered)
        return
    }
    val input = EditText(this).apply {
        inputType = 0x00000081 // TYPE_CLASS_TEXT | TYPE_TEXT_VARIATION_PASSWORD
        isSingleLine = true
        hint = "Windows 登录口令"
        setImeOptions(android.view.inputmethod.EditorInfo.IME_ACTION_DONE)
        // 关掉纠错/建议：口令不应进入输入法的学习库。
        isSelected = false
        importantForAutofill = View.IMPORTANT_FOR_AUTOFILL_NO_EXCLUDE_DESCENDANTS
    }
    AlertDialog.Builder(this)
        .setTitle("远程解锁被控端")
        .setMessage(
            "将把下面这次输入的口令发送到被控端，由它在本机锁屏界面上输入（全程 TLS + pin，不落盘、不记录）。" +
                "剩余 ${remoteUnlock.attemptsLeft} 次尝试；若始终不成功，请在被控端本机键盘上解锁。",
        )
        .setView(input)
        .setNegativeButton("取消", null)
        .setPositiveButton("解锁") { _, _ ->
            val password = input.text.toString()
            input.setText("")
            if (password.isEmpty()) {
                // 空口令不是「手滑」而是「不知道要输」：这台机器从没成功解锁过，
                // 本地没有记住的密码，用户点了一个空动作。必须说清缺什么。
                // 用会话页提示而不是 showError：解锁入口在控制页上，而 showError 写的是
                // 连接页那一行 —— 对话框一关，提示就跟着看不见了（2026-12-22 现场）。
                showSessionNotice(
                    "还没有记住密码：请先输入一次被控端的登录密码，解锁成功后会自动记住",
                )
                return@setPositiveButton
            }
            sendUnlockAttempt(password)
        }
        .show()
}

@Suppress("TooGenericExceptionCaught") // 解锁请求发送失败只影响这一次尝试，异常统一转成可见提示。
internal fun MainActivity.sendUnlockAttempt(password: String) {
    val s = session
    if (s == null) {
        showError("尚未连接，无法解锁")
        return
    }
    val seq = remoteUnlock.beginAttempt(password) ?: run {
        showSessionNotice(
            remoteUnlock.gateReason().ifEmpty { remoteUnlock.blockedReason() ?: "当前不能解锁" },
        )
        return
    }
    remoteUnlock.noteAttemptSent(seq)
    pendingUnlockPassword.hold(password)
    applyUnlockUi()
    scheduleUnlockTimeout(seq)
    inputExecutor.execute {
        try {
            s.requestUnlock(seq, password)
        } catch (e: Exception) {
            runOnUiThread {
                // 异常消息里可能带请求内容：只取类型名，不回显 message。
                if (remoteUnlock.onSendFailed(seq, e.javaClass.simpleName)) {
                    pendingUnlockPassword.clear()
                    showSessionNotice(remoteUnlock.lastMessage ?: "发送失败")
                    applyUnlockUi()
                }
            }
        }
    }
}

internal fun MainActivity.scheduleUnlockTimeout(seq: Long) {
    // 比被控端自己的预算宽：宿主给助手 30s（含输入与 WTS 判定），这里再留 5s 余量。
    stage.postDelayed({
        if (remoteUnlock.onTimeout(seq)) {
            pendingUnlockPassword.clear()
            showSessionNotice(remoteUnlock.lastMessage ?: "解锁超时")
            applyUnlockUi()
        }
    }, UNLOCK_TIMEOUT_MS)
}

/**
 * 服务开关：先问真值，再让用户选「开启/停止」。
 *
 * 为什么不做一个直接取反的开关：真值可能是「未知」（还没查过 / 服务没装），取反在没有
 * 真值的时候只是猜。先查一次、再让人选，代价是一次额外往返，换来的是界面上永远显示
 * 实际状态。
 */
internal fun MainActivity.onUnlockServiceTapped() {
    val s = session
    if (s == null) {
        showError("尚未连接，无法查询解锁服务")
        return
    }
    if (remoteUnlock.serviceRunning == null) {
        requestUnlockServiceState()
        return
    }
    val running = remoteUnlock.serviceRunning == true
    val detail = if (remoteUnlock.serviceReason.isNotEmpty()) {
        "\n\n被控端：${remoteUnlock.serviceReason}"
    } else {
        ""
    }
    AlertDialog.Builder(this)
        .setTitle("远程解锁服务")
        .setMessage("当前状态：${remoteUnlock.serviceLabel().removePrefix("解锁服务：")}$detail")
        .setPositiveButton(if (running) "停止" else "开启") { _, _ ->
            setUnlockService(enabled = !running)
        }
        .setNeutralButton("刷新状态", { _, _ -> requestUnlockServiceState() })
        .setNegativeButton("取消", null)
        .show()
}

@Suppress("TooGenericExceptionCaught") // 服务状态查询失败只影响这一次查询，异常统一转成可见提示。
internal fun MainActivity.requestUnlockServiceState() {
    val s = session ?: return
    val seq = remoteUnlock.beginServiceQuery()
    applyUnlockUi()
    scheduleServiceTimeout(seq)
    inputExecutor.execute {
        try {
            s.requestUnlockService(seq)
        } catch (e: Exception) {
            runOnUiThread {
                if (remoteUnlock.onServiceSendFailed(e.javaClass.simpleName)) applyUnlockUi()
            }
        }
    }
}

@Suppress("TooGenericExceptionCaught") // 服务启停请求失败只影响这一次操作，异常统一转成可见提示。
internal fun MainActivity.setUnlockService(enabled: Boolean) {
    val s = session ?: return
    val seq = remoteUnlock.beginServiceSet()
    applyUnlockUi()
    scheduleServiceTimeout(seq)
    inputExecutor.execute {
        try {
            s.setUnlockService(seq, enabled)
        } catch (e: Exception) {
            runOnUiThread {
                if (remoteUnlock.onServiceSendFailed(e.javaClass.simpleName)) applyUnlockUi()
            }
        }
    }
}

internal fun MainActivity.scheduleServiceTimeout(seq: Long) {
    // 启停要等 SCM 真的换状态（最长 10s），超时给到 12s；回包与超时都只改这一颗按钮。
    stage.postDelayed({
        if (remoteUnlock.onServiceTimeout(seq)) applyUnlockUi()
    }, SERVICE_TIMEOUT_MS)
}

/**
 * 锁屏按钮：先二次确认，确认之后才发请求。
 *
 * 为什么必须二次确认：这一步点下去就回不去了 —— 被控端锁上之后，登录界面在 Winlogon
 * 安全桌面上，常规捕获与注入都不成立（画面走锁屏共享，输入进不了原桌面）。
 * 解锁有两条路：底栏「远程解锁」代输口令（由被控端的会话内助手在安全桌面上输入），
 * 或被控端本机键盘。误触的代价是「对方机器在你回来之前一直是锁的」，比多一次点击贵得多。
 */
internal fun MainActivity.onLockScreenTapped() {
    if (remoteControl.lockTap() != RemoteControlState.LockTap.NeedsConfirm) return
    val s = session
    if (s == null) {
        showError("尚未连接，无法请求远端锁屏")
        return
    }
    AlertDialog.Builder(this)
        .setTitle("锁屏远端？")
        .setMessage(
            """
            远端会立刻锁屏：画面变黑、输入失效。

            锁屏后仍然可以解开：点底栏「远程解锁」在这里输入被控端的 Windows 口令（由被控端的
            登录安全桌面代为输入，最多 3 次），或在被控端本机键盘上解锁。
            确认对方机器就在手边，再继续。
            """.trimIndent(),
        )
        .setNegativeButton("取消", null)
        .setPositiveButton("锁屏") { _, _ -> sendLockScreenRequest(s) }
        .show()
}

@Suppress("TooGenericExceptionCaught") // 锁屏请求发送失败只影响这一次操作，异常统一转成可见提示。
internal fun MainActivity.sendLockScreenRequest(s: SessionClient) {
    if (session !== s) return
    // 序号由状态机分配：同一时刻只允许一个在途请求，否则两条 ack 会先后改写同一个状态。
    val seq = remoteControl.confirmLock() ?: return
    applyRemoteControlUi()
    scheduleRemoteControlTimeout(seq)
    inputExecutor.execute {
        try {
            s.requestLockScreen(seq)
        } catch (e: Exception) {
            runOnUiThread {
                remoteControl.onSendFailed(seq, e.message ?: e.javaClass.simpleName)
                applyRemoteControlUi()
            }
        }
    }
}

/** 隐私屏开关：开关类操作不需要二次确认，点一下切一次。 */
internal fun MainActivity.onPrivacyScreenTapped() {
    val s = session
    if (s == null) {
        Log.i(
            "NYCDESK",
            "privacy_tap target=" + (if (remoteControl.privacyOn) "off" else "on") +
                " busy=" + (remoteControl.pendingPrivacySeq != null) + " no_session=1",
        )
        showError("尚未连接，无法切换远端隐私屏")
        return
    }
    val request = remoteControl.privacyTap()
    if (request == null) {
        if (remoteControl.pendingPrivacySeq != null) {
            showSessionNotice("上一个隐私屏请求还在等回应…")
        }
        return
    }
    sendPrivacyRequest(s, request)
}

/** 隐私屏请求的唯一发送点：开/关与「禁用本地键鼠」开关都走这里。 */
@Suppress("TooGenericExceptionCaught") // 隐私屏切换失败只影响这一次操作，异常统一转成可见提示。
internal fun MainActivity.sendPrivacyRequest(
    s: SessionClient,
    request: RemoteControlState.PrivacyRequest,
) {
    applyRemoteControlUi()
    scheduleRemoteControlTimeout(request.seq)
    inputExecutor.execute {
        try {
            Log.i(
                "NYCDESK",
                "privacy_send seq=" + request.seq +
                    " enabled=" + (if (request.enabled) 1 else 0) +
                    " block_input=" + (if (request.blockInput) 1 else 0),
            )
            s.setPrivacyScreen(request.seq, request.enabled, request.blockInput)
        } catch (e: Exception) {
            runOnUiThread {
                remoteControl.onSendFailed(request.seq, e.message ?: e.javaClass.simpleName)
                applyRemoteControlUi()
            }
        }
    }
}

/** 「禁用本地键鼠」开关（默认开）：隐私屏关着时只记偏好；开着时立刻重发一次 privacy_screen。 */
internal fun MainActivity.onPrivacyBlockInputToggled(enabled: Boolean) {
    val request = remoteControl.setBlockInput(enabled)
    if (request == null) {
        if (remoteControl.pendingPrivacySeq != null) {
            showSessionNotice("上一个隐私屏请求还在等回应…")
        }
        applyRemoteControlUi()
        return
    }
    val s = session
    if (s == null) {
        remoteControl.onSendFailed(request.seq, "尚未连接")
        applyRemoteControlUi()
        return
    }
    sendPrivacyRequest(s, request)
}

/** 「隐私屏时静音被控端」开关（默认开）：关掉时立刻恢复本端联动静音。 */
internal fun MainActivity.onPrivacyMuteLinkToggled(enabled: Boolean) {
    sessionControl.muteLink.setEnabled(enabled, controlLink)
    applyRemoteControlUi()
    applyControlUi()
}

/**
 * ack 没有按时回来。
 *
 * 3s 是「一个局域网往返都嫌多」的量级：超时的处置与失败不同 —— 失败说明远端收到了
 * 并且拒绝了，超时更可能是**远端版本太旧**（还把这条消息当未知内容）或链路断了。
 * 两种情况的下一步完全不同，所以提示语也必须不同。
 */
internal fun MainActivity.scheduleRemoteControlTimeout(seq: Long) {
    stage.postDelayed({
        if (remoteControl.onTimeout(seq)) applyRemoteControlUi()
    }, RemoteControlState.CONTROL_TIMEOUT_MS)
}

internal fun MainActivity.handleControlAck(ack: SessionControlAck) {
    when (ack) {
        is SessionControlAck.LockScreen -> remoteControl.onLockAck(
            seq = ack.seq,
            ok = ack.ok,
            errorCode = ack.errorCode,
            message = ack.message,
            lockError = ack.lockError,
        )
        is SessionControlAck.PrivacyScreen -> {
            remoteControl.onPrivacyAck(
                seq = ack.seq,
                ok = ack.ok,
                enabled = ack.enabled,
                captureExcluded = ack.captureExcluded,
                inputBlocked = ack.inputBlocked,
                errorCode = ack.errorCode,
                message = ack.message,
            )
            // 联动判据是 ack 之后的真值（privacyOn），不是点击。
            sessionControl.muteLink.onPrivacyScreenState(remoteControl.privacyOn, controlLink)
        }
        is SessionControlAck.Unlock -> onUnlockAck(ack)
    }
    applyRemoteControlUi()
    applyControlUi()
}

/**
 * 解锁结论：成功才写回 Keystore，口令被拒就清掉记忆。
 *
 * 单独一层是为了让 [handleControlAck] 保持「一条 ack 一个分支」的浅结构；
 * 这里的每条规则（不重开对话框、失败清记忆）都只在这一处生效。
 */
internal fun MainActivity.onUnlockAck(ack: SessionControlAck.Unlock) {
    val attemptedPassword = pendingUnlockPassword.reveal()
    if (remoteUnlock.onAck(ack.seq, ack.ok, ack.errorCode, ack.message)) {
        pendingUnlockPassword.clear()
        // 口令的结论只在这里显示一次；**不重开对话框**，用户要再试必须自己再点
        // 一次入口（避免手滑连点把三次机会用完）。
        if (ack.ok) {
            val remembered = attemptedPassword != null && unlockSecrets.remember(attemptedPassword)
            val message = remoteUnlock.lastMessage ?: "已在被控端完成解锁"
            showError(
                if (remembered) message
                else message + "（密码未记住：设备加密不可用或开关已关闭）",
            )
            // 解锁成功之后立刻向服务问一次真值：会话已解锁，开关的 available
            // 会从「无交互会话」翻成可用，界面不该等到下一次会话才更新。
            requestUnlockServiceState()
        } else {
            // 口令被拒 = 这段记忆大概率已经过期（用户改过 Windows 密码）。
            // 继续拿它自动重试只会消耗账户锁定机会，所以立刻清掉。
            if (ack.errorCode == RemoteUnlockState.ERROR_WRONG_PASSWORD) unlockSecrets.clear()
            showSessionNotice(remoteUnlock.lastMessage ?: "解锁失败")
        }
    }
    applyUnlockUi()
}

/**
 * 把状态机的快照刷到控件上（提示条 + 两颗按钮的文案/可用性）。
 *
 * 只在这里改这些控件：状态机是唯一的判断点，界面只读它的结论。散在各处 `.text =` 的写法
 * 迟早出现「按钮写着开、远端其实已经关了」这种只能靠重连才自愈的不一致。
 */
internal fun MainActivity.applyRemoteControlUi() {
    val snapshot = remoteControl.snapshot()
    remoteNotice?.let { notice ->
        val text = snapshot.banner
        if (text == null) {
            notice.visibility = View.GONE
        } else {
            notice.text = text
            // 警告（锁屏中 / 降级 / 失败）用暖色，普通状态用冷色：这一条要能被一眼看见，
            // 又不能和画面上那条蓝色的几何读数混在一起。
            notice.setBackgroundColor(
                if (snapshot.bannerKind == RemoteControlState.BannerKind.Warning) {
                    Color.parseColor("#CC5A3200")
                } else {
                    Color.parseColor("#CC12365E")
                },
            )
            notice.visibility = View.VISIBLE
        }
    }
    setDockRowValue(SessionDock.ROW_LOCK_SCREEN, snapshot.lockLabel)
    // 抽屉里的行是自绘的，没有 disabled 态：不压透明度的话「按不动」和「按了没反应」
    // 在用户眼里是同一件事。
    setDockRowEnabled(
        SessionDock.ROW_LOCK_SCREEN,
        !snapshot.lockRequested && !snapshot.lockBusy,
    )
    setDockRowValue(SessionDock.ROW_PRIVACY, snapshot.privacyLabel)
    setDockRowBusyClickable(SessionDock.ROW_PRIVACY, snapshot.privacyBusy)
    privacyBlockInputSwitch?.isChecked = snapshot.blockInputEnabled
    privacyBlockInputSwitch?.isEnabled = !snapshot.privacyBusy
    setDockRowValue(SessionDock.ROW_PRIVACY_BLOCK_INPUT, remoteControl.inputBlockStatusText())
    setDockRowEnabled(SessionDock.ROW_PRIVACY_BLOCK_INPUT, !snapshot.privacyBusy)
    privacyMuteLinkSwitch?.isChecked = sessionControl.muteLink.enabled
    setDockRowValue(SessionDock.ROW_PRIVACY_MUTE_LINK, sessionControl.muteLink.statusText())
    setDockRowEnabled(SessionDock.ROW_PRIVACY_MUTE_LINK, sessionControl.live)
    applyUnlockUi()
}

/**
 * 解锁相关的界面（底栏那一格 + 抽屉里的两行）。
 *
 * 可用性只由 [RemoteUnlockState.gate] 决定：服务没跑、被控端没有交互会话、不知道锁没锁、
 * 次数用尽、有待回包 —— 每一种都必须**写清原因**（[RemoteUnlockState.gateReason]）。
 * 底栏那一格永远可点：点了就给原因，而不是压灰让用户猜「为什么不能点」。
 */
internal fun MainActivity.applyUnlockUi() {
    val gate = remoteUnlock.gate()
    val remaining = remoteUnlock.maxAttempts - remoteUnlock.attemptsLeft
    setDockRowValue(
        SessionDock.ROW_UNLOCK,
        if (remaining > 0 && remoteUnlock.peerLocked == true) "剩 " + remoteUnlock.attemptsLeft + " 次" else "",
    )
    // 抽屉行与底栏同一判据（gate()==READY）：服务未知/无人登录/已停止时不可点，
    // 不会出现「可点但必被拒」的行（NYCD-474 F2）。
    setDockRowEnabled(SessionDock.ROW_UNLOCK, gate == UnlockGate.READY)
    setDockRowValue(SessionDock.ROW_UNLOCK_SERVICE, remoteUnlock.serviceLabel())
    setDockRowEnabled(SessionDock.ROW_UNLOCK_SERVICE, !remoteUnlock.serviceBusy)

    dockSlotLabels[SessionDock.UNLOCK]?.text = remoteUnlock.gateLabel()
    dockSlots[SessionDock.UNLOCK]?.contentDescription = "远程解锁：" + remoteUnlock.gateLabel() +
        " —— " + remoteUnlock.gateReason().ifEmpty { "点一下输入被控端的 Windows 口令" }
    setSlotActive(SessionDock.UNLOCK, gate == UnlockGate.READY)
}

/**
 * 锁屏画面共享的状态（schema_rev 32）：失败必须变成一句能照做的话。
 *
 * 为什么从 onEchoReceived 里抽出来：那个 when 已经贴着 detekt 的 80 行 / 复杂度 20 上限，
 * 再加一支（camera_list）就超了。抽出来的是纯转发，语义没变。
 */
internal fun MainActivity.onLockShareState(inbound: RemoteControlInbound.LockShareState) {
    if (remoteControl.onLockShareState(inbound.seq, inbound.state, inbound.reason, inbound.message)) {
        applyRemoteControlUi()
    }
}

internal fun MainActivity.onEchoReceived(text: String) {
    val s = session ?: return
    // 这条读循环收的是「除媒体之外的一切 JSON」：输入回显、统计、以及 schema_rev 12 的
    // 控制应答与 session.error。控制相关的先交给状态机，别混进回显读数里 ——
    // 用户看到的「回包：{...}」对排查没有价值，而它们对状态是有意义的事实。
    when (val inbound = RemoteControlInbound.parse(text)) {
        is RemoteControlInbound.Ack -> {
            handleControlAck(inbound.ack)
            return
        }
        is RemoteControlInbound.PeerError -> {
            remoteControl.onPeerError(inbound.error.code, inbound.error.message)
            applyRemoteControlUi()
            return
        }
        is RemoteControlInbound.UnlockServiceStateInbound -> {
            if (remoteUnlock.onServiceState(
                    inbound.seq,
                    inbound.running,
                    inbound.available,
                    inbound.reason,
                )
            ) {
                applyUnlockUi()
            }
            return
        }
        // 锁屏画面共享的状态（schema_rev 32）：失败必须变成一句能照做的话。
        // 它落在缺省分支之外是硬要求：union 上加一支却没在这里接，界面就永远不会变。
        is RemoteControlInbound.LockShareState -> {
            onLockShareState(inbound)
            return
        }
        is RemoteControlInbound.LockState -> {
            // 宿主说真话：这是「已锁屏」唯一能复原的地方（出帧不算，见 RemoteControlState）。
            if (remoteControl.onPeerLockState(inbound.locked, inbound.seq)) {
                applyRemoteControlUi()
            }
            if (remoteUnlock.onPeerLockState(inbound.locked, inbound.seq)) {
                applyUnlockUi()
            }
            return
        }
        // 被控端**自己的**摄像头授权（schema_rev 21 的 camera_list）：只用来给拒绝文案归因。
        // 没有它，Denied 只能被说成「被控端未允许」，而系统/机器策略挡住的那一次
        // （2026-12-21 现场）会让用户去开一个本来就开着的开关。
        is RemoteControlInbound.CameraList -> {
            mediaSwitches.onCameraList(inbound.allowed)
            return
        }
        // 摄像头这一路的状态（schema_rev 21）：拒绝与错误都走这条，绝不静默。
        is RemoteControlInbound.CameraState -> {
            if (mediaSwitches.onState(
                    MediaKind.CAMERA,
                    inbound.cameraId,
                    inbound.state,
                    inbound.errorCode,
                    inbound.message,
                )
            ) {
                applyMediaUi()
                // 被拒/失败要让用户看到那一句（不是只把小字变回去）。
                if (mediaSwitches.camera.phase == MediaPhase.DENIED ||
                    mediaSwitches.camera.phase == MediaPhase.ERROR
                ) {
                    showError(mediaSwitches.camera.hint())
                }
            }
            return
        }
        // 麦克风这一路的状态（schema_rev 24）：与摄像头同一条链，只在解码/播放这一侧多一步。
        is RemoteControlInbound.AudioState -> {
            onAudioState(inbound)
            return
        }
        // 被控端外放静音的真值（schema_rev 29，COL-255）。合成的状态类上界里必须有这一支：
        // 漏掉它会让带 muted 的帧落进 `null ->`（"无关帧"），按钮就永远停在"未知"。
        is RemoteControlInbound.HostAudioState -> {
            onHostAudioState(inbound)
            return
        }
        null -> Unit
    }
    coordReadout.text =
        "坐标：—  ·  已连接  ·  已发送 ${s.sentCount} / 回显 ${s.echoCount}\n回包：${text.take(90)}"
}

internal fun MainActivity.leaveSession() {
    // 用户主动离开：状态机据此撤掉保活通知。断线（socket 死了）走的是另一条路
    // （sessionDropped），那边不停界面，只把原因讲清楚。
    userClosedSession = true
    applyEffects(lifecycle.userDisconnect())
    connectStatus.visibility = View.GONE

    // 清空键盘面板的草稿：草稿从来没走到远端，所以「清空」不发任何东西（COL-265）。
    keyboardPanel?.clearDraft()
    keyboardPanel?.field?.clearFocus()
    hideIme()

    // 摄像头 / 麦克风是**被控端的设备**：断开前先发 stop，别在别人机器上留一支亮着的摄像头。
    mediaSwitches.stopAll(session)
    stopAudioPlayback("leave_session")
    // 控制页的五条通道一起回到不可用：上一场「开着」的状态带进下一场就是骗人。
    sessionControl.onSessionEnded(controlLink)
    pictureSession.onUserDisconnected()
    applyMediaUi()
    closeSessionResources()
    // 断开：先清状态再发 up（socket 已经关掉了，up 发不出去也必须把状态清掉）。
    releaseMouseButtons("disconnect")
    resetModifierLatch()
    videoPath.release()
    firstFrameRendered = false
    droppedOverlay.visibility = View.GONE
    // 信息面板随会话一起收：里面全是这条会话的读数，留着就是过期的真话。
    stopInfoTicker()
    infoRate.reset()
    peerDeviceId = null
    applyOverlay(SessionOverlay.NONE, "leave_session")
    // 断开会话就清掉几何：下一个被控端的分辨率与本次无关，留着旧比例会先摆错一帧。
    remoteVideoSize = null
    // ack 的那句话描述的是上一段会话的那一帧，留着它读数会拿旧桌面尺寸跟新帧对照。
    lastAckDesktop = null
    // 屏表同理：下一个被控端可能有完全不同的屏，留着旧的会让芯片指向不存在的屏。
    applyDisplays(emptyList())
    // 裁剪窗口 / 桌面尺寸 / 暂存 ack 都是**上一段会话**的事实，必须连倍数一起丢：
    // 重连（同进程不重启）时留着 source，新会话的落点会先按旧窗口换算，错位不会自愈。
    // 帧尺寸也在这一跳里清掉（见 RemoteViewport.resetForNewSession）。
    viewport.resetForNewSession()
    viewportReportGate.reset()
    planner.reset()
    refreshGeometry()
    videoPlaceholder.visibility = View.VISIBLE
    updateVideoPlaceholder()
    videoStats.visibility = View.GONE
    videoStats.text = ""
    sessionPane.visibility = View.GONE
    exitSessionUi()
    coordReadout.text = "坐标：—  ·  状态：未捕获"
    renderState()
    Toast.makeText(this, "已断开", Toast.LENGTH_SHORT).show()
}

internal fun MainActivity.acquireSessionWakeLock() {
    if (sessionWakeLock != null) return
    val pm = getSystemService(Context.POWER_SERVICE) as? android.os.PowerManager ?: return
    sessionWakeLock = pm.newWakeLock(
        android.os.PowerManager.PARTIAL_WAKE_LOCK,
        "NYCDesk:session",
    ).apply {
        setReferenceCounted(false)
        acquire()
    }
    android.util.Log.i("NYCDESK", "session_wakelock held=1")
}

internal fun MainActivity.releaseSessionWakeLock() {
    sessionWakeLock?.let { lock ->
        runCatching { if (lock.isHeld) lock.release() }
        android.util.Log.i("NYCDESK", "session_wakelock held=0")
    }
    sessionWakeLock = null
}

/**
 * 收掉会话的网络资源：回环线程、socket、信令连接。
 *
 * 先置 `connected = false` 再关 socket：读循环的死亡回调会看这个标志，晚一步就会在
 * 主动断开的路径上再触发一次「断线」处理，界面先弹一个假断线再退出。
 */
internal fun MainActivity.closeSessionResources() {
    releaseSessionWakeLock()
    // 会话结束：宿主那边已经自动撤掉隐私遮罩，界面必须跟着回到「关」——
    // 继续显示「隐私屏·开」就是在描述一个不存在的状态，而下一个被控端也不该继承它。
    // 放在这里而不是 leaveSession：断线（sessionDropped）与主动断开都必须走这一条。
    //
    // 条件是「无条件」：这段原来只在「界面上有东西」时才清，于是 lastPeerLockSeq /
    // lastLockSeq 留到了下一场 —— 下一个宿主实例的 seq=1 会被当作迟到的旧帧丢掉，
    // 表现是「画面明明锁着、按钮写可控制」（NYCD-322 实测）。状态机的清理不许看界面。
    remoteControl.onSessionEnded()
    remoteUnlock.onSessionEnded()
    // 在途解锁口令与会话同寿：断线/主动断开时可能永远等不到 ack（pendingSeq 已被
    // onSessionEnded 清掉，迟到的 ack 与 35s 超时都会被状态机拒绝），必须在这里无条件清零，
    // 不能只依赖 onAck/超时路径（NYCD-474 F3）。
    pendingUnlockPassword.clear()
    sessionControl.onSessionEnded(controlLink)
    applyRemoteControlUi()
    applyUnlockUi()
    connected = false
    // 光标通道与画面同寿：断开即清空（形状缓存、seq 水位、烘焙真值），重连后重新协商。
    cursorChannel.reset()
    if (isCursorOverlayInitialized()) cursorOverlay.show(null)
    lastPresentedPtsUs = -1L
    cursorTransformVersion = 0L
    // 会话没了，占位读数也就没有刷新对象：节拍必须停，否则每秒空转一次。
    videoDiagHandler.removeCallbacks(videoDiagTick)
    decoderErrorText = null
    // 直连落点跟着会话一起收：IME 收起、差分基准清零（开关本身记住，下一场还在）。
    if (keyboardDirect) {
        hideIme()
        clearDirectField()
    }
    // 文件传输与会话同寿：断开时取消进行中的那份（对端据此删掉 .part），再停推进线程。
    fileTransfer?.stop()
    fileTransfer = null
    closeFileChannel()
    detachClipboard()
    echoThread?.interrupt()
    session?.close()
    signaling?.close()
    echoThread = null
    session = null
    signaling = null
}

/**
 * 会话断线：资源收掉，界面留在会话页并把原因摆出来。
 *
 * 为什么不像主动断开那样退回连接页：用户可能只是切出去看了一眼消息，回来发现会话没了。
 * 直接把人踢回连接页，他会以为自己点了什么；留一帧定格画面 + 一句原因 + 一个出口，
 * 才知道发生了什么、下一步该做什么。
 */
internal fun MainActivity.sessionDropped(reason: String) {
    val inPictureUi = isSessionPaneInitialized() && sessionPane.visibility == View.VISIBLE
    pictureSession.onSessionDropped(inPictureUi)
    Log.i(
        TAG,
        "picture_reset reason=session_dropped in_picture=${if (inPictureUi) 1 else 0}" +
            " resume=${if (pictureSession.resumeOnReconnect) 1 else 0}",
    )
    closeSessionResources()
    // 断线：远端可能还按着我们锁住的键，本地状态必须回到「什么都没按」。
    releaseMouseButtons("dropped")
    videoPath.release()
    firstFrameRendered = false
    val notice = SessionDropNotice.forSessionDrop(reason)
    droppedTitle.text = notice.title
    droppedReason.text = reason
    droppedGuidance.text = notice.guidance
    droppedOverlay.visibility = View.VISIBLE
    // 会话在控制页（没进画面）上死掉时，断线浮层在画面那一层里，用户看不到：
    // 控制页自己说出原因，并让五条通道一起变灰 —— 否则按钮还写着「关」，点了只会收到
    // 「尚未连接」这种对一个刚断的会话没有意义的回答。
    sessionControl.onSessionEnded(controlLink)
    if (isControlPaneInitialized()) {
        controlNotice.text = notice.title + "：" + reason + "\n" + notice.guidance
        controlNotice.visibility = View.VISIBLE
        applyControlUi()
    }
}

/**
 * 执行状态机给出的动作。
 *
 * 状态机只管「该做什么」，这里负责真正碰 Service 与界面 —— 这样 Android 依赖不会漏进
 * 那个能被 JVM 单测覆盖的类里。
 */
internal fun MainActivity.applyEffects(effects: List<SessionLifecycle.Effect>) {
    for (effect in effects) {
        when (effect) {
            SessionLifecycle.Effect.StartKeepAlive -> {
                // 握手全程在 FGS 下进行是「切后台不掉线」的前提；这一行与服务的
                // fgs.foreground 一起证明它真的起来了（被系统拒绝时服务自己会记一行）。
                val ok = SessionForegroundService.start(this, sessionEndpoint)
                Log.i(TAG, "fgs.start endpoint=$sessionEndpoint requested=$ok")
            }
            SessionLifecycle.Effect.StopKeepAlive -> SessionForegroundService.stop(this)
            SessionLifecycle.Effect.ResumeVideo -> resumeVideo()
            is SessionLifecycle.Effect.SessionDropped -> sessionDropped(effect.reason)
        }
    }
}

/**
 * 回到前台且会话仍在：把画面几何重算一次。
 *
 * 解码器本身由 SurfaceHolder 回调重建（DecoderSlot 那条链路，见 launchDecoder），
 * 这里只负责「窗口尺寸可能变了」这件事 —— 不重算，画面会按旧比例摆一帧。
 */
internal fun MainActivity.resumeVideo() {
    refreshGeometry()
}

/**
 * 发一条**控制帧**并接住失败。
 *
 * 控制帧丢了就是「用户以为做了、其实没做」（切屏没切过去、隐私屏没盖上），所以
 * [SessionClient] 对它们保留抛 `IOException`；而 UI 线程没有统一的异常出口，
 * 接不住就是一次闪退。这里接住之后按**断线**收场：写通道坏了，会话本来也活不下去，
 * 让用户看到「会话已断开 + 原因」，比让他在一个写不出去的会话里继续点要诚实。
 *
 * 输入帧不走这里：它们在链路已死时由 [SessionClient] 静默丢弃（见 `enqueue` 的说明）——
 * 一次鼠标移动落到死连接上没有语义，不值得为它结束界面。
 *
 * @return true = 已入队；false = 没发出去（已按断线处理）
 */
@Suppress("TooGenericExceptionCaught", "SwallowedException") // 控制帧发送失败要翻成 SendFailure 原因给界面，异常里没有更多信息。
internal fun MainActivity.sendControl(action: String, send: () -> Unit): Boolean {
    val failure = ControlSend.attempt(action, send) ?: return true
    Log.w(TAG, "send_failed action=$action reason=$failure")
    sessionDropped(failure)
    return false
}

/**
 * 请求宿主立刻发一个关键帧；不在会话中或输入线程已关闭时什么也不做。
 *
 * reason 用 `Recovery`（[SessionClient.requestKeyframe] 的默认值）：这一条只在
 * 「换过 Surface、新解码器没有参考帧」时发，宿主据此**不走**按帧数的退避（COL-264）。
 */
@Suppress("TooGenericExceptionCaught", "SwallowedException") // 关键帧请求是尽力而为：失败只记日志，不阻断解码/重连路径。
internal fun MainActivity.requestKeyframe() {
    val client = session ?: return
    try {
        inputExecutor.execute {
            try {
                client.requestKeyframe()
            } catch (e: Exception) {
                Log.w(TAG, "keyframe request failed: ${e.javaClass.simpleName} ${e.message}")
            }
        }
    } catch (e: java.util.concurrent.RejectedExecutionException) {
        Log.w(TAG, "keyframe request skipped: input executor shut down")
    }
}

/**
 * 申请通知权限（API 33+）。
 *
 * 前台服务在 13 上需要 POST_NOTIFICATIONS 才能把通知摆到通知栏；用户拒绝时服务仍能起来
 * （保活效果差一档，但会话照常），所以这里**不拦截连接流程**，也不根据结果做任何分支。
 */
internal fun MainActivity.requestNotificationPermission() {
    if (Build.VERSION.SDK_INT < Build.VERSION_CODES.TIRAMISU) return
    if (checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) ==
        PackageManager.PERMISSION_GRANTED
    ) {
        return
    }
    requestPermissions(arrayOf(Manifest.permission.POST_NOTIFICATIONS), REQUEST_NOTIFICATIONS)
}

internal fun MainActivity.showError(message: String) {
    errorText.text = message
    errorText.visibility = View.VISIBLE
    note("失败：" + message)
}

/**
 * 会话页（控制页）上的提示：一个独立的小对话框。
 *
 * 为什么不能用 [showError]：它写的是**连接页**的 `errorText`，而解锁入口在控制页上 ——
 * 消息落在一个用户看不见的页面上。2026-12-22 现场就是这样：空口令点「解锁」，输入框
 * 对话框关掉了，屏幕上一个字都没有，看起来像「点了没反应」。
 *
 * 为什么不用 Toast：targetSdk 34 起系统把 Toast 截到两行，而这里的提示是一整句
 * 「缺什么、下一步做什么」，截断之后等于没说。也不挂在任何页面上，所以输入框对话框
 * 关掉之后它仍然在屏幕上。
 */
internal fun MainActivity.showSessionNotice(message: String) {
    note("提示：" + message)
    AlertDialog.Builder(this)
        .setMessage(message)
        .setPositiveButton("知道了", null)
        .show()
}

// ---------------- 会话控制页（COL-267） ----------------

/**
 * 控制页：连接成功后的落地页。会话状态 + 五条通道 + 断开，**不进入画面**。
 *
 * 为什么风格与连接页同一套（卡片流）：用户在同一个 App 里从主控端页发起连接，落回来的是
 * 同一张皮的另一个页面才不突兀；而画面是全屏沉浸式的另一层（[enterSessionUi]），两者
 * 互相切换，不叠在一起。
 */
/**
 * 「会话」卡：对端、链路、RTT 三行以内，加一行（只在出错时出现的）提示。
 *
 * 拆出来不是为了让 buildControlPage 过 detekt 的行数阈值，而是这一块自己有完整的语义：
 * 它画的是「我连到哪了」，与下面那张「五条通道各自开关」的通道卡没有关系。
 */
internal fun MainActivity.buildControlStatusCard(): View {
    val statusCard = ui.card("会话", null)
    controlMetaText = TextView(this).apply {
        text = ""
        textSize = 12f
        setTextColor(ui.color(R.color.nyc_text_muted))
        // 这串是把十几项链路读数用「 · 」连起来的诊断条（对端 / 信令 / pin / 打洞 / RTT /
        // STUN / SRP / 身份…），原样铺开在控制页上就是一小段乱码墙。这里只留三行：
        // 「连到哪、走的哪条路、快不快」。完整读数在信息面板（更多 → 详情）里一字不少。
        maxLines = 3
        ellipsize = android.text.TextUtils.TruncateAt.END
    }
    statusCard.body.addView(controlMetaText, ui.matchWrap())
    controlNotice = TextView(this).apply {
        text = ""
        textSize = 12f
        setTextColor(ui.color(R.color.nyc_danger))
        visibility = View.GONE
        setPadding(0, dp(6), 0, 0)
    }
    statusCard.body.addView(controlNotice, ui.matchWrap())
    return statusCard.root
}

/**
 * 「文件」卡：远端目录（路径 / 上一级 / 列表 / 出错说明）+ 上传按钮 + 两个方向的传输行。
 *
 * 为什么单独一个函数：buildControlPage 已经接近 detekt 的行数阈值，而这一块自己的语义
 * 完整（它在回答"对面有什么、我要哪一个"）。拆开之后两处各改各的，不会互相踩行数。
 */

internal fun MainActivity.buildControlPage(): View {
    val scroll = ScrollView(this).apply {
        setBackgroundColor(ui.color(R.color.nyc_bg))
        isFillViewport = true
    }
    val col = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        setPadding(dp(12), dp(10), dp(12), dp(16))
    }
    scroll.addView(
        col,
        FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT,
            ViewGroup.LayoutParams.WRAP_CONTENT,
        ),
    )

    val head = TextView(this).apply {
        text = "会话控制"
        textSize = 20f
        setTextColor(ui.color(R.color.nyc_text))
        setPadding(0, 0, 0, dp(10))
        contentDescription = "会话控制页：五条通道各自开关，点远程桌面才进入画面"
    }
    col.addView(head)

    col.addView(buildControlStatusCard(), ui.cardParams())

    // 五条通道：两列网格，顺序固定（远程桌面 / 声音 / 摄像头 / 静音 / 文件）。
    //
    // 为什么从「五行整行」改成网格（用户 2026-12-12：按钮和布局太难看）：五条通道各占
    // 一整行时，每条都要塞名字 + 状态 + 一行说明，屏上绝大多数像素落在「说明」上；
    // 换成两列方块之后，一眼扫的是「哪几块亮着」。
    //
    // 摄像头：入口是这张卡里的「摄像头」一行，画面是浮窗（可拖/可缩放，见
    // [buildCameraWindow]）—— 2026-12-14 用户先要「文件按钮下面那块」，随后要它浮起来可动，
    // 固定嵌在卡里显示不全（原话：「不是浮动的可移动，也不能进行缩放，所以显示不全」）。
    val lanesCard = ui.card("通道", null)
    lanesCard.body.addView(buildControlLanes())
    col.addView(lanesCard.root, ui.cardParams())

    // 用户 2026-12-16：控制页这张「文件」卡整张删掉（「正在读取远端目录」「还没有传输」都是无用内容）。

    val disconnect = barButton("断开") { confirmDisconnect() }.apply {
        contentDescription = "断开当前会话"
        setTextColor(ui.color(R.color.nyc_danger))
    }
    col.addView(disconnect, LinearLayout.LayoutParams(
        ViewGroup.LayoutParams.MATCH_PARENT, dp(UiPalette.TOUCH_DP),
    ))
    return scroll
}

/** 一枚通道按钮：标题行（名字 + 状态词）+ 副标题（灰态的原因 / 开关的说明）。 */
/**
 * 五条通道排成五行**系统开关**（用户 2026-12-12：通道按钮还是太丑、太大，「用正常的工具栏开关就可以」）。
 *
 * 为什么放弃自绘的大方块：那套形状最初是为了「连上之后不进画面也能开关」，于是每条通道都被
 * 画成一枚能点的卡片 —— 五枚叠起来占掉大半屏，而它们表达的信息只有「开 / 关」两个字。系统开关
 * 本身就把这两件事做对了：状态一眼可辨，点击热区、读屏与放大镜都是平台给的。
 */
internal fun MainActivity.buildControlLanes(): View {
    val lanes = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
    ControlLane.values().forEachIndexed { index, lane ->
        if (index > 0) {
            // 分割线只画在行之间，不画在最后一行下面：卡片自带内边距，多一条线是多余的。
            lanes.addView(
                View(this).apply { setBackgroundColor(ui.color(R.color.nyc_border)) },
                LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(1)),
            )
        }
        lanes.addView(buildControlLaneRow(lane), ui.matchWrap())
    }
    return lanes
}

/**
 * 一条通道 = 一行：名字（+ 只在不可用时出现的原因）+ 右侧开关。
 *
 * 整行可点，不只是开关：开关的可点面只有 36dp 宽，而用户的手指落在这一行任何地方都该算
 * 「我要开关这条」。开关自身设成 `isClickable=false`，让点击一路冒泡到整行 —— 若两处各接
 * 一个监听，一次点击会被处理两遍（开→关→开），在弱网下就是「点了没反应」。
 */
internal fun MainActivity.buildControlLaneRow(lane: ControlLane): View {
    val row = LinearLayout(this).apply {
        orientation = LinearLayout.HORIZONTAL
        gravity = Gravity.CENTER_VERTICAL
        minimumHeight = dp(LANE_ROW_DP)
        isClickable = true
        isFocusable = true
        setPadding(0, dp(4), 0, dp(4))
    }
    val texts = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
    }
    val label = TextView(this).apply {
        text = ControlPageText.shortLabel(lane)
        textSize = 15f
        setTextColor(ui.color(R.color.nyc_text))
    }
    val hint = TextView(this).apply {
        textSize = 11f
        setTextColor(ui.color(R.color.nyc_text_muted))
        setPadding(0, dp(2), 0, 0)
        visibility = View.GONE
    }
    texts.addView(label, ui.matchWrap())
    texts.addView(hint, ui.matchWrap())
    row.addView(texts)
    // 「文件」不是一条开/关的通道，而是一个**要去操作的地方**（用户 2026-12-15 定，2026-12-18 再确认）：
    // 右侧放按钮（动词「打开」），不是开关（状态词「开/关」）。其余四条仍然是系统开关。
    // 两者都挂在整行的点击上：按钮自己不接监听，避免一次点击被处理两遍。
    if (lane == ControlLane.FILE) {
        row.addView(
            ui.action(ControlPageText.FILE_ACTION_LABEL) {
                onControlLaneTapped(ControlLane.FILE)
            }.apply {
                contentDescription = ControlPageText.fileActionDescription()
            },
        )
        // 第二个动作：文件面板。它和「打开」不是同一个地方 —— 前者是全屏文件管理页
        // （浏览/下载），后者是浮层（通道状态 + 剪贴板 + 在途传输）。两个都留着，
        // 因为面板上那两行状态没有别处可看（见 ControlPageText.FILE_PANEL_LABEL）。
        row.addView(
            ui.action(ControlPageText.FILE_PANEL_LABEL) {
                if (session == null) {
                    showError("还没有连接，无法打开文件面板")
                } else {
                    // 文件面板是**画面页**上的浮层：它按底栏定位，而底栏只在画面页存在。
                    // 从控制页点它必须先进画面 —— 否则面板会开在控制页底下，用户什么都
                    // 看不到（2026-12-23 真机实测：overlay open=file 打了，屏幕上没东西）。
                    enterPictureUi()
                    filePane.openSheet()
                }
            }.apply {
                contentDescription = ControlPageText.filePanelDescription()
            },
        )
    } else {
        val toggle = android.widget.Switch(this).apply {
            isClickable = false
            isFocusable = false
        }
        row.addView(toggle)
        controlSwitches[lane] = toggle
    }
    row.setOnClickListener { onControlLaneTapped(lane) }
    controlTiles[lane] = row
    controlTileLabels[lane] = label
    controlTileHints[lane] = hint
    return row
}

/**
 * 点一条通道：转发给 [sessionControl]，界面只负责刷新。
 *
 * 不在这里写任何「点声音顺手也进画面」之类的组合动作 —— 五条通道互相独立正是这一批的
 * 唯一产品事实（见 `SessionControlTest`）；组合逻辑一旦进了点击回调，就再也测不红了。
 */
@Suppress("NestedBlockDepth") // when(5 通道) × 回调嵌套是产品结构本身，不是可再抽的层级。
internal fun MainActivity.onControlLaneTapped(lane: ControlLane) {
    val reason = when (lane) {
        ControlLane.DESKTOP -> sessionControl.toggleDesktop(controlLink)
        ControlLane.AUDIO -> sessionControl.toggleAudio(controlLink)
        ControlLane.CAMERA -> sessionControl.toggleCamera(controlLink)
        ControlLane.MUTE -> sessionControl.toggleMute(controlLink)
        // 用户 2026-12-15：「控制界面的文件开关改为按钮，点击按钮打开文件管理页面」。
        // 文件不是「开/关一条通道」，而是一个要去操作的地方：点它直接进文件管理页，
        // 通道开关由页面自己按需打开（页面里两侧面板即本地/被控端）。
        ControlLane.FILE -> run {
            if (session == null) {
                showError("还没有连接，无法打开文件管理")
                null
            } else {
                // 文件通道本身是「默认拒绝」的服务端能力：进页面前先把它打开，
                // 失败也只提示、不挡住页面（本地侧照样能浏览）。
                val filesReason = sessionControl.toggleFiles(controlLink)
                if (filesReason != null) {
                    Toast.makeText(this, filesReason, Toast.LENGTH_LONG).show()
                }
                openFileManager()
                null
            }
        }
    }
    Log.i(
        TAG,
        "control_tap=" + lane.name.lowercase() +
            " phase=" + sessionControl.lane(lane).phase +
            " desktop=" + sessionControl.desktopOn +
            " reason=" + (reason ?: "-"),
    )
    applyControlUi()
    if (reason != null) Toast.makeText(this, reason, Toast.LENGTH_LONG).show()
}

/**
 * 五条通道的界面投影：标题里的状态词、副标题的原因、底色、读屏文案一起刷。
 *
 * 灰态**必须**带原因（对端不支持 / 被拒 / 未连接）：只把字变灰，用户会一直点一个
 * 永远不会变的东西 —— 这正是用户之前报过的「点了没反应」。
 */
internal fun MainActivity.applyControlUi() {
    if (!isControlPaneInitialized()) return
    for (lane in ControlLane.values()) {
        val view = sessionControl.lane(lane)
        val word = when (view.phase) {
            LanePhase.ON -> "开"
            LanePhase.OFF -> "关"
            LanePhase.UNAVAILABLE -> "不可用"
        }
        controlTileLabels[lane]?.text = ControlPageText.shortLabel(lane)
        // 开关只反映状态：点它不会直接发消息（点击由整行处理），所以它不会与回执打架。
        // 「文件」那一行右侧是按钮，没有开关可刷（见 buildControlLaneRow）。
        controlSwitches[lane]?.isChecked = view.phase == LanePhase.ON
        controlSwitches[lane]?.isEnabled = view.phase != LanePhase.UNAVAILABLE
        // 原因只在「不可用」时出现：开关两态的说明是常识别，常显只会把网格撑成说明书。
        controlTileHints[lane]?.apply {
            text = view.hint
            visibility =
                if (ControlPageText.hintVisible(view.phase)) View.VISIBLE else View.GONE
        }
        controlTiles[lane]?.apply {
            alpha = if (view.phase == LanePhase.UNAVAILABLE) 0.6f else 1f
            contentDescription = if (lane == ControlLane.FILE) {
                ControlPageText.fileActionDescription()
            } else {
                lane.label + "：" + word + " —— " + view.hint
            }
        }
        controlTileLabels[lane]?.setTextColor(
            if (view.phase == LanePhase.UNAVAILABLE) {
                ui.color(R.color.nyc_text_muted)
            } else {
                ui.color(R.color.nyc_text)
            },
        )
    }
    applyCameraWindow()
}

/** 在控制页里展开文件面板（滚动到能看到发送按钮的位置）。 */
internal fun MainActivity.openControlFilePanel() {
    // 用户 2026-12-16：控制页那张文件卡已删除（改为按钮 + 独立文件管理页）。
    // 这里只负责把通道能力打开并进入文件管理页，不再展开任何页内面板
    // —— 旧实现直接碰 `controlFileBody`，卡片删掉之后就成了真崩溃
    // （真机 crash：lateinit property controlFileBody has not been initialized）。
    remoteBrowser?.start()
    openFileManager()
}

/** 连接成功后的落地：控制页（不是画面）。 */
internal fun MainActivity.enterControlUi() {
    acquireSessionWakeLock()
    sessionControl.onSessionReady(controlLink)
    topBar.visibility = View.GONE
    bottomNav.visibility = View.GONE
    statusBar.visibility = View.GONE
    sessionPane.visibility = View.GONE
    controlPane.visibility = View.VISIBLE
    applyImmersive(false)
    // 断线提示只属于上一次断掉的那条会话：新会话落地时必须清掉。
    controlNotice.visibility = View.GONE
    controlNotice.text = ""
    droppedOverlay.visibility = View.GONE
    applyControlUi()
}

/**
 * 进入画面：只有这一条路会起视频解码。
 *
 * 解码器每段会话只起一次：退出画面再进来不该重建（重建会把首帧闸门与像素尺寸全部重来
 * 一遍，用户看到的是第二块黑屏）。会话断开时由 [PictureSessionState.onSessionDropped] 复位，
 * 重连后重新起解码器并重新声明光标通道（NYCD-344 观察 1）。
 */
internal fun MainActivity.enterPictureUi() {
    if (!isControlPaneInitialized()) return
    controlPane.visibility = View.GONE
    enterSessionUi()
    // 画布随控制页一起离开屏幕（Surface 销毁 → 解码器按身份拆掉，见 buildCameraCanvas）。
    // 不再有「把接流目标交给另一块面」这件事：只有一块画布。
    if (pictureSession.enterPicture()) {
        startVideoDecoder()
        videoDiagHandler.removeCallbacks(videoDiagTick)
        updateVideoPlaceholder()
        videoDiagHandler.postDelayed(videoDiagTick, VIDEO_DIAG_TICK_MS)
    }
}

/**
 * 退出画面回控制页：会话不断、五条通道的状态一条不动。
 *
 * 这里刻意**不做**任何 stop：画面是本地解码，退出它不等于结束会话（用户的原话是
 * 「退出来还在这个会话里」）；摄像头/麦克风是**被控端的设备**，它们只能由各自的开关关。
 */
internal fun MainActivity.leavePictureUi() {
    if (!isControlPaneInitialized()) return
    pictureSession.leavePicture()
    // 画面上按住的键与鼠标键先放掉：离开这一层之后没有任何界面能再收到它们的抬起事件。
    releaseAllKeys("leave_picture")
    releaseMouseButtons("leave_picture")
    hideIme()
    applyOverlay(SessionOverlay.NONE, "leave_picture")
    sessionPane.visibility = View.GONE
    applyImmersive(false)
    controlPane.visibility = View.VISIBLE
    applyControlUi()
}

/**
 * 进入会话界面：画面占满整块屏幕。
 *
 * 三件事必须一起做，少一件都对不上用户预期：
 *   1. 隐藏顶栏与页签 —— 它们占的一百多 dp 正是画面最缺的高度；
 *   2. 隐藏系统状态栏/导航栏（沉浸式，边缘划出可临时显示）；
 *   3. 显示会话层并立刻重算几何 —— 宽高要在这一刻才最终确定。
 *
 * 退出时**必须全部反向恢复**：不恢复的话，退出会话后通知栏、返回键都摸不到。
 */
internal fun MainActivity.enterSessionUi() {
    topBar.visibility = View.GONE
    bottomNav.visibility = View.GONE
    statusBar.visibility = View.GONE
    if (isControlPaneInitialized()) controlPane.visibility = View.GONE
    sessionPane.visibility = View.VISIBLE
    applyImmersive(true)
    // 还要再补两次：这一刻顶层 DecorView 往往还没附着/测量完，第一次 hide() 会被系统
    // 当成「窗口还没准备好」而静默忽略（真机实测：status bar 仍在，DecorView 只有 2316px）。
    // 等布局落定后再进一次，才是真正生效的那一次。
    sessionPane.post { if (connected) applyImmersive(true) }
    sessionPane.postDelayed({ if (connected) applyImmersive(true) }, 300)
    planner.reset()
    refreshGeometry()
    // 第一次进会话时底栏与面板可能都还没测量过（会话层之前是 GONE）：布局落定后补一次摆位。
    sessionPane.post { placeSheet() }
}

internal fun MainActivity.exitSessionUi() {
    // 标识只对「这一次会话」成立：会话结束就撤掉，下一次重新判定。
    sessionBadge = null
    if (isUnencryptedBadgeInitialized()) unencryptedBadge.visibility = View.GONE
    // 控制页也是会话层：会话结束时一起收掉，不然返回按钮会落在一块没有会话的页面上。
    if (isControlPaneInitialized()) controlPane.visibility = View.GONE
    topBar.visibility = View.VISIBLE
    bottomNav.visibility = View.VISIBLE
    statusBar.visibility = View.VISIBLE
    applyImmersive(false)
    // 面板一律收起：会话结束了还开着输入区或详情，用户不知道该从哪下手。
    // 诊断读数与鼠标面板的位置仍然记住（它们跨会话有意义）。
    applyOverlay(SessionOverlay.NONE, "exit_session")
}

/**
 * 沉浸式全屏：进会话隐藏状态栏与导航栏，退出恢复。
 *
 * 两套 API 都写：API 30 起 `WindowInsetsController` 是正统写法，
 * 更老的系统（本机 minSdk 24）只有 `systemUiVisibility` 那组 flag。
 * 刻意保留 LAYOUT_* 标志：没有它们，隐藏状态栏时画面会整体上移一跳。
 */
internal fun MainActivity.applyImmersive(on: Boolean) {
    Log.i("NYCDESK", "immersive=$on decor=${window.decorView.width}x${window.decorView.height}")
    // 三条路一起走：
    //   1. FLAG_FULLSCREEN —— 最老、被各家 ROM 认的最多的一条（MIUI 上只有它一定生效）；
    //   2. legacy systemUiVisibility —— 通知栏/导航栏的沉浸式（边缘划出临时显示）；
    //   3. API 30+ 的 WindowInsetsController —— 官方新写法，非 MIUI 机器上更干净。
    // 单独用 3 在本机实测**无效**（hide() 之后 DecorView 反而从 2400 收回到 2316，
    // 状态栏照旧）。宁可三条都写：它们语义一致，重复设置没有副作用。
    if (on) {
        window.addFlags(WindowManager.LayoutParams.FLAG_FULLSCREEN)
    } else {
        window.clearFlags(WindowManager.LayoutParams.FLAG_FULLSCREEN)
    }

    // 刘海/挖孔屏：默认 cutout 模式下窗口**不许**延伸到挖孔那一条，于是「隐藏状态栏」
    // 之后顶部仍留着 84px 的黑条（本机实测 DecorView 卡在 1080×2316，正是挖孔高度）。
    // 全屏时放开到 shortEdges，画面才能真正铺满 2400。
    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
        window.attributes = window.attributes.apply {
            layoutInDisplayCutoutMode = if (on) {
                WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES
            } else {
                WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_DEFAULT
            }
        }
    }

    @Suppress("DEPRECATION")
    window.decorView.systemUiVisibility = if (on) {
        View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY or
            View.SYSTEM_UI_FLAG_FULLSCREEN or
            View.SYSTEM_UI_FLAG_HIDE_NAVIGATION or
            View.SYSTEM_UI_FLAG_LAYOUT_STABLE or
            View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN or
            View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
    } else {
        0
    }

    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
        val controller = window.insetsController ?: return
        if (on) {
            window.setDecorFitsSystemWindows(false)
            controller.systemBarsBehavior =
                WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            controller.hide(WindowInsets.Type.systemBars())
        } else {
            window.setDecorFitsSystemWindows(true)
            controller.show(WindowInsets.Type.systemBars())
        }
    }
}

/**
 * 收起系统软键盘（断开/切页/关对话框时用，避免键盘悬在一个已关闭的会话上）。
 *
 * [token] 给对话框路径用：对话框里的输入框属于对话框窗口，用自己的 windowToken 才收得掉
 * —— 活动窗口的 token 收不掉另一个窗口上弹出的键盘（COL-281 关窗先收 IME 就是这一条）。
 */
internal fun MainActivity.hideIme(token: android.os.IBinder? = null) {
    val manager = getSystemService(Context.INPUT_METHOD_SERVICE) as? InputMethodManager ?: return
    val t = token ?: keyboardPanel?.field?.windowToken ?: currentFocus?.windowToken ?: return
    manager.hideSoftInputFromWindow(t, 0)
    Log.i("NYCDESK", "ime_hide")
}

