package com.nycdesk.app.input

import kotlin.math.abs
import kotlin.math.hypot
import kotlin.math.max

/**
 * 触摸手势 → 鼠标语义的纯 Kotlin 判定器。
 *
 * 为什么单独抽出来：手势判定（tap / 长按 / 拖动 / 双指滚动）是纯状态机 + 阈值比较，
 * 摆进 `View.onTouchEvent` 就只能靠真机手点来验证。这里保持**零 android.\* 依赖**，
 * 输入是「像素坐标 + 事件时间戳 + 当前手指数」，输出是语义回调，JVM 单测可直接逐帧驱动。
 *
 * 平面约定：所有坐标都是**本 View 内的像素**，阈值也按像素传入（调用方用 density 把 dp 换算好），
 * 归一化到 0..10000 由上层做——本类不关心协议口径。
 *
 * 手势语义（与桌面鼠标对齐）：
 *   - tap      —— 按下后 [longPressTimeoutMs] 内抬起且位移 < [tapSlopPx] → 左键 down+up（点一下）
 *   - 长按     —— 按下静止超过 [longPressTimeoutMs] → **当场不发任何按键**，只记下「长按已成立」：
 *                 * 之后抬起      → 右键单击（用户认可的「长按 = 右键」）；
 *                 * 之后开始移动  → 补一个左键按下 + 位移流，抬手补左键抬起（拖窗口/拖选/拖文件）。
 *   - 拖动     —— 位移超过 [tapSlopPx] → 持续 Move，**不**带任何按键
 *   - 双指滑动 —— 手指数 ≥ 2 且中点进度先到 1.0 → 平移本端视口（[onPan]）或滚远端页面
 *                 （纵向 [onWheel] / 横向 [onHWheel]，两轴独立成帧），由宿主按「是否放大」
 *                 二选一，见 [twoFingerPansViewport]
 *   - 双指捏合 —— 手指数 = 2 且间距进度先到 1.0 → [onZoom]，**不**发滚轮
 *   - 三指轻触 —— 三指落下后**在阈值内全部抬起、且中点位移没越过 [tapSlopPx]**
 *                 → 中键单击（[BUTTON_MIDDLE] down + up，落点 = 抬起时的三指中点）。
 *   - 三指滑动 —— 手指数 ≥ 3 且中点越过 [tapSlopPx] → **无条件**走滚轮通道
 *                 （[State.ThreeFingerScrolling]），以三指中点为参考，换算是同一套
 *                 「40dp 一格 + 速度自适应 + 单轴优先」，间距变化一律忽略。
 *                 三指没有任何竞争意图（双指要同时表达捏合/滚动/平移），
 *                 所以它不需要仲裁，也不会被仲裁掉。
 *
 * ## 三指为什么要独占一条通道
 *
 * 双指在 1x 下要区分「平行滚」与「捏合缩放」，放大态还要区分「平移视口」——
 * 这三件事的输入几乎一样（两根手指），只能靠进度比去猜意图，猜错一次用户就受挫。
 * 三指没有任何竞争意图，缩放也已经有双击那条无歧义入口，所以三指可以**明确**：
 * 第三根手指一落下就撤销当前双指判定、改走滚轮，直到所有手指抬起。
 * 中途剩两指也**不**重开双指判定（见 [threeFingerLatched]）：同一场手势里换通道
 * 会让画面在手势中途跳变，用户读到的是「手没动，画面自己变了」。
 *
 * ## 三指为什么还多一个「轻触 = 中键」
 *
 * 滚轮只在**位移**上成立，于是「三指点一下」过去什么都没有发生 —— 而中键（3D 视图旋转、
 * 画布拖拽、新标签打开链接）在触屏上刚好缺一个入口。轻触判据与单指 tap 同源：
 * 位移 < [tapSlopPx]、时长 < [longPressTimeoutMs]（不另造阈值）。
 * 越过位移阈值就转滚轮、抬手不再补中键，两条语义由**位移**这一个量唯一分开，
 * 不存在「既要滚又要点」的中间态。
 *
 * **导航模式例外（有意）**：导航模式的总原则是「单指/双指不碰远端」，但三指轻触仍然发中键。
 * 三指在导航模式里既不平移视口也不产生光标语义，它唯一的远端含义就是这条捷径；
 * 用户明确要求它在两种模式下都可用（2026-11-28）。改这条规则前先看
 * `TouchGestureTrackerTest.threeFingerTap_inNavigateMode_stillEmitsMiddle`。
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
 * 双指「平移还是滚页面」由宿主决定（[twoFingerPansViewport]）：放大时画面里有东西可挪，
 * 双指拖动平移视口；1x 时画面完整可见、没有可挪的余量，双指拖动继续滚远端页面——
 * 两者都不丢。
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
 *   否则滚动滚到一半会突然开始缩放。两者同帧到 1.0 时按捏合处理：判错的代价不对称——
 *   误判成滚动会让远端页面翻动（用户得自己滚回来），误判成缩放只是本端画面换了个倍数，
 *   捏回去就恢复。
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
    /** 双指每滑动多少像素兑换一格滚轮；同上，View 会传 dp×density。 */
    private val wheelStepPx: Float = DEFAULT_WHEEL_STEP_DP,
    /** 一格滚轮的协议增量（Windows WHEEL_DELTA）。 */
    private val wheelUnit: Int = DEFAULT_WHEEL_UNIT,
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

    /** 鼠标按键（button 取协议 MouseButton 口径："Left"/"Right"）。 */
    var onButton: ((button: String, x: Float, y: Float, down: Boolean) -> Unit)? = null

    /** 滚轮：delta 为 [wheelUnit] 的整数倍，正值 = 向上滚（内容下移）。 */
    var onWheel: ((delta: Int, x: Float, y: Float) -> Unit)? = null

    /**
     * 横向滚轮（schema_rev 11 的 `session.input.hwheel`）：正值 = 内容右移（与手指同向）。
     *
     * 为什么单开一个回调而不是塞进 [onWheel]：两轴在协议里是**两个字段**，一帧只能表达
     * 一个轴（宿主对「两轴同时非零」按非法帧拒收），所以两轴必须分别成帧。
     */
    var onHWheel: ((delta: Int, x: Float, y: Float) -> Unit)? = null

    /** 本地缩放：factor 是相对上一次的倍数，锚点为双指中点 (x, y)（本 View 像素）。 */
    var onZoom: ((x: Float, y: Float, factor: Float) -> Unit)? = null

    /**
     * 双击（本地缩放）：落点为本 View 像素。宿主据此在 1x ↔ 2x 之间切换。
     *
     * 为什么第二下**照样补发左键**：远端双击（开文件夹、双击标题栏最大化）是常用动作，
     * 不能因为本地多了一个缩放手势就废掉；双击缩放是**额外**效果，不改远端收到的点按语义。
     */
    var onDoubleTap: ((x: Float, y: Float) -> Unit)? = null

    /**
     * 双指平移视口的位移（本 View 像素，**方向与手指一致**）。
     *
     * 交的是手指走了多少而不是视口该走多少：把「手指位移 → 内容位移」的换算收在
     * `RemoteViewport.applyPan` 一处（内容跟手，1:1），两者各反一次向就会「越拖越偏」。
     */
    var onPan: ((dx: Float, dy: Float) -> Unit)? = null

    /** 手势被取消等「需要全释放」的场合回调（对应协议 ReleaseAll）。 */
    var onRelease: (() -> Unit)? = null

    /**
     * 定性结果的回调（诊断用）：把「这一下被判成什么」连同两个进度交出去。
     *
     * 为什么不能靠 [onWheel]/[onZoom] 推断：那两者只在**真发帧**时响，而用户抱怨的形态
     * 恰恰是「判成了缩放或平移，所以一个滚轮包都没有」。只有定性那一刻的回调能照出这一层。
     */
    var onDecide: ((verdict: GestureVerdict, pinchProgress: Float, scrollProgress: Float) -> Unit)? = null

    private enum class State {
        /** 无手指。 */
        Idle,
        /** 单指按下，尚未定性（可能变 tap / 长按 / 拖动）。 */
        Pending,
        /** 已确认拖动：后续 Move 全部转发。 */
        Dragging,
        /** 双指已落下，尚未定性（缩放、平移还是滚动）。 */
        TwoFingerPending,
        /** 已确认双指滚动：后续竖直位移换算滚轮，不再发 Move。 */
        Scrolling,
        /** 已确认双指平移：后续中点位移交给 [onPan]，不发滚轮。 */
        Panning,
        /** 已确认捏合缩放：后续间距变化换算缩放，不再发滚轮。 */
        Zooming,
        /** 双击成立（本地缩放）：抬手前继续上下拖 = 连续缩放，不产生任何光标/按键语义。 */
        DoubleTapZoom,
        /**
         * 三指落下但还没越过启动阈值：可能是轻触（中键单击），也可能是滚轮。
         *
         * 与 [ThreeFingerScrolling] 分成两态，是「三指轻触 = 中键」与「三指拖动 = 滚轮」
         * 共存的唯一办法：轻触必须是抬手时才成立的结论，而一旦先发过滚轮就不能再补中键。
         * 越阈值的**那一帧**把阈值之前的位移一次性补进滚动累积，手感与改造前逐帧等价。
         */
        ThreeFingerPending,
        /** 三指滚轮：中点位移换算 wheel/hwheel，不看间距、不参与任何仲裁。 */
        ThreeFingerScrolling,
        /** 导航模式下的单指平移：位移交给 [onPan]，不发任何鼠标事件。 */
        SingleFingerPan,
    }

    private var state = State.Idle
    private var downX = 0f
    private var downY = 0f
    private var downTimeMs = 0L
    private var lastX = 0f
    private var lastY = 0f

    /**
     * 长按已成立，但**还没发出任何按键**：等抬手（右键单击）或等移动（左键拖动）。
     *
     * 这是「按住即拖」与「长按 = 右键」共存的唯一办法：按键必须在分支确定之后才发，
     * 否则先发的那个按键会把另一条路堵死。
     */
    private var longPressArmed = false

    /** 拖动期间是否由本手势按着左键（长按后移动进来的拖动）。抬手/取消时要补 up。 */
    private var leftButtonHeld = false

    /**
     * 交互模式（鼠标 / 导航）：决定单指与双指的落点语义，见 [ModeRouting]。
     *
     * 判定器仍然是纯 Kotlin：它只知道「现在是什么模式」，不知道 `RemoteViewport`
     * 或界面的存在。持久化与切换由宿主负责，模式变化改这一个字段即可。
     */
    var mode: InteractionMode = InteractionMode.MOUSE
        set(value) {
            if (field == value) return
            field = value
            // 切模式等于换语义：进行中的判定必须作废，否则「刚切过去的那一下」会用旧模式解释。
            cancel()
        }

    /** 滚轮灵敏度（0.5–3.0，1.0 = 原始手感）：位移先乘它再换算格数，惯性跟着一起缩放。 */
    var wheelSensitivity: Float = DEFAULT_WHEEL_SENSITIVITY
        set(value) {
            field = value.coerceIn(MIN_WHEEL_SENSITIVITY, MAX_WHEEL_SENSITIVITY)
        }

    /**
     * 双指拖动在这一模式下是平移本端视口（导航）还是滚远端页面（鼠标）。
     *
     * 只读派生值：模式是唯一真相。宿主另外同步一个布尔必然会在某一帧与模式不一致，
     * 而这一路的后果正是用户抱怨的「双指划了却不滚」。
     */
    val twoFingerPansViewport: Boolean get() = ModeRouting.twoFingerPansViewport(mode)

    /** 双指竖向位移累积（像素，>0 表示手指向下）。 */
    private var wheelAccumPx = 0f

    /** 双指横向位移累积（像素，>0 表示手指向右）。两轴各记各的，互不吞并。 */
    private var hWheelAccumPx = 0f

    /** 双指落下时的中点与间距，用于判定「捏合」还是「平移」。 */
    private var twoFingerX = 0f
    private var twoFingerY = 0f
    private var span0 = NO_SPAN

    /** 最近一帧看到的间距与手指数：诊断叠加层要显示「此刻」的两个进度，只能从这里取。 */
    private var lastSpanSeen = NO_SPAN
    private var lastPointers = 0

    /** 本次手势已发出的格数（诊断与验收统计用，不参与任何判定）。 */
    private var wheelNotchCount = 0
    private var hWheelNotchCount = 0

    /** 上一帧双指移动的时间戳，用来算瞬时速度（[NO_TIME] = 调用方没给时间）。 */
    private var lastMoveTimeMs = NO_TIME

    /** 上一帧的滚动速度（px/s，屏幕坐标系）：抬手时用它决定要不要接着走惯性。 */
    private var scrollVelocityX = 0f
    private var scrollVelocityY = 0f

    /** 惯性：起点时间（[NO_TIME] = 没有惯性）、抬手速度、走哪条轴与方向、已发格数。 */
    private var inertiaStartMs = NO_TIME
    private var inertiaSpeedDpPerSec = 0f
    private var inertiaHorizontal = false
    private var inertiaSign = 1
    private var inertiaEmitted = 0

    /** 判定为滚动的时间点与「是否已经改判过一次」：仅服务 [RE_ARBITRATION_WINDOW_MS] 窗口。 */
    private var scrollDecidedAtMs = NO_TIME
    private var reArbitrated = false

    /**
     * 滚动过程中「中点进度」达到过的最大值（单调不减）。
     *
     * 改判窗口拿它比，而不是拿当前净位移：净位移会随着用户**往回划**而缩小，
     * 于是「先往下划 200px、再往回划 150px」会让滚动侧看起来只走了 50px，
     * 间距一点点抖动（0.8 的进度）就够 2 倍 → 一次正常的反向滚动会被改判成缩放。
     */
    private var scrollProgressPeak = 0f

    /** 滚动阶段累计的两轴位移：方向锁定按它判（见 [accumulateWheel]）。 */
    private var scrollTotalDx = 0f
    private var scrollTotalDy = 0f

    /**
     * 本场手势锁定的轴（null = 还没越过启动阈值）。
     *
     * 锁定一次到手势结束：每帧重算会让「斜着划一半」突然改轴，而手在运动中本来就会轻微转向。
     */
    private var lockedAxis: WheelFeel.Axis? = null

    /** 上一次 tap 的时间与落点：下一次按下若在窗口内且落在同一处，就是双击。 */
    private var lastTapTimeMs = NO_TIME
    private var lastTapX = 0f
    private var lastTapY = 0f

    /**
     * 本场手势里出现过三指（闩锁到所有手指抬起）。
     *
     * 为什么需要它：三指抬起一根变回两指时，若重新开始双指判定，同一场手势里就会
     * 从「滚轮」切到「缩放/平移」—— 手指什么都没变，画面却跳了。闩锁让三指手势
     * 只有一种结束方式：全部抬起。
     */
    private var threeFingerLatched = false

    /** 三指落下的中点（像素）与时刻：轻触判据的两个参照（位移起点、时长起点）。 */
    private var threeFingerX = 0f
    private var threeFingerY = 0f
    private var threeFingerDownTimeMs = NO_TIME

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
                onButton?.invoke(BUTTON_LEFT, lastX, lastY, false)
                leftButtonHeld = false
            }
        }

    /** 当前手指数（宿主用来判断「现在是不是单指在移动光标」，如边缘自动平移）。 */
    val pointerCount: Int get() = lastPointers

    /**
     * 上一次手势的定性结果：抬手之后仍然保留，直到下一次按下。
     *
     * 验收要看的是「这一下判成了什么」，而判定完成时手指通常还按着；等抬手再读，
     * 状态机已经回到 Idle。没有这个字段，就只能靠 onWheel 反推（判成缩放时它一声不响）。
     */
    private var lastVerdict = GestureVerdict.IDLE

    /** 上一次上报给 [onZoom] 时的两指间距，用于算增量倍数。 */
    private var lastSpan = NO_SPAN

    /**
     * 连续支持「捏合」的帧数：一帧尖峰不算数，见 [decideTwoFinger]。
     *
     * 只给捏合加这道闸、不给滚动加，是因为两者判错的代价不对称，而且**后果的性质不同**：
     * 判错一次滚动只是多滚一格（用户往回滚一下就好，动作看得见）；判错一次缩放会先把本端画面
     * 换个倍数，再通过 [twoFingerPansViewport] 把之后**所有**双指拖动的路由改成平移视口 ——
     * 1x 画面上没有可挪的余量，于是「翻了倍之后双指怎么划都不动了」，而且没有任何提示。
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
     *             第二根手指落下即进滚动（只有不喂 span 的调用方会走到；生产路径始终提供）。
     */
    fun down(x: Float, y: Float, timeMs: Long, pointers: Int = 1, span: Float = NO_SPAN) {
        lastPointers = pointers
        wheelNotchCount = 0
        hWheelNotchCount = 0
        lastSpanSeen = span
        lastMoveTimeMs = timeMs
        // 抬手后再次触摸必须立刻停住惯性：用户的手已经在画面上了，内容还在走会「抢」不动。
        stopInertia()
        reArbitrated = false
        scrollDecidedAtMs = NO_TIME
        scrollProgressPeak = 0f
        scrollTotalDx = 0f
        scrollTotalDy = 0f
        if (pointers >= 2) {
            // 第二根手指落下：立刻作废单指阶段的意图像（未发的 tap/长按都不再补发）。
            lastTapTimeMs = NO_TIME
            if (pointers >= 3 || threeFingerLatched) {
                // 三指（或三指手势中途又落下一根）：先进「未定性」，等位移回答是轻触还是滚轮。
                threeFingerLatched = true
                enterThreeFingerPending(x, y, timeMs)
            } else {
                enterTwoFinger(x, y, span)
            }
            return
        }
        // 双击：与上一 tap 同处（阈值沿用 tapSlop）且时间在窗口内 → 本地缩放。
        val tooFar = hypot(x - lastTapX, y - lastTapY) >= tapSlopPx
        if (lastTapTimeMs != NO_TIME && timeMs != NO_TIME && !tooFar &&
            timeMs - lastTapTimeMs in 1..DOUBLE_TAP_WINDOW_MS
        ) {
            lastTapTimeMs = NO_TIME
            downX = x.coerceAtLeast(0f)
            downY = y.coerceAtLeast(0f)
            downTimeMs = timeMs
            lastX = downX
            lastY = downY
            longPressArmed = false
            leftButtonHeld = false
            state = State.DoubleTapZoom
            // 导航模式连光标都不挪：它的单指没有任何远端语义，只有本地缩放。
            if (ModeRouting.singleFingerEmitsPointer(mode)) onTrack?.invoke(downX, downY)
            if (ModeRouting.doubleTapZooms(mode)) onDoubleTap?.invoke(downX, downY)
            return
        }
        lastTapTimeMs = NO_TIME
        state = State.Pending
        downX = x.coerceAtLeast(0f)
        downY = y.coerceAtLeast(0f)
        downTimeMs = timeMs
        lastX = downX
        lastY = downY
        longPressArmed = false
        leftButtonHeld = false
        wheelAccumPx = 0f
        hWheelAccumPx = 0f
        span0 = NO_SPAN
        lastSpan = NO_SPAN
        // 导航模式：单指按下即进平移，不挪远端光标、不发任何键（避免误点远端）。
        if (ModeRouting.singleFingerPansViewport(mode)) {
            state = State.SingleFingerPan
            return
        }
        // 手指一落下就把位置交出去：绝对语义下「手指落在哪，光标就该在哪」。
        // 这一步同时保证了随后的 tap / 长按右键落在指尖处（按键帧本身不移动光标）。
        onTrack?.invoke(downX, downY)
    }

    /**
     * 手指移动。pointers 为当前手指数；双指时 x/y 为两指中点、span 为两指间距。
     *
     * [timeMs] 是事件时间戳（与 [down]/[up] 同一时钟）。不提供的调用方拿不到「瞬时速度」，
     * 速度相关的换算一律按慢速处理（见 [WheelFeel]）——**不猜**时间，也让老夹具的断言保持不变。
     */
    fun move(x: Float, y: Float, pointers: Int = 1, span: Float = NO_SPAN, timeMs: Long = NO_TIME) {
        lastPointers = pointers
        // 三指通道与它的闩锁排在最前：出现过三指的手势里，剩两指/一指的移动一律不上报，
        // 既不重新判定，也不退化成光标移动（手指还按在屏幕上，光标不该跟着跑）。
        if (pointers >= 3 || threeFingerLatched) {
            if (pointers >= 3) {
                when (state) {
                    State.ThreeFingerPending -> {
                        // 位置照常更新：轻触的落点要用「抬起时的中点」，没越过阈值时它也得跟着手指走
                        // （否则指下抖了 5px、中键却点在起手那一点）。
                        lastX = x
                        lastY = y
                        // 未越过启动阈值：还可能是「三指轻触」，一个滚轮格都不发。
                        if (hypot(x - threeFingerX, y - threeFingerY) < tapSlopPx) return
                        // 越过阈值 → 定性为滚轮，并把位移起点退回三指落点：阈值之前那一段也要
                        // 计入累积，否则三指滚轮会凭空少掉最多一个启动阈值的行程
                        // （改造前是逐帧从落点开始累积的，手感必须保持逐帧等价）。
                        startThreeFingerScroll()
                        lastX = threeFingerX
                        lastY = threeFingerY
                        accumulateWheel(x, y, NO_SPAN, timeMs, frameDeltaMs(timeMs))
                    }
                    State.ThreeFingerScrolling ->
                        accumulateWheel(x, y, NO_SPAN, timeMs, frameDeltaMs(timeMs))
                    // 其它状态（双指中途落第三根、或三指手势中途又落一根）：重新起一段未定性。
                    else -> enterThreeFingerPending(x, y, timeMs)
                }
            }
            return
        }
        if (pointers >= 2) {
            lastSpanSeen = span
            // 瞬时速度 = 这一帧的位移 / 这一帧的时间。判定器不猜时间：没给时间就按慢速算。
            val dtMs = frameDeltaMs(timeMs)
            when (state) {
                // 注意：这里不能先写 lastX/lastY，accumulateWheel 要靠「上一次的位置」算本次增量。
                State.Scrolling -> accumulateWheel(x, y, span, timeMs, dtMs)
                State.Panning -> emitPan(x, y)
                State.Zooming -> zoomStep(x, y, span)
                State.TwoFingerPending -> decideTwoFinger(x, y, span, timeMs)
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
            State.SingleFingerPan -> {
                // 导航模式：单指拖动 = 平移视口，1:1 跟手（与双指平移走同一个宿主入口）。
                if (x != beforeX || y != beforeY) onPan?.invoke(x - beforeX, y - beforeY)
            }
            State.Pending -> {
                if (longPressArmed) {
                    // 长按已成立、手指开始移动 = 按住拖（拖窗口/拖选/拖文件）。
                    // 左键在越过 slop 的那一帧补按下：阈值之内仍可能是「长按后手抖一下」，
                    // 那时按死左键会把随后的右键单击变成「左键点一下」。
                    if (distanceFromDown(x, y) < tapSlopPx) return
                    state = State.Dragging
                    longPressArmed = false
                    leftButtonHeld = true
                    onButton?.invoke(BUTTON_LEFT, downX, downY, true)
                    // 位置帧先补到当前点再发位移：绝对语义下拖动就是「位置流 + 左键按着」，
                    // 少了这一帧，从按下到越过阈值的那一段位移在绝对语义里就丢了。
                    onTrack?.invoke(x, y)
                    emitMove(downX, downY, x, y)
                    return
                }
                // 位置先于定性上报：绝对语义下光标从第一像素起就要跟手。
                onTrack?.invoke(x, y)
                if (distanceFromDown(x, y) >= tapSlopPx) {
                    // 越过阈值：定性为拖动，并把「从落点到当前点」这一整段位移补发一次，
                    // 避免第一段位移丢失（否则起步会少走十几像素，手感发钝）。
                    state = State.Dragging
                    emitMove(downX, downY, x, y)
                }
                // 未越过阈值时故意不发相对位移：否则轻点时远端光标会先抖一下。
                // （绝对定位不受影响 —— 那是 onTrack 的事，位置本来就该跟着手指走。）
            }
            State.Dragging -> {
                onTrack?.invoke(x, y)
                emitMove(beforeX, beforeY, x, y)
            }
            State.DoubleTapZoom -> {
                // 双击之后**不抬手**继续上下拖 = 连续缩放：向上放大、向下缩小。
                // 越过 tapSlop 才开始（否则双击时那一点手抖会让画面跳一下倍数）。
                if (abs(y - downY) >= tapSlopPx) {
                    onZoom?.invoke(downX, downY, ZoomFeel.factorForDrag(y - beforeY, pxPerDp()))
                }
            }
            // Scrolling/Panning/Zooming 期间剩下一根手指的移动忽略：双指手势还没结束。
            else -> Unit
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
        if (state == State.ThreeFingerPending) {
            // 未定性就抬手：这是「三指轻触」，抬手那一刻才成立（见 [finishThreeFingerPending]）。
            // 中途抬一根（pointers > 0）不算结束，继续等最后那根手指。
            if (pointers == 0) finishThreeFingerPending(timeMs)
            return
        }
        if (state == State.ThreeFingerScrolling || threeFingerLatched) {
            // 三指手势只有一种结束方式：所有手指抬起（中途剩两指不重新判定，见 threeFingerLatched）。
            if (pointers == 0) {
                state = State.Idle
                threeFingerLatched = false
                wheelAccumPx = 0f
                hWheelAccumPx = 0f
            }
            return
        }
        if (state == State.Scrolling || state == State.Zooming || state == State.Panning) {
            if (pointers == 0) {
                // 只有滚远端页面这一路有惯性：缩放/平移是本端几何，抬手就该停住。
                if (state == State.Scrolling) startInertia(timeMs)
                state = State.Idle
                lockedAxis = null
                wheelAccumPx = 0f
                hWheelAccumPx = 0f
            }
            return
        }
        if (state == State.TwoFingerPending) {
            // 还没定性就抬手：这条手势一个包都没发过，直接作废。
            if (pointers == 0) state = State.Idle
            return
        }
        if (state == State.DoubleTapZoom) {
            // 没拖动就抬手 = 这一下仍然是「点一下」：远端双击语义不许被本地缩放吃掉。
            // 导航模式例外：它的单指不碰远端，双击只做本地缩放。
            if (ModeRouting.doubleTapClicksRemote(mode) && distanceFromDown(x, y) < tapSlopPx) {
                onButton?.invoke(BUTTON_LEFT, downX, downY, true)
                onButton?.invoke(BUTTON_LEFT, downX, downY, false)
            }
            state = State.Idle
            return
        }
        if (state == State.Dragging) {
            // 拖动结束：只有「长按后移动」进来的拖动按着左键，补 up；普通拖动本来就没按键。
            if (leftButtonHeld) {
                onButton?.invoke(BUTTON_LEFT, x, y, false)
                leftButtonHeld = false
            }
            state = State.Idle
            return
        }
        if (state == State.SingleFingerPan) {
            // 导航模式：单指不产生任何鼠标语义，只记下这一下用于双击配对。
            if (distanceFromDown(x, y) < tapSlopPx && timeMs != NO_TIME &&
                timeMs - downTimeMs < longPressTimeoutMs
            ) {
                lastTapTimeMs = timeMs
                lastTapX = downX
                lastTapY = downY
            }
            state = State.Idle
            return
        }
        if (state != State.Pending) return

        if (longPressArmed) {
            // 停住之后抬手 = 右键单击。位置帧已经停在按下的那一点（停住期间不上报位置），
            // 所以右键落在用户指的地方。
            longPressArmed = false
            onButton?.invoke(BUTTON_RIGHT, downX, downY, true)
            onButton?.invoke(BUTTON_RIGHT, downX, downY, false)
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
            onButton?.invoke(BUTTON_LEFT, downX, downY, true)
            onButton?.invoke(BUTTON_LEFT, downX, downY, false)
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
            onButton?.invoke(BUTTON_RIGHT, downX, downY, true)
            onButton?.invoke(BUTTON_RIGHT, downX, downY, false)
        }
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
        stopInertia()
        reArbitrated = false
        scrollDecidedAtMs = NO_TIME
        lastMoveTimeMs = NO_TIME
        val hadLeftDown = leftButtonHeld
        if (hadLeftDown) {
            onButton?.invoke(BUTTON_LEFT, lastX, lastY, false)
        }
        leftButtonHeld = false
        longPressArmed = false
        state = State.Idle
        threeFingerLatched = false
        // 取消不许补中键（[finishThreeFingerPending] 是唯一出口，这里直接作废）。
        threeFingerDownTimeMs = NO_TIME
        lockedAxis = null
        // 手指数也要清：宿主拿它判断「还是不是单指在移光标」（边缘自动平移），
        // 取消之后还报 1 会让边缘跟随继续推画面。
        lastPointers = 0
        // 上一次的定性也清：切模式/取消之后诊断层还挂着「平移」，会让人以为刚才那一下判成了平移。
        lastVerdict = GestureVerdict.IDLE
        wheelAccumPx = 0f
        hWheelAccumPx = 0f
        span0 = NO_SPAN
        lastSpan = NO_SPAN
        if (hadLeftDown) onRelease?.invoke()
    }

    /**
     * 进入双指手势（未定性）。
     *
     * 这里**不再**上报位置：双指落下是缩放/平移/滚动的开始，不是「想把光标挪到这里」。
     * 旧实现在这里发了一次坐标（占的是 [onMove] 的位移位），于是每次双指滚动都会先把
     * 光标按手指坐标飞出去一段 —— 用户看到的是「一碰画面光标乱跳」。
     */
    private fun enterTwoFinger(x: Float, y: Float, span: Float) {
        // 兜底：单指阶段已经把左键按下（长按后移动 → 拖动），转双指前必须先补 Left up，
        // 否则左键会一直粘在远端（表现为远端一直处于「按住」状态，点什么都变成拖）。
        if (leftButtonHeld) {
            onButton?.invoke(BUTTON_LEFT, downX, downY, false)
            leftButtonHeld = false
        }
        longPressArmed = false
        twoFingerX = x
        twoFingerY = y
        span0 = span
        lastSpan = span
        lastSpanSeen = span
        pinchStreak = 0
        lockedAxis = null
        // 不提供 span 的调用方无法判定捏合，直接进滚动（与改造前口径一致）。
        state = if (span >= 0f) State.TwoFingerPending else State.Scrolling
        wheelAccumPx = 0f
        lastX = x
        lastY = y
    }

    /**
     * 进入三指「未定性」：以三指中点为参考，清掉所有待定性意图。
     *
     * 与 [enterTwoFinger] 一样要先把可能按着的左键放掉（单指拖动中落下第三根手指的情形），
     * 否则左键会粘在远端。这里**不发**位置帧：三指手势的意图是滚或中键单击，
     * 都不是「把光标挪到这儿」。
     *
     * 三个参照量在这里一次定下：中点（位移起点）、时刻（时长起点）、以及「三指已出现」的闩锁。
     * 之后由 [move] 用位移、[up] 用时长把这一场手势收敛到唯一结局。
     */
    private fun enterThreeFingerPending(x: Float, y: Float, timeMs: Long) {
        if (leftButtonHeld) {
            onButton?.invoke(BUTTON_LEFT, downX, downY, false)
            leftButtonHeld = false
        }
        longPressArmed = false
        lastTapTimeMs = NO_TIME
        state = State.ThreeFingerPending
        threeFingerX = x
        threeFingerY = y
        threeFingerDownTimeMs = timeMs
        wheelAccumPx = 0f
        hWheelAccumPx = 0f
        // 单轴优先的统计按「这一场三指手势」重新起算：双指阶段的余量不该带过来。
        scrollTotalDx = 0f
        scrollTotalDy = 0f
        scrollProgressPeak = 0f
        lockedAxis = null
        lastX = x
        lastY = y
    }

    /**
     * 未定性的三指抬手了：在时长之内就是中键单击，否则（按住太久）什么都不发。
     *
     * 位移判据已经由 [move] 承担（越过阈值的当场就转成滚轮了），所以到这里只剩时长。
     * 没有时间戳的调用方拿不到时长 —— 与单指 tap 同一个口径：按「够快」处理，
     * 不猜时间，也不让老夹具（不给时间戳）的断言漂移。
     *
     * 位置用 [lastX]/[lastY]（三指中点的最新一次上报），**不是** up 事件里那根手指的坐标：
     * 三指手势的位置输入本来就只有中点这一个量。
     */
    private fun finishThreeFingerPending(timeMs: Long) {
        val elapsed = if (timeMs == NO_TIME || threeFingerDownTimeMs == NO_TIME) {
            0L
        } else {
            timeMs - threeFingerDownTimeMs
        }
        val quick = elapsed < longPressTimeoutMs
        state = State.Idle
        threeFingerLatched = false
        threeFingerDownTimeMs = NO_TIME
        wheelAccumPx = 0f
        hWheelAccumPx = 0f
        if (!quick) return
        // 三指轻触 = 中键单击。**两模式都发**（导航模式的唯一例外，见类注释）。
        onButton?.invoke(BUTTON_MIDDLE, lastX, lastY, true)
        onButton?.invoke(BUTTON_MIDDLE, lastX, lastY, false)
    }

    /**
     * 越过启动阈值：未定性 → 三指滚轮。
     *
     * 刻意**不**把 lastX/lastY 重置到当前点：越阈值那一帧由调用方紧接着补一次
     * [accumulateWheel]，阈值之前的位移要一起计入累积（手感与逐帧累积等价）。
     */
    private fun startThreeFingerScroll() {
        state = State.ThreeFingerScrolling
        wheelAccumPx = 0f
        hWheelAccumPx = 0f
        scrollTotalDx = 0f
        scrollTotalDy = 0f
        scrollProgressPeak = 0f
        lockedAxis = null
        scrollDecidedAtMs = NO_TIME
        reArbitrated = false
    }

    /**
     * 双指手势定性：**归一化进度**先到 1.0 的一方说了算，定性后锁死到抬手。
     *
     * 两个进度各按自己的阈值量：
     *   * `pinchProgress  = |span - span0| / pinchSlopPx`（24dp）
     *   * `scrollProgress = max(|Δmx|, |Δmy|) / tapSlopPx`（12dp）
     *
     * 为什么不能比绝对位移：两指间距的抖动与中点位移**量纲不可比**。旧判据是
     * 「间距越过 24dp 且不小于中点位移」，而双指横滑时手掌自然张开就能把间距带到 20~30dp，
     * 一次正常横滑很容易先满足「26 ≥ 15」被锁成缩放 —— 用户看到的就是「滚轮很难触发」。
     * 换成进度比之后，同样的 26dp 间距只值 1.08，而 15dp 中点已经是 1.25，滚动赢。
     *
     * 两轴取 [max] 而不是合成位移：横向进度必须能独立把「滚」推到 1.0，
     * 否则横向划动只能靠纵向抖动帮忙（而这正是要修的症状）；取 max 也让两个进度
     * 落在同一条轴上比较，不会被斜向抖动放大。
     *
     * 同帧同时到 1.0 时判捏合（见类注释的「代价不对称」：误判成滚动会翻远端页面，
     * 误判成缩放捏回去就恢复）。中点位移越阈值之后走哪条路由（平移视口 / 滚页面）
     * 看 [twoFingerPansViewport]。
     */
    private fun decideTwoFinger(x: Float, y: Float, span: Float, timeMs: Long) {
        val pinchProgress = pinchProgressAt(span)
        val scrollProgress = scrollProgressAt(x, y)
        // 捏合要**连续 [ZOOM_CONFIRM_FRAMES] 帧**都满足才定性：第二根手指落地那几帧，
        // 两指间距会因为按下去的手感跳一下（真机实测 ±3mm 抖动/沉降时 8 次里有 7 次
        // 在头一帧就被判成缩放），而这一次误判的后果是之后整场会话双指都滚不动。
        // 滚动不加这道闸：它判错了只是多滚一格，代价与收益不成比例。
        val pinchPending = pinchProgress >= 1f && pinchProgress >= scrollProgress
        pinchStreak = if (pinchPending) pinchStreak + 1 else 0
        when {
            pinchStreak >= ZOOM_CONFIRM_FRAMES -> {
                startZooming(x, y, span)
                lastVerdict = GestureVerdict.ZOOM
                onDecide?.invoke(GestureVerdict.ZOOM, pinchProgress, scrollProgress)
            }
            // 捏合正在等第二帧时**不许**判滚动：同帧都到 1.0 按旧约定归捏合，
            // 少了这一句，等确认的那一帧就会被滚动抢走，真捏合永远轮不到。
            pinchPending -> Unit
            scrollProgress >= 1f -> {
                if (twoFingerPansViewport) startPanning(x, y) else startScrolling(x, y, timeMs)
                lastVerdict = if (twoFingerPansViewport) GestureVerdict.PAN else GestureVerdict.SCROLL
                onDecide?.invoke(lastVerdict, pinchProgress, scrollProgress)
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
    private fun scrollProgressAt(x: Float, y: Float): Float =
        if (tapSlopPx > 0f) max(abs(x - twoFingerX), abs(y - twoFingerY)) / tapSlopPx else 0f

    /**
     * 判定现场快照：诊断叠加层与日志共用。
     *
     * 进度只在双指态下有意义（单指态里 [twoFingerX]/[twoFingerY] 还是上一轮的值，
     * 拿它算出来的数会让人以为「单指也在划」）。
     */
    fun diag(): GestureDiag {
        val twoFinger = state == State.TwoFingerPending || state == State.Scrolling ||
            state == State.Panning || state == State.Zooming
        return GestureDiag(
            channel = channelOf(),
            pointers = lastPointers,
            // 抬手之后 state 回到 Idle，但「这一下判成了什么」正是要看的东西。
            verdict = if (state == State.Idle) lastVerdict else verdictOf(),
            pinchProgress = if (twoFinger) pinchProgressAt(lastSpanSeen) else 0f,
            scrollProgress = if (twoFinger) scrollProgressAt(lastX, lastY) else 0f,
            wheelNotches = wheelNotchCount,
            hWheelNotches = hWheelNotchCount,
        )
    }

    /**
     * 当前手势走的是哪条通道：三指闩锁期内一律报三指（否则「剩两指」看起来像在走双指判定）。
     */
    private fun channelOf(): GestureChannel = when {
        threeFingerLatched || state == State.ThreeFingerScrolling ||
            state == State.ThreeFingerPending -> GestureChannel.THREE
        lastPointers >= 2 -> GestureChannel.TWO
        lastPointers == 1 -> GestureChannel.SINGLE
        else -> GestureChannel.NONE
    }

    private fun verdictOf(): GestureVerdict = when (state) {
        State.Idle -> GestureVerdict.IDLE
        State.Pending, State.Dragging -> GestureVerdict.SINGLE
        State.TwoFingerPending -> GestureVerdict.UNDECIDED
        State.Scrolling -> GestureVerdict.SCROLL
        State.Panning -> GestureVerdict.PAN
        State.Zooming, State.DoubleTapZoom -> GestureVerdict.ZOOM
        // 未定性的三指：可能是轻触也可能是滚轮，还没到能说的时候。
        State.ThreeFingerPending -> GestureVerdict.UNDECIDED
        State.ThreeFingerScrolling -> GestureVerdict.SCROLL
        State.SingleFingerPan -> GestureVerdict.PAN
    }

    /** 进入滚动：从这里开始累积滚轮，中点已在此前定位过，不再补发 Move。 */
    private fun startScrolling(x: Float, y: Float, timeMs: Long) {
        state = State.Scrolling
        wheelAccumPx = 0f
        hWheelAccumPx = 0f
        lastX = x
        lastY = y
        // 重新仲裁窗口的起点：只有调用方给了真实时间戳才有窗口（没有时间就不许改判）。
        scrollDecidedAtMs = timeMs
        reArbitrated = false
        scrollProgressPeak = scrollProgressAt(x, y)
        scrollTotalDx = 0f
        scrollTotalDy = 0f
        lockedAxis = null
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

    /**
     * 双指位移按轴累积换算滚轮（纵向 [onWheel] / 横向 [onHWheel]），并处理两件手感问题：
     *
     * 1. **速度自适应**：每帧按瞬时速度把步长在 40dp（慢）与 10dp（快）之间缩（见 [WheelFeel]）。
     *    慢速微调一格仍是 40dp，快速一划一屏只划几厘米。
     * 2. **单轴优先**：横向位移明显大于纵向时只发 hwheel，纵向明显大时只发 wheel；
     *    只有真正的斜划（两轴比值 < 1.5）才两轴都发。远端 Chrome 会把两轴的滚轮都吃下去，
     *    15% 的交叉污染就足以让画面斜着飘。
     *
     * 方向约定只有一句话：**内容跟着手指走**。
     *   * 纵向：手指向下 = 内容下移 = Windows 的**正** WHEEL_DELTA（Win32 正 delta = 向上滚，
     *     表现是内容下移），所以 `+dy → +delta`；
     *   * 横向：手指向右 = 内容右移 = **正** hwheel（schema_rev 11 的定义，与纵向同口径）。
     *     Windows 的 MOUSEEVENTF_HWHEEL 正值是「向右滚」= 内容**左**移，那一次取反在平台层
     *     （native/win_media/wheel_axis.hpp）做，本类不做——两处各反一次就会正过来，
     *     表现是「怎么拖都不动」。
     *
     * 两轴独立累积、独立成帧：协议里 wheel 与 hwheel 是两个字段，一帧只能表达一个轴。
     * 斜向拖动时两轴各走各的格数，不会互相吞并。
     */
    private fun accumulateWheel(x: Float, y: Float, span: Float, timeMs: Long, dtMs: Long) {
        // 灵敏度乘在**位移**上（等价于 `WheelDelta = TouchDelta × Sensitivity`）：
        // 乘在格数上会让余量按倍率跳变，慢速微调时出现「差一点点就是一格」的粘滞。
        val sensitivity = wheelSensitivity
        val dx = (x - lastX) * sensitivity
        val dy = (y - lastY) * sensitivity
        lastX = x
        lastY = y
        if (dtMs > 0L) {
            // 只在这一帧有时间差时才更新末速度：抬手惯性用的就是最后一次真实采样。
            scrollVelocityX = dx * 1000f / dtMs
            scrollVelocityY = dy * 1000f / dtMs
        }
        // 速度决定这一帧的步长（慢则 40dp 一格，快则细到 10dp），见 [WheelFeel.stepMultiplier]。
        val speedPxPerSec = if (dtMs > 0L) hypot(dx, dy) * 1000f / dtMs else 0f
        val step = wheelStepPx * WheelFeel.stepMultiplier(speedPxPerSec, wheelStepPx)
        if (step <= 0f) return
        scrollProgressPeak = max(scrollProgressPeak, scrollProgressAt(x, y))
        // 判定为滚动之后的短窗口内允许改判一次缩放（「先划一下发现不对、改成捏」）。
        // 三指通道不参与任何仲裁：间距明确不是它的输入（见类注释）。
        if (state != State.ThreeFingerScrolling && canReArbitrate(span, timeMs)) {
            reArbitrated = true
            wheelAccumPx = 0f
            hWheelAccumPx = 0f
            startZooming(x, y, span)
            lastVerdict = GestureVerdict.ZOOM
            onDecide?.invoke(GestureVerdict.ZOOM, pinchProgressAt(span), scrollProgressAt(x, y))
            return
        }
        // 两轴各自的累积量随「哪一轴说了算」增删：被压住的那一轴不攒余量，
        // 否则它会在中途某帧攒够一格突然补发一次横向滚动。
        scrollTotalDx += dx
        scrollTotalDy += dy
        // 方向锁定：越过启动阈值（12dp）才锁，锁一次到手势结束。
        // 阈值之前两轴都还只是落手抖动，按比值压轴会把「落手时横向偏了一点」判成横向，
        // 把真正要滚的那一轴吃掉。
        val axis = lockedAxis ?: if (max(abs(scrollTotalDx), abs(scrollTotalDy)) < tapSlopPx) {
            WheelFeel.Axis.BOTH
        } else {
            WheelFeel.axisOf(scrollTotalDx, scrollTotalDy).also { lockedAxis = it }
        }
        when (axis) {
            WheelFeel.Axis.HORIZONTAL -> {
                hWheelAccumPx += dx
                wheelAccumPx = 0f
            }
            WheelFeel.Axis.VERTICAL -> {
                wheelAccumPx += dy
                hWheelAccumPx = 0f
            }
            WheelFeel.Axis.BOTH -> {
                hWheelAccumPx += dx
                wheelAccumPx += dy
            }
        }
        // 向零截断：不足一格时不动，余量留到下一帧（与纵向同一口径）。
        val hNotches = (hWheelAccumPx / step).toInt()
        if (hNotches != 0) {
            hWheelAccumPx -= hNotches * step
            hWheelNotchCount += abs(hNotches)
            onHWheel?.invoke(hNotches * wheelUnit, lastX, lastY)
        }
        val notches = (wheelAccumPx / step).toInt()
        if (notches != 0) {
            wheelAccumPx -= notches * step
            wheelNotchCount += abs(notches)
            onWheel?.invoke(notches * wheelUnit, lastX, lastY)
        }
    }

    /**
     * 判定为滚动之后的 200ms 内，若间距进度超过中点进度 2 倍，改判为缩放。
     *
     * 为什么允许改判：真机上常见「先划了一下，发现想放大，于是两指分开」——锁定到抬手意味着
     * 他必须先松手再捏，而松手这一下会把已经滚出去的内容留在原地。窗口给 200ms：
     * 超过它还在划，就说明他确实在滚；改判过一次就不再改（来回翻会让画面又滚又缩放）。
     */
    private fun canReArbitrate(span: Float, timeMs: Long): Boolean {
        if (reArbitrated) return false
        if (timeMs == NO_TIME || scrollDecidedAtMs == NO_TIME) return false
        if (timeMs - scrollDecidedAtMs > RE_ARBITRATION_WINDOW_MS) return false
        if (span <= 0f || span0 <= 0f) return false
        // 比「这一划走过的最远处」而不是当前净位移：往回划会让净位移变小，见 [scrollProgressPeak]。
        return pinchProgressAt(span) > scrollProgressPeak * RE_ARBITRATION_PINCH_RATIO
    }

    /**
     * 抬手惯性：末速度够快就按指数衰减继续发格（见 [WheelFeel.inertiaNotches]）。
     *
     * 方向取末速度的**主导轴**：斜着甩不该同时滚两轴（与滚轮的单轴优先同一口径）。
     * 没有时间戳就不发惯性 —— 惯性完全建立在「过了多久」上，猜时间只会发出一串乱格。
     */
    private fun startInertia(timeMs: Long) {
        if (timeMs == NO_TIME) return
        val pxPerDp = wheelStepPx / WheelFeel.SLOW_STEP_DP
        if (pxPerDp <= 0f) return
        val speedDpPerSec = hypot(scrollVelocityX, scrollVelocityY) / pxPerDp
        if (speedDpPerSec < WheelFeel.INERTIA_MIN_SPEED_DP_PER_SEC) return
        inertiaHorizontal = abs(scrollVelocityX) >= abs(scrollVelocityY)
        val component = if (inertiaHorizontal) scrollVelocityX else scrollVelocityY
        if (component == 0f) return
        inertiaSign = if (component > 0f) 1 else -1
        inertiaSpeedDpPerSec = speedDpPerSec
        inertiaStartMs = timeMs
        inertiaEmitted = 0
    }

    /** 惯性是否还在走（宿主据此决定要不要继续按帧驱动 [advanceInertia]）。 */
    val isInertiaActive: Boolean get() = inertiaStartMs != NO_TIME

    /**
     * 推进惯性：把「从甩出到 [timeMs]」应发的累计格数补发出去，返回是否还要继续驱动。
     *
     * 累计口径（而不是「这次该发多少」）让调用方**以任何节奏**轮询都不会多发：
     * 宿主用 postOnAnimation 每帧调一次，掉帧了下次自动补上。
     */
    fun advanceInertia(timeMs: Long): Boolean {
        val startMs = inertiaStartMs
        if (startMs == NO_TIME || timeMs == NO_TIME) return false
        val elapsed = timeMs - startMs
        val target = WheelFeel.inertiaNotches(inertiaSpeedDpPerSec, elapsed)
        val pending = target - inertiaEmitted
        if (pending > 0) {
            inertiaEmitted = target
            val delta = pending * wheelUnit * inertiaSign
            if (inertiaHorizontal) {
                hWheelNotchCount += pending
                onHWheel?.invoke(delta, lastX, lastY)
            } else {
                wheelNotchCount += pending
                onWheel?.invoke(delta, lastX, lastY)
            }
        }
        val done = elapsed >= WheelFeel.INERTIA_MAX_DURATION_MS ||
            target >= WheelFeel.INERTIA_MAX_NOTCHES
        if (done) stopInertia()
        return !done
    }

    /** 取消惯性（再次触摸、手势取消、宿主销毁时）。 */
    fun stopInertia() {
        inertiaStartMs = NO_TIME
        inertiaSpeedDpPerSec = 0f
        inertiaEmitted = 0
    }

    /**
     * 这一帧与上一帧的时间差；调用方没给时间就返回 0（速度按 0 = 慢速处理）。
     *
     * 双指手势期间每帧都要调用一次：它同时负责推进 [lastMoveTimeMs]。
     */
    private fun frameDeltaMs(timeMs: Long): Long {
        val previous = lastMoveTimeMs
        if (timeMs != NO_TIME) lastMoveTimeMs = timeMs
        if (timeMs == NO_TIME || previous == NO_TIME) return 0L
        return (timeMs - previous).coerceAtLeast(0L)
    }

    /**
     * 每个 dp 对应多少像素：由注入的慢速步长反推（生产路径的步长就是 40dp×density）。
     *
     * 判定器不直接吃 density：它只认像素，而「拖动一格滚轮」「拖 250dp 翻一倍」这些
     * 手感参数都是 dp 口径，换算只能由这一处按同一个比例来做，否则两处各算一次必然对不上。
     */
    private fun pxPerDp(): Float = wheelStepPx / WheelFeel.SLOW_STEP_DP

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

        /** 40dp：一次明显滑动约一格滚轮，手感接近触控板双指滚动。 */
        const val DEFAULT_WHEEL_STEP_DP: Float = 40f

        /**
         * 24dp：双指滚动时两指间距天然有抖动（两根手指不可能完全同步），
         * 取 12dp 会把滚动误判成缩放；24dp 约等于一次明确的捏合动作。
         *
         * 这个数只决定「间距进度」的分母：与中点阈值（[DEFAULT_TAP_SLOP_DP]）之比 2:1 是
         * 真机调出来的手感，仲裁按 `|Δspan|/24` vs `|Δmid|/12` 比进度，**不是**比绝对位移
         * （见 [decideTwoFinger]：绝对值比较会让横滑时的间距抖动抢走判定）。
         */
        const val DEFAULT_PINCH_SLOP_DP: Float = 24f

        /** 调用方不提供两指间距时的哨兵值（此时无法判定捏合）。 */
        const val NO_SPAN: Float = -1f

        /** 调用方不提供时间戳时的哨兵值（此时无法算速度/惯性，一律按慢速处理）。 */
        const val NO_TIME: Long = Long.MIN_VALUE

        /**
         * 判成捏合需要连续几帧成立（60Hz 下 2 帧 ≈ 33ms，手感上察觉不到）。
         *
         * 为什么是 2：真机实测（`noisy` 注入，±3mm 独立抖动）一帧就定性的旧口径 8 次里
         * 有 7 次被判成缩放或平移；2 帧之后整条瞬态被吃掉，而不动阈值 —— 阈值是真机调出来的，
         * 靠放宽阈值换稳定会把「26dp 间距 + 15dp 中点」那类真实手势重新判错。
         */
        const val ZOOM_CONFIRM_FRAMES: Int = 2

        /** 判定为滚动之后允许改判缩放的窗口（ms）：见 [canReArbitrate]。 */
        const val RE_ARBITRATION_WINDOW_MS: Long = 200L

        /** 改判要求间距进度至少是中点进度的几倍：单纯「手张开一点」不该翻盘。 */
        const val RE_ARBITRATION_PINCH_RATIO: Float = 2f

        /** 双击窗口（ms，从上一次抬手算起）：比长按阈值短，避免「按久了也算双击」。 */
        const val DOUBLE_TAP_WINDOW_MS: Long = 300L

        /** 滚轮灵敏度默认值与上下限（用户交互稿：0.5–3.0，默认 1.0）。 */
        const val DEFAULT_WHEEL_SENSITIVITY: Float = 1f
        const val MIN_WHEEL_SENSITIVITY: Float = 0.5f
        const val MAX_WHEEL_SENSITIVITY: Float = 3f

        /** 捏合死区（dp）：小于它的间距变化不参与仲裁。 */
        const val DEFAULT_PINCH_DEAD_ZONE_DP: Float = 5f

        /** Windows 一格滚轮 = 120。 */
        const val DEFAULT_WHEEL_UNIT: Int = 120

        const val BUTTON_LEFT: String = "Left"
        const val BUTTON_RIGHT: String = "Right"

        /** 中键（三指轻触 / 工具栏锁存 / 浮动面板共用同一个 wire 名）。 */
        const val BUTTON_MIDDLE: String = "Middle"
    }
}
