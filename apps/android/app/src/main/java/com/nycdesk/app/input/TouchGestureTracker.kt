package com.nycdesk.app.input

import kotlin.math.abs
import kotlin.math.hypot
import kotlin.math.max

private enum class State {
    /** 无手指。 */
    Idle,
    /** 单指按下，尚未定性（可能变 tap / 长按 / 拖动）。 */
    Pending,
    /** 已确认拖动：后续 Move 全部转发。 */
    Dragging,
    /** 双指已落下，尚未定性（捏合缩放还是平移视口）。 */
    TwoFingerPending,
    /** 已确认双指平移：后续中点位移交给 [TouchGestureTracker.onPan]（本端视口，不发包）。 */
    Panning,
    /** 已确认捏合缩放：后续间距变化换算缩放（本端视口，不发包）。 */
    Zooming,
}

/**
 * 触摸手势 → 鼠标语义 / 本端视口变换的纯 Kotlin 判定器。
 *
 * 为什么单独抽出来：手势判定（tap / 长按 / 拖动 / 双指缩放与平移）是纯状态机 + 阈值比较，
 * 摆进 `View.onTouchEvent` 就只能靠真机手点来验证。这里保持**零 android.\* 依赖**，
 * 输入是「像素坐标 + 事件时间戳 + 当前手指数」，输出是语义回调，JVM 单测可直接逐帧驱动。
 *
 * 平面约定：所有坐标都是**本 View 内的像素**，阈值也按像素传入（调用方用 density 把 dp 换算好），
 * 归一化到 0..10000 由上层做——本类不关心协议口径。
 *
 * 手势语义（用户 2026-12-30 拍板：放弃四指，双指只做缩放 + 平移，滚轮靠可拖动滚轮条）：
 *   - tap      —— 按下后 [longPressTimeoutMs] 内抬起且位移 < [tapSlopPx] → 左键 down+up（点一下）
 *   - 长按     —— 按下静止超过 [longPressTimeoutMs] → **当场不发任何按键**，只记下「长按已成立」：
 *                 * 之后抬起      → 右键单击（用户认可的「长按 = 右键」）；
 *                 * 之后开始移动  → 补一个左键按下 + 位移流，抬手补左键抬起（拖窗口/拖选/拖文件）。
 *   - 拖动     —— 位移超过 [tapSlopPx] → 持续 Move，**不**带任何按键
 *   - 双指平移 —— 手指数 = 2 且中点进度先到 1.0 → [onPan]（本端视口位移，**不发任何远端包**）。
 *                 1x 时宿主 `applyPan` 返回 false（无余量可挪），双指拖动因此无效果；
 *                 放大后平移视口，松手时宿主按需回弹橡皮筋。
 *   - 双指捏合 —— 手指数 = 2 且间距进度先到 1.0 → [onZoom]（本端缩放，**不发任何远端包**）
 *   - 双指轻触 —— 不产生任何语义（用户确认不加「双指点击 = 中键」；中键走工具条/抽屉
 *                 「按住中键」与鼠标面板中键按钮）。
 *   - 三指及以上 —— **什么都不做**：整个让给系统（ColorOS/MIUI 的三指下滑截屏会在 App
 *                 之前把事件截走），判定器在三指落下后不进入任何自定义状态，不产生
 *                 滚轮/中键/缩放/平移，也不回退成双指或单指判定，全部抬起即回 Idle。
 *
 * ## 滚轮不在判定器里
 *
 * 用户 2026-12-30 拍板：双指只做缩放 + 平移，清除其他功能；滚轮完全靠半透明可拖动滚轮条
 * （[WheelBarController] / `WheelBarView`）或鼠标面板的 ▲/▼。判定器因此不再发 onWheel/onHWheel，
 * 也不再持有滚轮累积、步长、方向锁与灵敏度 —— 这些全在滚轮条那一处。
 *
 * ## 为什么不是三指滚轮
 *
 * 三指原本是滚轮/中键通道的入口，但 ColorOS/MIUI 的系统「三指下滑截屏」会在 App 之前把
 * 三指事件截走，App 根本收不到，功能实际失效；三指还回去之后截屏恢复。三指（以及漏进来
 * 的四指及以上）事件偶尔漏进来时判定器也**不拦截**：不进任何自定义状态、不发任何语义，
 * 全抬回 Idle，既不与系统截屏抢事件，也不会把手势卡在中间状态。
 *
 * ## 长按为什么不再立刻按死右键
 *
 * 用户的原话是「无法按住拖动窗口」。旧实现长按一成立就发 Right down，于是之后任何移动
 * 都是**右键拖拽**（Windows 会弹「移动到此处」菜单），永远走不到左键拖动；而左键只能靠
 * 界面上的锁存开关，用户根本不会想到去按那个。
 *
 * 现在把按键推迟到两个确定的分支上：**抬手**（= 右键单击）与**开始移动**（= 左键拖动）。
 * 同一根手指仍然只产生一个语义结果（右键 / 左键拖动 二选一），用 [state] 与
 * [longPressArmed] 单向推进保证不重复发。
 *
 * ## 单指永远是光标，双指才是视口
 *
 * 旧实现里「放大态的单指拖动」被路由成平移本端视口，于是用户放大之后单指滑动
 * 一个包都不发（「缩放后不再能跟随」）。现在单指只干一件事：把指尖位置/位移交给宿主
 * 驱动远端光标；平移视口并入双指手势（双指本来就接管了捏合，平移与捏合是同一套两指动作）。
 *
 * ## 移动量是**相对位移**，不是绝对坐标
 *
 * [onMove] 交出的是「这一步手指走了多少」，宿主据此决定是移动远端光标
 * 还是（相对语义下）乘增益换算。**绝不交出触点自身的坐标**：那个值语义上是
 * 「点到了画面里的哪个位置」，只能喂给绝对定位的鼠标，而触摸板要的是相对位移。
 *
 * 这两者曾经混用过一次，后果是：手指在采集板上移动 10px，远端光标会跑到「画面 10% 处」；
 * 手指退回来一点，光标还锚在最后那次触点处 —— 表现为**光标不跟手、落点永远偏移**，
 * 而且偏得毫无规律（取决于触点离采集板左边多远），看起来像注入层的问题，实际是单位错了。
 * 一个触摸板手势要能稳定点中 20px 的目标，位移必须按**增益**换算，而不是按比例映射。
 *
 * 双指手势的优先级（旧清单 T3 的约束：两者不能互相抢占）：
 *   第二根手指落下后先进 [State.TwoFingerPending]，**归一化进度第一次到 1.0 的那一方定性，
 *   之后锁死（迟滞）**到全部手指抬起——锁定之后另一维度再怎么越过 1.0 都不许翻盘，
 *   否则平移挪到一半会突然开始缩放。两者同帧到 1.0 时按捏合处理：判错的代价不对称——
 *   误判成平移只是本端画面换了个位置，拖回去就恢复；误判成缩放会改变倍数，代价更大。
 *
 * 关键纪律：同一根手指按下后，**只允许产生一个语义结果**（左键点击 / 右键 / 拖动 三选一），
 * 用 [state] 单向推进保证「长按触发后抬手不会再补一次左键」。
 */
class TouchGestureTracker(
    /**
     * 点击与长按的分界时间（毫秒）：短于它且没挪动 = 点击，达到它且没挪动 = 长按。
     *
     * 400ms 而不是系统的 500ms：长按之后**还要再移动**才开始拖动，阈值太长会让
     * 「按住 → 拖」的起手多等半秒，手感发木。
     */
    val longPressTimeoutMs: Long = DEFAULT_LONG_PRESS_TIMEOUT_MS,
    /**
     * 位移阈值（像素）。
     *
     * 默认值直接取 dp 常量，只在 density≈1.0 时等于真实像素；
     * **View 必须显式把 dp 乘 density 后传进来**（见 InputPadView），别依赖这个默认。
     */
    private val tapSlopPx: Float = DEFAULT_TAP_SLOP_DP,
    /**
     * 相对位移开始上报的阈值（像素）：比 [tapSlopPx] 小，触摸板起手不再等满 12dp 才动
     * （NYCD-507 后续：42px→8dp 量级）。越过它就开始发 [onMove]（从落点补发整段），
     * 但**轻点/长按的判定阈值仍是 [tapSlopPx]**：在 [moveStartSlopPx]..[tapSlopPx] 之间
     * 抬手仍按轻点处理，代价是轻点时远端光标最多先挪了这一小段（见类注释）。
     */
    private val moveStartSlopPx: Float = DEFAULT_MOVE_START_SLOP_DP,
    /** 两指间距变化多少像素才算「捏合」；同上，View 会传 dp×density。 */
    private val pinchSlopPx: Float = DEFAULT_PINCH_SLOP_DP,
    /**
     * 间距变化的**死区**（像素，生产路径是 5dp×density）：小于它的变化一律不算「在捏」。
     *
     * 手指落地/抬起时的沉降与手掌自然张开就有这个量级的抖动，而捏合是最贵的误判
     * （它会把模式内所有双指拖动改写含义），所以先减掉再比进度，而不是拿原始变化量直接比。
     */
    private val pinchDeadZonePx: Float = DEFAULT_PINCH_DEAD_ZONE_DP,
) {
    /**
     * 单指拖动位移（**相对**增量，单位：本 View 像素，方向与手指一致）。
     *
     * 注意语义：交出去的是「这一步手指走了多少」，**不是**触点坐标。
     * 确认进入拖动的那一帧，交的是「从落点到当前点」的整段位移。
     */
    var onMove: ((dx: Float, dy: Float) -> Unit)? = null

    /**
     * 指尖**位置**（本 View 像素），单指按下期间每帧回调。
     *
     * 与 [onMove] 是两件不同的事，刻意分成两个回调：绝对定位语义要的是「手指落在哪个点」，
     * 相对位移语义要的是「走了多少」。曾经把位置塞进 [onMove]（因为两者都是浮点数），
     * 于是在触摸板语义下按一下等于先让光标飞出手指坐标那么远——「一点就偏」的直接成因。
     *
     * 亚阈值的微动也照常上报：绝对语义下光标必须从第一像素起就跟手，而不是等越过拖动
     * 阈值才瞬移过去。
     */
    var onTrack: ((x: Float, y: Float) -> Unit)? = null

    /**
     * 鼠标按键（button 取协议 MouseButton 口径："Left"/"Right"）。
     *
     * [fromDoubleTap] = 这一下是**双击的第二下**（同位、窗口内，见 [DOUBLE_TAP_WINDOW_MS]）：
     * 发送层据此省掉第二次定位帧，Windows 才能把两次 down 合成双击（DESK-05）。
     */
    var onButton: ((button: String, x: Float, y: Float, down: Boolean, fromDoubleTap: Boolean) -> Unit)? = null

    /**
     * 一次**单击**（落在 tap 判据内、不带按键语义的收尾）：直连模式用它做「点画面弹键盘」
     * —— 它与 onButton(Left, down=true) 不同处在于只覆盖单击这一条路，拖动开始、
     * 长按右键、锁存拖动都不会触发，键盘不会跟着拖动乱弹。
     */
    var onTap: ((x: Float, y: Float) -> Unit)? = null

    /** 本地缩放：factor 是相对上一次的倍数，锚点为双指中点 (x, y)（本 View 像素）。 */
    var onZoom: ((x: Float, y: Float, factor: Float) -> Unit)? = null

    /**
     * 双指平移视口的位移（本 View 像素，**方向与手指一致**）。
     *
     * 交的是手指走了多少而不是视口该走多少：把「手指位移 → 内容位移」的换算收在
     * `RemoteViewport.applyPan` 一处（内容跟手，1:1），两者各反一次向就会「越拖越偏」。
     * 1x 时 `applyPan` 返回 false，宿主不做任何重排、也不发任何远端包。
     */
    var onPan: ((dx: Float, dy: Float) -> Unit)? = null

    /** 手势被取消等「需要全释放」的场合回调（对应协议 ReleaseAll）。 */
    var onRelease: (() -> Unit)? = null

    /**
     * 定性结果的回调（诊断用）：把「这一下被判成什么」连同两个进度交出去。
     *
     * 为什么不能靠 [onZoom]/[onPan] 推断：那两者只在**真发帧**时响，而用户抱怨的形态
     * 恰恰是「判成了缩放或平移，所以一次拖动都没发生」。只有定性那一刻的回调能照出这一层。
     */
    var onDecide: ((verdict: GestureVerdict, pinchProgress: Float, panProgress: Float) -> Unit)? = null

    private var state = State.Idle
    private var downX = 0f
    private var downY = 0f
    private var downTimeMs = 0L
    private var lastX = 0f
    private var lastY = 0f

    /**
     * 本次单指手势在 Pending 阶段已经发过相对位移（越过 [moveStartSlopPx] 但还没到
     * [tapSlopPx]）。后续只发增量，越过拖动阈值时不再重发「落点→当前点」整段。
     */
    private var movedWhilePending = false

    /**
     * 长按已成立，但**还没发出任何按键**：等抬手（右键单击）或等移动（左键拖动）。
     *
     * 这是「按住即拖」与「长按 = 右键」共存的唯一办法：按键必须在分支确定之后才发，
     * 否则先发的那个按键会把另一条路堵死。
     */
    private var longPressArmed = false

    /** 拖动期间是否由本手势按着左键（长按后移动进来的拖动）。抬手/取消时要补 up。 */
    private var leftButtonHeld = false

    /** 本次按下的 tap 是双击的第二下：抬手补按键时随 [onButton] 带出，发完即清。 */
    private var doubleTapArmed = false

    /** 双指落下时的中点与间距，用于判定「捏合」还是「平移」。 */
    private var twoFingerX = 0f
    private var twoFingerY = 0f
    private var span0 = NO_SPAN

    /** 最近一帧看到的间距与手指数：诊断叠加层要显示「此刻」的两个进度，只能从这里取。 */
    private var lastSpanSeen = NO_SPAN
    private var lastPointers = 0

    /**
     * 本场手势里出现过三指（闩锁到所有手指抬起）：三指及以上整个让给系统截屏，判定器保持静默。
     *
     * 为什么也需要闩锁：三指抬起一根剩两指时若重开双指判定，一次被系统截走的「三指下滑」
     * 漏进来的后半段会被当成双指平移/缩放；单指同理。静默期间不进入任何自定义状态、
     * 不发任何语义，直到全部手指抬起回 [State.Idle]。
     */
    private var threeFingerInert = false

    /**
     * 外部锁存的鼠标键（"Left"/"Middle"/"Right"，null = 没有）。
     *
     * 锁存是**宿主**的概念（工具条上的锁存键、浮动面板），判定器只读它，不拥有它：
     * 键的按下/抬起由宿主发，判定器负责两件事 ——
     *   * 单指拖动时**不再补发第二个 down**（那个键已经被锁存按住了，拖动只发位移）；
     *   * 锁存期间**不武装长按**（长按那套语义会按出第二个键，见 [longPressFired]）。
     * 与「左键锁存」的既有行为同构：锁存按着左键时，单指拖动就是左键拖动。
     */
    var latchedButton: String? = null
        set(value) {
            if (field == value) return
            field = value
            // 锁存一变，进行中的按键意图就作废：已武装的长按（抬手补右键）不许再兑现。
            longPressArmed = false
            // 拖动途中自己按下的左键也要放掉：否则远端会有两个键同时按住。
            if (value != null && leftButtonHeld) {
                onButton?.invoke(BUTTON_LEFT, lastX, lastY, false, false)
                leftButtonHeld = false
            }
        }

    /** 当前手指数（宿主用来判断「现在是不是单指在移动光标」，如边缘自动平移）。 */
    val pointerCount: Int get() = lastPointers

    /**
     * 上一次手势的定性结果：抬手之后仍然保留，直到下一次按下。
     *
     * 验收要看的是「这一下判成了什么」，而判定完成时手指通常还按着；等抬手再读，
     * 状态机已经回到 Idle。没有这个字段，就只能靠 onZoom/onPan 反推（判成缩放时它一声不响）。
     */
    private var lastVerdict = GestureVerdict.IDLE

    /** 上一次上报给 [onZoom] 时的两指间距，用于算增量倍数。 */
    private var lastSpan = NO_SPAN

    /** 上一次 tap 的时间与落点：下一次按下若在窗口内且落在同一处，就是双击。 */
    private var lastTapTimeMs = NO_TIME
    private var lastTapX = 0f
    private var lastTapY = 0f

    /**
     * 连续支持「捏合」的帧数：一帧尖峰不算数，见 [decideTwoFinger]。
     *
     * 只给捏合加这道闸、不给平移加，是因为两者判错的代价不对称，而且**后果的性质不同**：
     * 判错一次平移只是画面没挪（用户再拖一次就好，动作看得见）；判错一次缩放会先把本端画面
     * 换个倍数，之后双指拖动就被当成平移视口 —— 1x 画面上没有可挪的余量，于是「翻了倍之后
     * 双指怎么划都不动了」，而且没有任何提示。
     */
    private var pinchStreak = 0

    /**
     * 当前是否处于「按键生效或即将生效」状态，供上层做视觉提示。
     *
     * 三种情况都算：长按已成立（接下来不是右键就是拖动）、拖动中按着左键、
     * 以及外部锁存按着某个键（[latchedButton] —— 那个键的按下/抬起由宿主发）。
     */
    val isButtonHeld: Boolean get() = longPressArmed || leftButtonHeld || latchedButton != null

    /**
     * 手指按下。pointers 为本次事件后的手指数（含新按下的这根）。
     *
     * @param x/y  单指时就是该手指位置；双指时传**两指中点**（见 InputPadView 的换算）。
     * @param span 双指间距（像素）。默认 [NO_SPAN] 表示调用方不提供——此时无法判定捏合，
     *             双指只能走平移（只有不喂 span 的调用方会走到；生产路径始终提供）。
     */
    fun down(x: Float, y: Float, timeMs: Long, pointers: Int = 1, span: Float = NO_SPAN) {
        lastPointers = pointers
        lastSpanSeen = span
        if (pointers >= 2) {
            // 第二根手指落下：立刻作废单指阶段的意图像（未发的 tap/长按都不再补发）。
            lastTapTimeMs = NO_TIME
            when {
                // 三指及以上整个让给系统截屏：不进任何自定义状态，只记静默闩锁直到全部抬起。
                pointers >= 3 -> enterThreeFingerInert()
                // 三指手势中途剩两指又落下新指：仍在同一场三指手势内，不重开双指判定。
                threeFingerInert -> Unit
                else -> enterTwoFinger(x, y, span)
            }
            return
        }
        // 双击（DESK-05）：与上一 tap 同处（阈值沿用 tapSlop）且时间在窗口内 → 这一次
        // tap 是双击的第二下。它照常走下面的普通 tap 路径，差别只在抬手补按键时
        // [onButton] 带 fromDoubleTap，发送层据此省掉第二次定位帧，Windows 才能把两次
        // down 合成双击。曾经这里进的是本地缩放（DoubleTapZoom）——同一个手势上「缩放」
        // 与「双击打开文件」互斥，用户验收判据（2026-12-15）选了后者，缩放保留捏合入口。
        doubleTapArmed = lastTapTimeMs != NO_TIME && timeMs != NO_TIME &&
            timeMs - lastTapTimeMs in 1..DOUBLE_TAP_WINDOW_MS &&
            hypot(x - lastTapX, y - lastTapY) < tapSlopPx
        lastTapTimeMs = NO_TIME
        state = State.Pending
        downX = x.coerceAtLeast(0f)
        downY = y.coerceAtLeast(0f)
        downTimeMs = timeMs
        lastX = downX
        lastY = downY
        longPressArmed = false
        leftButtonHeld = false
        movedWhilePending = false
        span0 = NO_SPAN
        lastSpan = NO_SPAN
        // 手指一落下就把位置交出去：绝对语义下「手指落在哪，光标就该在哪」。
        // 这一步同时保证了随后的 tap / 长按右键落在指尖处（按键帧本身不移动光标）。
        onTrack?.invoke(downX, downY)
    }

    /**
     * 手指移动。pointers 为当前手指数；双指时 x/y 为两指中点、span 为两指间距。
     */
    fun move(x: Float, y: Float, pointers: Int = 1, span: Float = NO_SPAN) {
        lastPointers = pointers
        // 三指及以上整个让给系统截屏：任何移动都不产生语义，也不退回双指/单指判定。
        if (pointers >= 3 && !threeFingerInert) enterThreeFingerInert()
        if (pointers >= 3 || threeFingerInert) return
        if (pointers >= 2) {
            lastSpanSeen = span
            when (state) {
                State.Panning -> emitPan(x, y)
                State.Zooming -> zoomStep(x, y, span)
                State.TwoFingerPending -> decideTwoFinger(x, y, span)
                // 单指拖到一半又落下一根手指：放弃拖动语义，转成双指（转之前已把按住的键放掉）。
                else -> enterTwoFinger(x, y, span)
            }
            return
        }
        // 差分必须用**移动前**的 lastX/lastY 当起点：先写 last 再读就成了 x-x=0，
        // 每一步位移都变成 (0,0)，拖动完全不跟手（这个错曾经真实存在过）。
        val beforeX = lastX
        val beforeY = lastY
        lastX = x
        lastY = y
        when (state) {
            State.Pending -> movePending(beforeX, beforeY, x, y)
            State.Dragging -> {
                onTrack?.invoke(x, y)
                emitMove(beforeX, beforeY, x, y)
            }
            // 双指平移/缩放期间剩下一根手指的移动忽略：双指手势还没结束。
            else -> Unit
        }
    }

    /**
     * 单指 Pending 阶段的位移路由：长按拖动启动、12dp 拖动阈值、8dp 起手阈值。
     *
     * 抽出来是因为 [move] 已顶到 detekt 的复杂度/嵌套阈值；本函数只有 Pending 一条路径。
     */
    private fun movePending(beforeX: Float, beforeY: Float, x: Float, y: Float) {
        if (longPressArmed) {
            // 长按已成立、手指开始移动 = 按住拖（拖窗口/拖选/拖文件）。
            // 左键在越过 slop 的那一帧补按下：阈值之内仍可能是「长按后手抖一下」，
            // 那时按死左键会把随后的右键单击变成「左键点一下」。
            if (distanceFromDown(x, y) < tapSlopPx) {
                // 长按成立前若已越过起手阈值发过位移（movedWhilePending），阈值内的
                // 回摆也必须发增量：lastX 每帧都在走，漏发一帧再越线按增量补就会
                // 把吞掉的位移重复计入（NYCD-510 M1 往返漂移）。
                if (movedWhilePending) emitPendingMove(beforeX, beforeY, x, y)
                return
            }
            state = State.Dragging
            longPressArmed = false
            leftButtonHeld = true
            doubleTapArmed = false
            onButton?.invoke(BUTTON_LEFT, downX, downY, true, false)
            // 位置帧先补到当前点再发位移：绝对语义下拖动就是「位置流 + 左键按着」，
            // 少了这一帧，从按下到越过阈值的那一段位移在绝对语义里就丢了。
            onTrack?.invoke(x, y)
            emitPendingMove(beforeX, beforeY, x, y)
            return
        }
        // 位置先于定性上报：绝对语义下光标从第一像素起就要跟手。
        onTrack?.invoke(x, y)
        val moved = distanceFromDown(x, y)
        if (moved >= tapSlopPx) {
            // 越过阈值：定性为拖动，并把「从落点到当前点」这一整段位移补发一次，
            // 避免第一段位移丢失（否则起步会少走十几像素，手感发钝）。
            state = State.Dragging
            doubleTapArmed = false
            emitPendingMove(beforeX, beforeY, x, y)
        } else if (!doubleTapArmed && (moved >= moveStartSlopPx || movedWhilePending)) {
            // 起手阈值（8dp 量级）就发相对位移，触摸板不用等满 12dp 才动；
            // 判定阈值没变：这段里抬手仍是轻点/长按（光标最多先挪这一小段）。
            // 一旦开始发增量，Pending 内后续每帧都要发（含回到 8dp 死区里的回摆）：
            // 否则 lastX 在走而位移被吞，再越线按增量补会重复计入（NYCD-510 M1）。
            // 双击第二下例外：手抖若先把光标挪了，Windows 的双击空间阈值会失效
            // （DESK-05），所以第二下仍等越过 tapSlop 才发位移。
            emitPendingMove(beforeX, beforeY, x, y)
        }
        // 还没起手（未到 8dp、且没开始发过增量）时故意不发相对位移：否则轻点时
        // 远端光标会先抖一下。（绝对定位不受影响 —— 那是 onTrack 的事。）
    }

    /**
     * Pending 阶段（含越过拖动阈值的那一帧）发相对位移：第一次越过 [moveStartSlopPx] 时
     * 从落点补发整段并记下 [movedWhilePending]；之后只发上一帧到当前帧的增量，避免重复。
     */
    private fun emitPendingMove(beforeX: Float, beforeY: Float, x: Float, y: Float) {
        if (movedWhilePending) {
            emitMove(beforeX, beforeY, x, y)
        } else {
            emitMove(downX, downY, x, y)
            movedWhilePending = true
        }
    }

    /**
     * 把「从 (fromX,fromY) 走到 (x,y)」这一步位移交出去。
     *
     * 注意：这里**只发位移**，不带落点。曾经在拖动确认那一帧之后还顺手发过一次
     * 「落点的绝对坐标」，想着「顺便把光标挪过去」；结果宿主把它当位移的起点用，
     * 位移与位置两套坐标系在同一根手指上打架，光标被钉在指下、越拖越偏。
     * 落点只有 [onTrack] 与 [onButton] 该管，拖动一律只认位移。
     */
    private fun emitMove(fromX: Float, fromY: Float, x: Float, y: Float) {
        onMove?.invoke(x - fromX, y - fromY)
    }

    /** 手指抬起。pointers 为本次事件后仍留在屏上的手指数。 */
    fun up(x: Float, y: Float, timeMs: Long, pointers: Int = 0) {
        lastPointers = pointers
        if (threeFingerInert) {
            // 三指及以上静默到所有手指抬起：中途剩两指/一指也不重开任何判定，不发任何点击。
            if (pointers == 0) endMultiFingerGesture()
            return
        }
        if (state == State.Panning || state == State.Zooming) {
            // 缩放/平移是本端几何，抬手就停住；中途抬一根剩单指不重开单指判定。
            if (pointers == 0) state = State.Idle
            return
        }
        if (state == State.TwoFingerPending) {
            // 还没定性就抬手：这条手势一个包都没发过，直接作废（双指轻点不产生任何语义）。
            if (pointers == 0) state = State.Idle
            return
        }
        if (state == State.Dragging) {
            // 拖动结束：只有「长按后移动」进来的拖动按着左键，补 up；普通拖动本来就没按键。
            if (leftButtonHeld) {
                onButton?.invoke(BUTTON_LEFT, x, y, false, false)
                leftButtonHeld = false
            }
            state = State.Idle
            movedWhilePending = false
            return
        }
        if (state != State.Pending) return

        if (longPressArmed) {
            // 停住之后抬手 = 右键单击。位置帧已经停在按下的那一点（停住期间不上报位置），
            // 所以右键落在用户指的地方。
            longPressArmed = false
            onButton?.invoke(BUTTON_RIGHT, downX, downY, true, false)
            onButton?.invoke(BUTTON_RIGHT, downX, downY, false, false)
            state = State.Idle
            return
        }

        val stillWithinSlop = distanceFromDown(x, y) < tapSlopPx
        val elapsed = timeMs - downTimeMs
        // 单击与长按的分界就是长按阈值本身：按满它、定时器已经成立 → 走上面的右键分支；
        // 没按满就抬起 → 单击。**不再**另设更短的上限（交互稿曾写 200ms，2026-11-28 撤回）：
        // 200–400ms 那一下既不满足「单击 ≤200ms」也没到长按，会掉进长按兜底变成右键，
        // 慢手用户点一下弹右键菜单 —— 比「误判成一次点击」糟糕得多。
        if (stillWithinSlop && elapsed < longPressTimeoutMs) {
            // tap：落点已由 down() 的 onTrack 定位过，这里只补按键。
            // 双击的第二下带 fromDoubleTap（发送层据此省掉第二次定位帧，DESK-05），发完即清。
            onButton?.invoke(BUTTON_LEFT, downX, downY, true, doubleTapArmed)
            onButton?.invoke(BUTTON_LEFT, downX, downY, false, doubleTapArmed)
            onTap?.invoke(downX, downY)
            doubleTapArmed = false
            // 记下这一下：下一次按下若落在同一处且在窗口内，就是双击。
            if (timeMs != NO_TIME) {
                lastTapTimeMs = timeMs
                lastTapX = downX
                lastTapY = downY
            }
        }
        // 原地按了很久却没走长按定时器（宿主没调 longPressFired）：按长按语义兜底成右键，
        // 宁可多一次右键也不要「按了半天什么都没发生」。
        else if (stillWithinSlop) {
            onButton?.invoke(BUTTON_RIGHT, downX, downY, true, false)
            onButton?.invoke(BUTTON_RIGHT, downX, downY, false, false)
        }
        doubleTapArmed = false
        movedWhilePending = false
        state = State.Idle
    }

    /**
     * 长按定时器：由 View 用 postDelayed 在 [longPressTimeoutMs] 后调用一次。
     *
     * 只在「仍停在 Pending 且没挪动」时生效。**不发任何按键**——只把意图记下来，
     * 等抬手（右键）或开始移动（左键拖动）再发，见类注释。
     * 返回 true 表示长按真的成立了（测试与 UI 提示都靠它判断）。
     */
    fun longPressFired(): Boolean {
        if (state != State.Pending) return false
        // 外部锁存按着某个键时不武装长按：长按的两条出口（抬手右键 / 移动补左键）都会
        // 在远端再按下一个键，而「同一时刻只锁一个键」是锁存自己的硬规则。
        // 此时用户要的是「按住那个锁存键拖动」，慢手拖动必须仍然是同一场拖动。
        if (latchedButton != null) return false
        // 已经成立过：重复触发没有意义（View 侧本来就只排一次定时器）。
        if (longPressArmed) return false
        if (distanceFromDown(lastX, lastY) >= tapSlopPx) return false
        // 长按不是 tap：不许它和下一次按下凑成「双击」。
        lastTapTimeMs = NO_TIME
        doubleTapArmed = false
        longPressArmed = true
        return true
    }

    /**
     * 手势被取消（ACTION_CANCEL / 被父容器抢走 / 窗口失焦）。
     *
     * 取消的语义是「把可能按住的东西放掉」，所以：本手势按过左键就补 up；
     * 只是「长按已成立但还没发键」则什么都不用发（远端没有任何按键状态被改过）。
     * 只有真正按着键时才发 onRelease，避免把远端「用户自己按住的键」一并撤掉。
     */
    fun cancel() {
        lastTapTimeMs = NO_TIME
        doubleTapArmed = false
        val hadLeftDown = leftButtonHeld
        if (hadLeftDown) {
            onButton?.invoke(BUTTON_LEFT, lastX, lastY, false, false)
        }
        leftButtonHeld = false
        longPressArmed = false
        // 手指数也要清：宿主拿它判断「还是不是单指在移光标」（边缘自动平移），
        // 取消之后还报 1 会让边缘跟随继续推画面。
        lastPointers = 0
        // 上一次的定性也清：切模式/取消之后诊断层还挂着「平移」，会让人以为刚才那一下判成了平移。
        lastVerdict = GestureVerdict.IDLE
        span0 = NO_SPAN
        movedWhilePending = false
        endMultiFingerGesture()
        lastSpan = NO_SPAN
        if (hadLeftDown) onRelease?.invoke()
    }

    /** 放掉可能按着的左键并作废未兑现的 tap/长按意图（切换手势通道前的共同前置）。 */
    private fun releasePendingIntent() {
        if (leftButtonHeld) {
            onButton?.invoke(BUTTON_LEFT, downX, downY, false, false)
            leftButtonHeld = false
        }
        longPressArmed = false
        movedWhilePending = false
        lastTapTimeMs = NO_TIME
    }

    /** 结束三指这类多指闩锁手势：回 Idle 并清掉静默闩锁。 */
    private fun endMultiFingerGesture() {
        state = State.Idle
        threeFingerInert = false
    }

    /**
     * 进入双指手势（未定性）。
     *
     * 这里**不再**上报位置：双指落下是缩放/平移的开始，不是「想把光标挪到这里」。
     * 旧实现在这里发了一次坐标（占的是 [onMove] 的位移位），于是每次双指手势都会先把
     * 光标按手指坐标飞出去一段 —— 用户看到的是「一碰画面光标乱跳」。
     */
    private fun enterTwoFinger(x: Float, y: Float, span: Float) {
        // 兜底：单指阶段已经把左键按下（长按后移动 → 拖动），转双指前必须先补 Left up，
        // 否则左键会一直粘在远端（表现为远端一直处于「按住」状态，点什么都变成拖）。
        releasePendingIntent()
        twoFingerX = x
        twoFingerY = y
        span0 = span
        lastSpan = span
        lastSpanSeen = span
        pinchStreak = 0
        // 不提供 span 的调用方无法判定捏合（pinchProgressAt 恒为 0），双指只可能定性为平移。
        state = State.TwoFingerPending
        lastX = x
        lastY = y
    }

    /**
     * 三指落下：整个手势让给系统截屏，判定器只记一个静默闩锁直到全部手指抬起。
     *
     * 与 [enterTwoFinger] 一样要先放掉可能按着的左键、作废未兑现的 tap/长按意图，
     * 然后回 [State.Idle]：不进入任何自定义状态、不发位置帧、不发任何按键/滚轮/缩放/平移。
     */
    private fun enterThreeFingerInert() {
        releasePendingIntent()
        threeFingerInert = true
        state = State.Idle
        // 上一次手势的定性结果不再属于这一场：诊断层不该挂着上一场的「平移/缩放」。
        lastVerdict = GestureVerdict.IDLE
    }

    /**
     * 双指手势定性：**归一化进度**先到 1.0 的一方说了算，定性后锁死到抬手。
     *
     * 两个进度各按自己的阈值量：
     *   * `pinchProgress = |span - span0| / pinchSlopPx`（24dp，先减 5dp 死区）
     *   * `panProgress   = max(|Δmx|, |Δmy|) / tapSlopPx`（12dp）
     *
     * 为什么不能比绝对位移：两指间距的抖动与中点位移**量纲不可比**。旧判据是
     * 「间距越过 24dp 且不小于中点位移」，而双指横滑时手掌自然张开就能把间距带到 20~30dp，
     * 一次正常横滑很容易先满足「26 ≥ 15」被锁成缩放。换成进度比之后，同样的 26dp 间距
     * 只值 1.08，而 15dp 中点已经是 1.25，平移赢。
     *
     * 两轴取 [max] 而不是合成位移：横向进度必须能独立把「平移」推到 1.0，
     * 否则横向划动只能靠纵向抖动帮忙；取 max 也让两个进度落在同一条轴上比较。
     *
     * 同帧同时到 1.0 时判捏合（见类注释的「代价不对称」）。平移只发本端视口变换
     * （[onPan]），捏合只发本端缩放（[onZoom]），两者都不发任何远端包。
     */
    private fun decideTwoFinger(x: Float, y: Float, span: Float) {
        lastX = x
        lastY = y
        val pinchProgress = pinchProgressAt(span)
        val panProgress = panProgressAt(x, y)
        // 捏合要**连续 [ZOOM_CONFIRM_FRAMES] 帧**都满足才定性：第二根手指落地那几帧，
        // 两指间距会因为按下去的手感跳一下（真机实测 ±3mm 抖动/沉降时 8 次里有 7 次
        // 在头一帧就被判成缩放），而这一次误判的后果是之后整场双指拖动都被改写成平移。
        // 平移不加这道闸：它判错了只是画面没挪，代价与收益不成比例。
        val pinchPending = pinchProgress >= 1f && pinchProgress >= panProgress
        pinchStreak = if (pinchPending) pinchStreak + 1 else 0
        when {
            pinchStreak >= ZOOM_CONFIRM_FRAMES -> {
                startZooming(x, y, span)
                lastVerdict = GestureVerdict.ZOOM
                onDecide?.invoke(GestureVerdict.ZOOM, pinchProgress, panProgress)
            }
            // 捏合正在等第二帧时**不许**判平移：同帧都到 1.0 按旧约定归捏合，
            // 少了这一句，等确认的那一帧就会被平移抢走，真捏合永远轮不到。
            pinchPending -> Unit
            panProgress >= 1f -> {
                startPanning(x, y)
                lastVerdict = GestureVerdict.PAN
                onDecide?.invoke(GestureVerdict.PAN, pinchProgress, panProgress)
            }
            else -> Unit
        }
    }

    /** 间距进度：|Δspan| / pinchSlop，≥1.0 才算「在捏」。 */
    private fun pinchProgressAt(span: Float): Float {
        if (span < 0f || span0 <= 0f || pinchSlopPx <= 0f) return 0f
        // 先减死区再比 progress：5dp 手沉降不该被算成「在捏」，而捏合是最贵的误判。
        return (abs(span - span0) - pinchDeadZonePx).coerceAtLeast(0f) / pinchSlopPx
    }

    /** 中点进度：max(|Δmx|, |Δmy|) / tapSlop，≥1.0 才算「在划」。 */
    private fun panProgressAt(x: Float, y: Float): Float =
        if (tapSlopPx > 0f) max(abs(x - twoFingerX), abs(y - twoFingerY)) / tapSlopPx else 0f

    /**
     * 判定现场快照：诊断叠加层与日志共用。
     *
     * 进度只在双指态下有意义（单指态里 [twoFingerX]/[twoFingerY] 还是上一轮的值，
     * 拿它算出来的数会让人以为「单指也在划」）。
     */
    fun diag(): GestureDiag {
        val twoFinger = state == State.TwoFingerPending || state == State.Panning ||
            state == State.Zooming
        return GestureDiag(
            channel = channelOf(),
            pointers = lastPointers,
            // 抬手之后 state 回到 Idle，但「这一下判成了什么」正是要看的东西。
            verdict = if (state == State.Idle) lastVerdict else verdictOf(),
            pinchProgress = if (twoFinger) pinchProgressAt(lastSpanSeen) else 0f,
            panProgress = if (twoFinger) panProgressAt(lastX, lastY) else 0f,
        )
    }

    /**
     * 当前手势走的是哪条通道：三指及以上静默期报「空」—— 让给系统截屏，App 这边没有通道在工作；
     * 双指走缩放/平移仲裁，单指走光标/点击。
     */
    private fun channelOf(): GestureChannel = when {
        threeFingerInert || lastPointers >= 3 -> GestureChannel.NONE
        lastPointers == 2 -> GestureChannel.TWO
        lastPointers == 1 -> GestureChannel.SINGLE
        else -> GestureChannel.NONE
    }

    private fun verdictOf(): GestureVerdict = when (state) {
        State.Idle -> GestureVerdict.IDLE
        State.Pending, State.Dragging -> GestureVerdict.SINGLE
        State.TwoFingerPending -> GestureVerdict.UNDECIDED
        State.Panning -> GestureVerdict.PAN
        State.Zooming -> GestureVerdict.ZOOM
    }

    /**
     * 进入平移：把「越过阈值之前」已经发生的那段中点位移一次性补上，
     * 否则内容会在定性那一刻落后手指一小段（手感是「拖了十几像素画面才动」）。
     */
    private fun startPanning(x: Float, y: Float) {
        state = State.Panning
        lastX = x
        lastY = y
        val dx = x - twoFingerX
        val dy = y - twoFingerY
        if (dx != 0f || dy != 0f) onPan?.invoke(dx, dy)
    }

    /** 双指平移的增量：中点从上一帧走到这一帧的位移，方向与手指一致。 */
    private fun emitPan(x: Float, y: Float) {
        val dx = x - lastX
        val dy = y - lastY
        lastX = x
        lastY = y
        if (dx != 0f || dy != 0f) onPan?.invoke(dx, dy)
    }

    private fun startZooming(x: Float, y: Float, span: Float) {
        state = State.Zooming
        lastSpan = span
        lastX = x
        lastY = y
        // 把「越过阈值之前」已经发生的间距变化一次性补上：否则画面会在定性那一刻跳一下。
        if (span0 > 0f && span > 0f) onZoom?.invoke(x, y, span / span0)
    }

    /** 捏合过程中的增量倍数；锚点取当前中点，手指移动时缩放中心跟着走。 */
    private fun zoomStep(x: Float, y: Float, span: Float) {
        if (span > 0f && lastSpan > 0f && span != lastSpan) {
            onZoom?.invoke(x, y, span / lastSpan)
            lastSpan = span
        }
        lastX = x
        lastY = y
    }

    private fun distanceFromDown(x: Float, y: Float): Float = hypot(x - downX, y - downY)

    companion object {
        /**
         * 400ms：点击与长按的分界。
         *
         * 比 Android 默认的 500ms 短一点：长按之后还要再移动才开始拖动，
         * 起手多等 100ms 就会被用户读成「按住了却不动」。
         */
        const val DEFAULT_LONG_PRESS_TIMEOUT_MS: Long = 400L

        /** 12dp：小于系统 touchSlop 的常见值（8dp）之上留一点余量，避免手抖被误判成拖动。 */
        const val DEFAULT_TAP_SLOP_DP: Float = 12f

        /**
         * 8dp：相对位移开始上报的阈值（= Android 系统 touchSlop 量级）。
         *
         * 旧口径要等满 [DEFAULT_TAP_SLOP_DP]（12dp，@560dpi≈42px）才发第一条相对位移，
         * 触摸板起手「先不动再跳一格」；降到 8dp（≈28px）后起手更跟手，而轻点/长按的
         * 判定仍用 [DEFAULT_TAP_SLOP_DP]（语义不变）。代价：8–12dp 之间抬手仍是轻点，
         * 但这段已经发出的相对位移不会撤回，远端光标最多先挪约 8dp×增益（取舍见报告）。
         */
        const val DEFAULT_MOVE_START_SLOP_DP: Float = 8f

        /**
         * 24dp：双指平移时两指间距天然有抖动（两根手指不可能完全同步），
         * 取 12dp 会把平移误判成缩放；24dp 约等于一次明确的捏合动作。
         *
         * 这个数只决定「间距进度」的分母：与中点阈值（[DEFAULT_TAP_SLOP_DP]）之比 2:1 是
         * 真机调出来的手感，仲裁按 `|Δspan|/24` vs `|Δmid|/12` 比进度，**不是**比绝对位移
         * （见 [decideTwoFinger]：绝对值比较会让横滑时的间距抖动抢走判定）。
         */
        const val DEFAULT_PINCH_SLOP_DP: Float = 24f

        /** 调用方不提供两指间距时的哨兵值（此时无法判定捏合）。 */
        const val NO_SPAN: Float = -1f

        /** 调用方不提供时间戳时的哨兵值。 */
        const val NO_TIME: Long = Long.MIN_VALUE

        /**
         * 判成捏合需要连续几帧成立（60Hz 下 2 帧 ≈ 33ms，手感上察觉不到）。
         *
         * 为什么是 2：真机实测（`noisy` 注入，±3mm 独立抖动）一帧就定性的旧口径 8 次里
         * 有 7 次被判成缩放；2 帧之后整条瞬态被吃掉，而不动阈值 —— 阈值是真机调出来的，
         * 靠放宽阈值换稳定会把「26dp 间距 + 15dp 中点」那类真实手势重新判错。
         */
        const val ZOOM_CONFIRM_FRAMES: Int = 2

        /** 双击窗口（ms，从上一次抬手算起）：比长按阈值短，避免「按久了也算双击」。 */
        const val DOUBLE_TAP_WINDOW_MS: Long = 300L

        /** 捏合死区（dp）：小于它的间距变化不参与仲裁。 */
        const val DEFAULT_PINCH_DEAD_ZONE_DP: Float = 5f

        const val BUTTON_LEFT: String = "Left"
        const val BUTTON_RIGHT: String = "Right"

        /** 中键（工具栏锁存 / 浮动面板共用同一个 wire 名）。 */
        const val BUTTON_MIDDLE: String = "Middle"
    }
}
