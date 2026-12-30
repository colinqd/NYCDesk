package com.nycdesk.app.input

import org.junit.Assert.*
import org.junit.Before
import org.junit.Test
import kotlin.math.sin

/**
 * TouchGestureTracker 的 JVM 单测：不依赖 Android 框架、不依赖模拟器。
 *
 * 坐标单位是「像素」，阈值直接以像素构造（tapSlop=50px，wheelStep=100px），
 * 这样断言里的数字就是判定边界本身，读起来与实现一一对应。
 */
class TouchGestureTrackerTest {

    private lateinit var tracker: TouchGestureTracker
    private val events = mutableListOf<String>()

    /// 指尖位置回调单独收集：与位移是两件事，混在一个列表里就没法断言「哪个该有、哪个不该有」。
    private val tracks = mutableListOf<String>()
    private val zoomFactors = mutableListOf<Float>()

    /// 双指平移视口的位移单独收集：它与 onMove 方向/含义都不同（见 RemoteViewport.applyPan）。
    private val pans = mutableListOf<String>()

    @Before
    fun setUp() {
        events.clear()
        tracks.clear()
        zoomFactors.clear()
        pans.clear()
        tracker = TouchGestureTracker(
            longPressTimeoutMs = 400L,
            tapSlopPx = 50f,
            wheelStepPx = 100f,
            wheelUnit = 120,
            pinchSlopPx = 100f,
            // 死区置 0：下面这些用例量的是**仲裁**（捏合 vs 滚动谁先到 1.0），
            // 死区会让所有阈值平移 5px，把「阈值本身」的断言变成一团模糊。
            // 5dp 死区有专门的用例（pinchDeadZone_delaysDecisionByFiveDp）。
            pinchDeadZonePx = 0f,
        )
        // onMove 交的是**位移增量**（dx, dy），不是触点坐标。变量名用 d 提醒这一点，
        // 曾经这里写成 { x, y -> } 并在断言里填 60/120 这种绝对坐标，掩盖了真实缺陷。
        tracker.onMove = { dx, dy -> events += "move($dx,$dy)" }
        tracker.onTrack = { x, y -> tracks += "track($x,$y)" }
        tracker.onButton = { button, x, y, down, fromDoubleTap ->
            events += "$button:${if (down) "down" else "up"}@($x,$y)" + if (fromDoubleTap) "+dbl" else ""
        }
        tracker.onWheel = { delta, x, y -> events += "wheel($delta)@($x,$y)" }
        tracker.onHWheel = { delta, x, y -> events += "hwheel($delta)@($x,$y)" }
        tracker.onPan = { dx, dy -> pans += "pan($dx,$dy)" }
        // 缩放倍数单独收集：浮点格式化进字符串会让断言变脆。
        tracker.onZoom = { x, y, factor ->
            zoomFactors += factor
            events += "zoom@($x,$y)"
        }
        tracker.onRelease = { events += "release" }
    }

    // ---------- tap ----------

    @Test
    fun tap_positionsCursorThenLeftDownAndUp() {
        tracker.down(100f, 100f, timeMs = 0L)
        tracker.up(104f, 103f, timeMs = 120L)

        // 位置由 onTrack 交出去（绝对定位用它把光标挪到指尖），按键帧本身不动光标。
        assertEquals(listOf("track(100.0,100.0)"), tracks)
        assertEquals(
            listOf("Left:down@(100.0,100.0)", "Left:up@(100.0,100.0)"),
            events,
        )
    }

    @Test
    fun tap_underSlopButSlow_becomesRightClickFallback() {
        // 位移仍在阈值内，但按压超过 400ms 且宿主没调 longPressFired → 兜底成右键。
        tracker.down(10f, 10f, 0L)
        tracker.up(10f, 10f, 900L)

        assertEquals(listOf("Right:down@(10.0,10.0)", "Right:up@(10.0,10.0)"), events)
    }

    @Test
    fun tap_exactTimeout_isNotTap() {
        tracker.down(0f, 0f, 0L)
        tracker.up(0f, 0f, 400L)

        assertFalse("400ms 已达长按分界，不应是左键点击", events.any { it.startsWith("Left") })
        assertTrue(events.any { it.startsWith("Right") })
    }

    @Test
    fun tap_exactSlop_isDragNotTap() {
        tracker.down(0f, 0f, 0L)
        tracker.move(50f, 0f) // 恰好等于阈值：判定器口径是「< slop 才算原地」
        tracker.up(50f, 0f, 80L)

        assertFalse("位移达阈值说明用户想拖，不该点", events.any { it.contains("Left") })
        assertTrue("应作为拖动发出 Move", events.any { it.startsWith("move(50.0,0.0)") })
    }

    @Test
    fun tap_smallJitterStaysTapAndEmitsNoRelativeMove() {
        tracker.down(20f, 20f, 0L)
        tracker.move(25f, 24f) // 未达阈值：不转发相对位移，避免点按时光标抖一下
        tracker.up(25f, 24f, 90L)

        // 绝对定位仍要跟手：位置回调每帧都有（第一帧来自按下，第二帧来自微动）。
        assertEquals(listOf("track(20.0,20.0)", "track(25.0,24.0)"), tracks)
        assertEquals(
            listOf("Left:down@(20.0,20.0)", "Left:up@(20.0,20.0)"),
            events,
        )
    }

    // ---------- 长按：抬手 = 右键 ----------

    @Test
    fun longPress_armsWithoutSendingAnyButton() {
        // 长按成立那一刻**一个包都不发**：按键要等「抬手」还是「开始移动」定下来才发。
        // 旧实现在这里立刻发 Right down，于是之后任何移动都是右键拖拽 —— 拖不动窗口。
        tracker.down(30f, 40f, 0L)
        assertTrue(tracker.longPressFired())

        assertTrue("长按成立时不该发任何按键帧，实际 $events", events.isEmpty())
        assertTrue("View 需要知道长按已成立以画提示圈", tracker.isButtonHeld)
    }

    @Test
    fun longPress_thenReleaseSendsRightClick() {
        tracker.down(30f, 40f, 0L)
        tracker.longPressFired()
        tracker.up(30f, 40f, 600L)

        assertEquals(listOf("Right:down@(30.0,40.0)", "Right:up@(30.0,40.0)"), events)
        assertFalse(tracker.isButtonHeld)
    }

    @Test
    fun longPress_thenReleaseDoesNotAlsoEmitLeftClick() {
        tracker.down(0f, 0f, 0L)
        tracker.longPressFired()
        tracker.up(0f, 0f, 700L)

        assertFalse("一按两发是原实现的典型 bug", events.any { it.contains("Left") })
    }

    @Test
    fun longPress_isRejectedAfterFingerMoved() {
        tracker.down(0f, 0f, 0L)
        tracker.move(200f, 0f) // 已进入拖动
        assertFalse(tracker.longPressFired())
        assertFalse(tracker.isButtonHeld)
    }

    @Test
    fun longPress_firesOnlyOnce() {
        tracker.down(0f, 0f, 0L)
        assertTrue(tracker.longPressFired())
        assertFalse("重复触发会再走一遍右键/拖动分支", tracker.longPressFired())
        assertTrue("重复触发不该发任何按键帧", events.isEmpty())
    }

    @Test
    fun track_suppressedWhileLongPressArmed() {
        tracker.down(30f, 40f, 0L)
        tracker.longPressFired()
        tracker.move(31f, 41f)

        // 长按已成立但还没定性：位置帧先停住，右键才会落在用户按下的那一点上。
        assertEquals(listOf("track(30.0,40.0)"), tracks)
    }

    // ---------- 长按后移动 = 按住拖动（缺陷 B） ----------

    @Test
    fun holdThenMove_emitsLeftDownMovesAndLeftUp() {
        tracker.down(10f, 10f, 0L)
        assertTrue(tracker.longPressFired())

        tracker.move(20f, 10f) // 10px < 50：还不算拖动
        assertTrue("阈值内的抖动不该按死左键，实际 $events", events.isEmpty())

        tracker.move(80f, 10f) // 70px ≥ 50：补左键按下 + 把整段位移发出去
        tracker.move(120f, 20f)
        tracker.up(120f, 20f, 700L)

        assertEquals(
            listOf(
                "Left:down@(10.0,10.0)",
                "move(70.0,0.0)",
                "move(40.0,10.0)",
                "Left:up@(120.0,20.0)",
            ),
            events,
        )
        // 绝对定位语义下拖动就是「位置流 + 左键按着」：位置帧不能因为长按而断掉。
        assertEquals(
            listOf("track(10.0,10.0)", "track(80.0,10.0)", "track(120.0,20.0)"),
            tracks,
        )
        assertFalse(tracker.isButtonHeld)
    }

    @Test
    fun holdThenMove_neverAlsoEmitsRightClick() {
        tracker.down(0f, 0f, 0L)
        tracker.longPressFired()
        tracker.move(200f, 0f)
        tracker.up(200f, 0f, 700L)

        assertFalse("移动之后就不该再有右键", events.any { it.startsWith("Right") })
        assertEquals(1, events.count { it.startsWith("Left:down") })
        assertEquals(1, events.count { it.startsWith("Left:up") })
    }

    @Test
    fun holdThenSubSlopMove_startsNoDrag_thenReleaseIsRightClick() {
        tracker.down(0f, 0f, 0L)
        tracker.longPressFired()
        tracker.move(10f, 5f) // 11px < 50：既不拖动，也不发位移

        assertTrue("阈值内不该有按键或位移，实际 $events", events.isEmpty())
        assertTrue("阈值内不该有位置帧", tracks.size == 1)

        tracker.up(10f, 5f, 600L)
        assertEquals("抬手仍然按长按语义出右键", listOf("Right:down@(0.0,0.0)", "Right:up@(0.0,0.0)"), events)
    }

    @Test
    fun holdThenMove_isLockedToDrag_evenIfFingerReturnsToStart() {
        tracker.down(0f, 0f, 0L)
        tracker.longPressFired()
        tracker.move(100f, 0f)   // 定性为拖动，左键已按下
        tracker.move(0f, 0f)     // 手指回到落点：仍是拖动，不能回头补右键
        tracker.up(0f, 0f, 700L)

        assertFalse("回到落点也不该出右键", events.any { it.startsWith("Right") })
        assertEquals(listOf("move(100.0,0.0)", "move(-100.0,0.0)"), events.filter { it.startsWith("move(") })
    }

    @Test
    fun holdThenMove_thenSecondFinger_releasesLeftButton() {
        tracker.down(0f, 0f, 0L)
        tracker.longPressFired()
        tracker.move(100f, 0f)             // 左键已按下
        tracker.down(300f, 0f, 500L, 2, 200f) // 第二根手指落下 → 必须补 Left up

        assertEquals(
            listOf("Left:down@(0.0,0.0)", "move(100.0,0.0)", "Left:up@(0.0,0.0)"),
            events,
        )
        assertFalse("左键必须已经放掉", tracker.isButtonHeld)
    }

    // ---------- 拖动 ----------

    @Test
    fun drag_emitsContinuousMovesAndNoButtons() {
        tracker.down(0f, 0f, 0L)
        tracker.move(60f, 0f)   // 越过阈值 → 定性拖动并补发落点
        tracker.move(120f, 10f)
        tracker.up(120f, 10f, 90L)

        // 位移，不是坐标：越过阈值那一步补发「落点→当前点」=60，第二步是 120-60=60。
        assertEquals(listOf("move(60.0,0.0)", "move(60.0,10.0)"), events)
        assertFalse("普通拖动不应带按键", events.any { it.contains("Left") || it.contains("Right") })
    }

    @Test
    fun drag_releaseDoesNotEmitReleaseAll() {
        tracker.down(0f, 0f, 0L)
        tracker.move(100f, 0f)
        tracker.up(100f, 0f, 40L)

        assertFalse("手抬起不应再无条件发 ReleaseAll", events.contains("release"))
    }

    // ---------- 双指滚动（1x：画面完整可见，没有可挪的余量） ----------

    @Test
    fun twoFinger_scrollDownAccumulatesPositiveWheel() {
        tracker.down(100f, 100f, 0L)          // 第一根手指
        tracker.down(200f, 100f, 10L, 2)      // 第二根手指落下 → 转滚动
        // 手指向下滑：Win32 正 delta 是向上滚（内容下移），与手指方向一致。
        tracker.move(150f, 150f, 2)
        tracker.move(150f, 210f, 2)
        tracker.up(150f, 210f, 120L, 1)
        tracker.up(150f, 210f, 160L, 0)

        // 首段 50px 只累积不到一格（阈值 100px），第二段再 60px 累计 110px → 一格。
        assertEquals(1, events.count { it.startsWith("wheel(") })
        assertTrue(events.contains("wheel(120)@(150.0,210.0)"))
        assertTrue("1x 下双指拖动不是平移", pans.isEmpty())
    }

    // ---------- 双指横向滚动（schema_rev 11：1x 下横向终于有出口） ----------

    @Test
    fun twoFinger_horizontalDragRightEmitsPositiveHWheel() {
        tracker.down(100f, 100f, 0L)
        tracker.down(200f, 100f, 10L, 2)
        // 中点往右滑：一段 50px + 一段 60px = 110px，越过 100px 一格。
        tracker.move(250f, 100f, 2)
        tracker.move(310f, 100f, 2)
        tracker.up(310f, 100f, 120L, 1)
        tracker.up(310f, 100f, 160L, 0)

        // 方向：手指往右 = 内容往右 = 正 hwheel（与 wheel 的「正 = 内容下移」同口径，
        // 宿主侧再按 Windows 的 HWHEEL 约定取反一次）。反了的表现就是用户报的「左右反了」。
        assertTrue("横向拖动应发正 hwheel，实际 $events", events.contains("hwheel(120)@(310.0,100.0)"))
        assertFalse("横向拖动不该同时发纵向滚轮", events.any { it.startsWith("wheel(") })
        assertTrue("1x 下横向拖动不是平移视口", pans.isEmpty())
    }

    @Test
    fun twoFinger_horizontalDragLeftEmitsNegativeHWheel() {
        tracker.down(300f, 100f, 0L)
        tracker.down(400f, 100f, 10L, 2)
        // 两段 -50px、-60px：第一段不足一格，第二段跨过阈值那一帧才发，
        // 同时钉住「发帧位置 = 跨阈值那一刻的中点」。
        tracker.move(350f, 100f, 2)
        tracker.move(290f, 100f, 2)
        tracker.up(290f, 100f, 120L, 1)
        tracker.up(290f, 100f, 160L, 0)

        assertTrue("向左拖应发负 hwheel，实际 $events", events.contains("hwheel(-120)@(290.0,100.0)"))
    }

    @Test
    fun twoFinger_diagonalDragEmitsBothAxesIndependently() {
        tracker.down(100f, 100f, 0L)
        tracker.down(200f, 100f, 10L, 2)
        // 斜向：横向 +110px、纵向 +110px，两轴各自过一格，互不吞并。
        tracker.move(250f, 150f, 2)
        tracker.move(310f, 210f, 2)
        tracker.up(310f, 210f, 120L, 1)
        tracker.up(310f, 210f, 160L, 0)

        assertTrue("纵向应有一格，实际 $events", events.any { it.startsWith("wheel(120)") })
        assertTrue("横向也应有一格，实际 $events", events.any { it.startsWith("hwheel(120)") })
    }

    @Test
    fun twoFinger_horizontalSubStepDoesNotEmitHWheel() {
        tracker.down(100f, 100f, 0L)
        tracker.down(200f, 100f, 10L, 2)
        tracker.move(250f, 100f, 2)   // 只滑 50px，不足一格
        tracker.move(290f, 100f, 2)   // 累计 90px，仍不足
        tracker.up(290f, 100f, 120L, 1)
        tracker.up(290f, 100f, 160L, 0)

        assertFalse("不足一格不应发 hwheel，实际 $events", events.any { it.startsWith("hwheel(") })
    }

    @Test
    fun twoFinger_scrollUpIsNegativeWheel() {

        tracker.down(100f, 200f, 0L)
        tracker.down(200f, 200f, 10L, 2)
        tracker.move(150f, 100f, 2)   // 向上滑 100px → 正好一格负向
        tracker.up(150f, 100f, 70L, 1)
        tracker.up(150f, 100f, 90L, 0)

        assertTrue(events.contains("wheel(-120)@(150.0,100.0)"))
    }

    @Test
    fun twoFinger_neverEmitsMoveDuringScrollGesture() {
        tracker.down(100f, 100f, 0L)
        tracker.down(200f, 100f, 10L, 2)
        // 双指落下即入滚动态；此后的移动只能是滚轮，不能是相对位移。
        val movesAfterScrollStart = events.size
        tracker.move(150f, 160f, 2)
        tracker.move(150f, 220f, 2)

        assertFalse(
            "滚动期间发 Move 会让光标乱飞",
            events.drop(movesAfterScrollStart).any { it.startsWith("move(") },
        )
    }

    @Test
    fun twoFinger_scrollSubStepDoesNotEmitWheel() {
        tracker.down(100f, 100f, 0L)
        tracker.down(200f, 100f, 10L, 2)
        tracker.move(150f, 140f, 2)   // 只滑 40px，不足 100px 一格
        tracker.up(150f, 140f, 60L, 1)
        tracker.up(150f, 140f, 80L, 0)

        assertFalse(events.any { it.startsWith("wheel(") })
    }

    @Test
    fun twoFinger_scrollAccumulationSurvivesPartialSteps() {
        tracker.down(0f, 0f, 0L)
        tracker.down(100f, 0f, 5L, 2)
        // 逐步下滑，每步 30px：三次 90px 不够，第四次跨过 100px 才发一格。
        tracker.move(50f, 30f, 2)
        tracker.move(50f, 60f, 2)
        tracker.move(50f, 90f, 2)
        assertFalse(events.any { it.startsWith("wheel(") })
        tracker.move(50f, 120f, 2)

        assertEquals(1, events.count { it.startsWith("wheel(") })
    }

    @Test
    fun twoFinger_secondFingerCancelsPendingTapIntent() {
        tracker.down(10f, 10f, 0L)
        tracker.down(80f, 80f, 20L, 2) // 落第二根手指：单指 tap 意图作废
        tracker.up(80f, 80f, 40L, 1)
        tracker.up(80f, 80f, 60L, 0)

        assertFalse("双指手势不该再补发左键", events.any { it.contains("Left") })
    }

    @Test
    fun twoFinger_afterLongPress_discardsArmedIntent() {
        // 长按成立（还没发键）后落第二根手指：长按意图作废，一个包都不该发。
        tracker.down(0f, 0f, 0L)
        tracker.longPressFired()
        tracker.down(100f, 0f, 300L, 2)
        tracker.up(100f, 0f, 400L, 1)
        tracker.up(100f, 0f, 500L, 0)

        assertTrue("双指手势不该补任何按键帧，实际 $events", events.isEmpty())
        // 双指落下**不**上报指尖位置 —— 双指是缩放/平移/滚动，不是「想把光标挪到这里」。
        assertEquals(listOf("track(0.0,0.0)"), tracks)
        assertFalse(tracker.isButtonHeld)
    }

    // ---------- 双指平移（放大态：画面里有东西可挪） ----------

    @Test
    fun twoFingerDrag_whenZoomed_pansViewportWithoutWheel() {
        tracker.twoFingerPansViewport = true
        twoFingersDown()
        tracker.move(200f, 160f, 2, 200f)   // 中点下移 60px ≥ 50 → 定性为平移
        tracker.move(200f, 200f, 2, 200f)   // 再下移 40px
        tracker.up(200f, 200f, 20L, 1)
        tracker.up(200f, 200f, 30L, 0)

        // 定性那一帧补发「双指落点 → 当前点」的整段位移（否则内容会落后手指一段）。
        assertEquals(listOf("pan(0.0,60.0)", "pan(0.0,40.0)"), pans)
        assertFalse("放大态双指拖动不该再滚远端页面", events.any { it.startsWith("wheel(") })
        assertTrue(zoomFactors.isEmpty())
        // 第一根手指落下那一刻是**单指**：光标照常跟到落点（双指平移接管之前的那一帧）。
        // 双指的移动本身不上报位置 —— 双指是平移视口，不是「想把光标挪到这里」。
        assertEquals(listOf("track(100.0,100.0)"), tracks)
    }

    @Test
    fun twoFingerDrag_whenZoomed_neverEmitsRelativeMove() {
        tracker.twoFingerPansViewport = true
        twoFingersDown()
        tracker.move(200f, 160f, 2, 200f)
        tracker.move(260f, 200f, 2, 200f)

        assertFalse("平移视口不该发相对位移", events.any { it.startsWith("move(") })
    }

    @Test
    fun twoFingerPinch_whenPanMode_zoomsNotPans() {
        tracker.twoFingerPansViewport = true
        twoFingersDown()
        tracker.move(200f, 100f, 2, 300f)   // 间距 200→300，越过 100px 阈值
        tracker.move(200f, 100f, 2, 320f)   // 第二帧确认（捏合要连续两帧）

        assertEquals(1, zoomFactors.size)
        assertTrue("捏合优先于平移", pans.isEmpty())
    }

    /**
     * 单指在任何双指路由下都只做一件事：移动远端光标。
     *
     * 2026-12-02 用户原话「放大缩小后失去了鼠标实时跟随」的直接原因，是旧实现里
     * 「导航模式」把单指拖动接到了平移视口上。这条用例存在的意义就是把那条路钉死：
     * 双指此刻是不是平移视口，与单指走哪条路**无关**。
     */
    @Test
    fun singleFinger_alwaysDrivesCursor_neverPansViewport() {
        tracker.twoFingerPansViewport = true
        tracker.down(10f, 20f, 0L)
        tracker.move(70f, 20f)   // 60px，越过拖动阈值
        tracker.move(90f, 30f)
        tracker.up(90f, 30f, 90L)

        assertTrue("单指拖动绝不允许变成平移视口，实际 $pans", pans.isEmpty())
        assertEquals(
            listOf("track(10.0,20.0)", "track(70.0,20.0)", "track(90.0,30.0)"),
            tracks,
        )
        assertEquals(listOf("move(60.0,0.0)", "move(20.0,10.0)"), events)
    }

    @Test
    fun singleFinger_ignoresTwoFingerPanMode() {
        // 单指路由与「双指此刻是平移还是滚页面」完全解耦。
        tracker.twoFingerPansViewport = false
        tracker.down(10f, 20f, 0L)
        tracker.move(70f, 20f)
        tracker.move(90f, 30f)
        tracker.up(90f, 30f, 90L)

        assertTrue(pans.isEmpty())
        assertEquals(
            listOf("track(10.0,20.0)", "track(70.0,20.0)", "track(90.0,30.0)"),
            tracks,
        )
        assertEquals(listOf("move(60.0,0.0)", "move(20.0,10.0)"), events)
    }

    @Test
    fun singleFinger_whenNotZoomed_drivesCursor() {
        tracker.down(10f, 20f, 0L)
        tracker.move(70f, 20f)
        tracker.up(70f, 20f, 90L)

        assertTrue(pans.isEmpty())
        assertEquals(listOf("move(60.0,0.0)"), events)
    }

    // ---------- 指尖位置（绝对定位语义） ----------

    @Test
    fun track_emittedOnDownAndEveryMoveFrame() {
        tracker.down(10f, 20f, 0L)
        tracker.move(14f, 20f)   // 亚阈值微动也要跟手
        tracker.move(40f, 26f)
        tracker.move(90f, 30f)   // 已进入拖动

        assertEquals(
            listOf("track(10.0,20.0)", "track(14.0,20.0)", "track(40.0,26.0)", "track(90.0,30.0)"),
            tracks,
        )
    }

    @Test
    fun track_notEmittedDuringScrollGesture() {
        tracker.down(100f, 100f, 0L)
        tracker.down(200f, 100f, 10L, 2)
        val afterDown = tracks.size
        tracker.move(150f, 160f, 2)
        tracker.move(150f, 220f, 2)

        assertEquals("滚动期间不许挪光标", afterDown, tracks.size)
    }

    // ---------- 取消 ----------

    @Test
    fun cancel_whileArmed_sendsNothing() {
        // 长按成立但没发键：远端按键状态没被改过，取消时什么都不用补。
        tracker.down(5f, 5f, 0L)
        tracker.longPressFired()
        tracker.cancel()

        assertTrue("没按下任何键时不该发 ReleaseAll（会撤掉用户自己按住的键）", events.isEmpty())
        assertFalse(tracker.isButtonHeld)
    }

    @Test
    fun cancel_duringHoldDrag_releasesLeftButton() {
        tracker.down(0f, 0f, 0L)
        tracker.longPressFired()
        tracker.move(100f, 0f)   // 左键已按下
        tracker.cancel()

        assertEquals(
            listOf("Left:down@(0.0,0.0)", "move(100.0,0.0)", "Left:up@(100.0,0.0)", "release"),
            events,
        )
    }

    @Test
    fun cancel_withoutAnyButton_emitsNothing() {
        tracker.down(5f, 5f, 0L)
        tracker.cancel()

        assertTrue("没按下任何键时不该发 ReleaseAll（会撤掉用户自己按住的键）", events.isEmpty())
    }

    @Test
    fun cancel_afterDrag_emitsNothing() {
        tracker.down(0f, 0f, 0L)
        tracker.move(100f, 0f)
        tracker.cancel()

        assertFalse(events.contains("release"))
    }

    // ---------- 状态复位 ----------

    @Test
    fun afterGestureCompletes_nextTapStillWorks() {
        tracker.down(0f, 0f, 0L)
        tracker.longPressFired()
        tracker.up(0f, 0f, 600L)
        events.clear()

        tracker.down(50f, 50f, 1000L)
        tracker.up(50f, 50f, 1100L)

        assertTrue("状态机必须回到 Idle，否则第二次手势全哑", events.contains("Left:down@(50.0,50.0)"))
    }

    @Test
    fun defaultThresholds_matchDocumentedDpValues() {
        // 12dp / 40dp / 400ms / 120 是与 UI 文档一致的默认值，改这里就该同步改文档。
        assertEquals(400L, TouchGestureTracker.DEFAULT_LONG_PRESS_TIMEOUT_MS)
        assertEquals(12f, TouchGestureTracker.DEFAULT_TAP_SLOP_DP)
        assertEquals(40f, TouchGestureTracker.DEFAULT_WHEEL_STEP_DP)
        assertEquals(120, TouchGestureTracker.DEFAULT_WHEEL_UNIT)
        assertEquals(24f, TouchGestureTracker.DEFAULT_PINCH_SLOP_DP)
    }

    // ---------- 双指捏合 vs 双指滚动（旧清单 T3：两者不能互相抢占） ----------

    /** 双指落下：中点 (200,100)，初始间距 200px（阈值：捏合 100px、平移 50px）。 */
    private fun twoFingersDown() {
        tracker.down(100f, 100f, 0L)
        tracker.down(200f, 100f, 10L, 2, 200f)
    }

    @Test
    fun pinch_emitsZoomAndNoWheel() {
        twoFingersDown()
        tracker.move(200f, 100f, 2, 300f)   // 间距 200→300：进度 1.0，但捏合要连续两帧才定性
        tracker.move(200f, 100f, 2, 400f)   // 第二帧确认 → 定性，并把「落手→此刻」的整段倍数补上
        tracker.move(200f, 100f, 2, 500f)   // 定性之后的增量
        tracker.up(200f, 100f, 20L, 1)
        tracker.up(200f, 100f, 30L, 0)

        assertEquals(2, zoomFactors.size)
        // 第一次要把「定性前已经发生的间距变化」一次性补上（否则画面会跳一下）：
        // 定性发生在 400px 那一帧，所以补的是 400/200，而不是越过阈值那一刻的 300/200。
        assertEquals(2.0f, zoomFactors[0], 1e-4f)
        assertEquals(500f / 400f, zoomFactors[1], 1e-4f)
        assertFalse("捏合期间不能发滚轮", events.any { it.startsWith("wheel(") })
    }

    @Test
    fun twoFingerPan_emitsWheelAndNoZoom() {
        twoFingersDown()
        tracker.move(200f, 160f, 2, 200f)   // 中点下移 60px → 定性滚动（间距不变）
        tracker.move(200f, 280f, 2, 200f)   // 再下移 120px → 一格
        tracker.up(200f, 280f, 20L, 1)
        tracker.up(200f, 280f, 30L, 0)

        assertTrue(events.contains("wheel(120)@(200.0,280.0)"))
        assertTrue("平移不是捏合，不该有缩放", zoomFactors.isEmpty())
    }

    @Test
    fun scrollDecided_laterSpanChangeDoesNotZoom() {
        twoFingersDown()
        tracker.move(200f, 160f, 2, 200f)   // 先定性为滚动
        tracker.move(200f, 170f, 2, 400f)   // 间距突然翻倍：已经锁死，不能再抢成缩放
        tracker.up(200f, 170f, 20L, 0)

        assertTrue(zoomFactors.isEmpty())
    }

    @Test
    fun zoomDecided_laterCentroidMoveDoesNotWheel() {
        twoFingersDown()
        tracker.move(200f, 100f, 2, 320f)   // 先定性为捏合
        tracker.move(200f, 400f, 2, 330f)   // 中点大幅下移：已经锁死，不能再发滚轮
        tracker.up(200f, 400f, 20L, 0)

        assertFalse(events.any { it.startsWith("wheel(") })
    }

    @Test
    fun pinch_underSlopDoesNotZoom_thenPanWins() {
        twoFingersDown()
        tracker.move(200f, 105f, 2, 260f)   // 间距 +60（<100）、中点 +5（<50）：都不定性
        assertTrue("阈值内不该有缩放", zoomFactors.isEmpty())
        assertTrue("阈值内不该有滚轮", events.none { it.startsWith("wheel(") })
        tracker.move(200f, 200f, 2, 265f)   // 中点累计下移 100 → 定性滚动
        tracker.up(200f, 200f, 20L, 0)

        assertTrue(zoomFactors.isEmpty())
    }

    @Test
    fun twoFingerTap_emitsNothing() {
        twoFingersDown()
        tracker.up(200f, 100f, 20L, 1)
        tracker.up(200f, 100f, 30L, 0)

        assertTrue(zoomFactors.isEmpty())
        assertFalse(events.any { it.startsWith("wheel(") })
        // 双指按一下就松手不产生任何输入帧：既不是滚轮、也不是缩放，
        // 更不该「顺手把光标挪到双指中点」——那是旧行为，代价是每次双指滚动光标先飞一段。
        assertTrue("双指手势不该发出任何输入帧，实际 $events", events.isEmpty())
        // 位置只有第一根手指落下那一次（单指语义），第二根落下之后不再上报。
        assertEquals(listOf("track(100.0,100.0)"), tracks)
    }

    // ---------- 双指仲裁：归一化进度竞争（2026-11-28 真机反馈「滚轮难触发」） ----------

    /**
     * 判定表的一帧：中点相对落指时的位移 (dx, dy) 与两指间距变化 spanDelta，单位都是 dp。
     *
     * 用 dp 而不是像素：这张表要对应用户手上的动作（「间距抖 ±10dp」「中点走了 40dp」），
     * 而阈值也是 dp 调出来的。
     */
    private data class Frame(val dx: Float, val dy: Float, val spanDelta: Float)

    private enum class Verdict { NONE, SCROLL, ZOOM }

    /** 判定表的一行：手势起点间距、逐帧动作、期望的定性结果。 */
    private data class Case(val name: String, val startSpan: Float, val frames: List<Frame>, val expected: Verdict)

    /**
     * 按判定表驱动一次双指手势，返回**第一次定性**的结果。
     *
     * 坐标系：1dp = 1px，仲裁阈值取生产默认值（tapSlop 12dp、pinchSlop 24dp）。密度只影响绝对手感，
     * 不改变「间距进度」与「中点进度」的比值，所以 density=1 不损失这一层的意义。
     *
     * 滚轮步长压到 1dp：这里要的是**定性结果**，不是「攒够一格没有」。按 40dp 一格的话
     * 「已定性为滚动、只是还没滚够一格」会读成未定性（本表第一版就这么把自己骗过一次）。
     */
    private fun judgeTable(startSpan: Float, frames: List<Frame>): Verdict {
        // 死区置 0：这张表写的是「动作的形状」，默认 5dp 死区会把每一行的阈值整体平移，
        // 表里那些 6dp/24dp 的数字就不再对应「12dp 启动 + 24dp 捏合」这两个生产常量。
        val t = TouchGestureTracker(wheelStepPx = 1f, pinchDeadZonePx = 0f)
        var wheel = false
        var zoom = false
        t.onWheel = { _, _, _ -> wheel = true }
        t.onHWheel = { _, _, _ -> wheel = true }
        t.onZoom = { _, _, _ -> zoom = true }
        val cx = 500f
        val cy = 500f
        t.down(cx, cy, 0L)
        t.down(cx, cy, 10L, 2, startSpan)
        for (frame in frames) {
            t.move(cx + frame.dx, cy + frame.dy, 2, startSpan + frame.spanDelta)
            if (wheel || zoom) break
        }
        // 没定性就把最后一帧**再保持一帧**：判成捏合要连续两帧成立（[TouchGestureTracker.ZOOM_CONFIRM_FRAMES]，
        // 防手指落地的间距尖峰），而这张表写的是「动作是什么形状」而不是「第几帧定性」。
        if (!wheel && !zoom) {
            val last = frames.last()
            t.move(cx + last.dx, cy + last.dy, 2, startSpan + last.spanDelta)
        }
        return when {
            zoom -> Verdict.ZOOM
            wheel -> Verdict.SCROLL
            else -> Verdict.NONE
        }
    }

    /**
     * 仲裁判定表。注释给出定性那一刻的两个**归一化进度**
     * （间距进度 = |Δspan|/24，中点进度 = max(|Δmx|,|Δmy|)/12），谁先到 1.0 谁赢。
     *
     * 滚动各行末尾多一帧「同向再走一点、间距不变」：定性之后要有一帧位移才会出格，
     * 那一帧不改变判定，只是让本用例能看见「定性为滚动」这件事。
     */
    @Test
    fun twoFingerArbitration_table() {
        val rows = listOf(
            // 纯横滑 + 两指间距 ±10dp 抖动：间距进度最高 10/24=0.42，中点第二帧 20/12=1.67 → 滚动。
            Case(
                "纯平移 + 间距抖动 ±10dp → 滚动",
                200f,
                listOf(
                    Frame(10f, 0f, 10f),
                    Frame(20f, 0f, -10f),
                    Frame(30f, 0f, 10f),
                    Frame(40f, 0f, -10f),
                ),
                Verdict.SCROLL,
            ),
            // 纯张开 + 中点 ±6dp 抖动：间距第 4 帧 24/24=1.0，中点同期只有 6/12=0.5 → 缩放。
            Case(
                "纯张开 + 中点抖动 ±6dp → 缩放",
                200f,
                listOf(
                    Frame(0f, 6f, 6f),
                    Frame(0f, 0f, 12f),
                    Frame(0f, 6f, 18f),
                    Frame(0f, 0f, 24f),
                ),
                Verdict.ZOOM,
            ),
            // 边平移边缓慢张开：间距进度 15/24=0.625，中点进度 40/12=3.33 → 滚动。
            Case(
                "边平移边张开（间距 15dp、中点 40dp）→ 按进度比判滚动",
                200f,
                listOf(Frame(40f, 0f, 15f), Frame(60f, 0f, 15f)),
                Verdict.SCROLL,
            ),
            // 真正的捏合：间距先到 24dp 时中点才走 10dp（进度 1.0 vs 0.83）→ 缩放。
            Case(
                "间距 24dp、中点 10dp → 缩放",
                200f,
                listOf(Frame(10f, 0f, 24f)),
                Verdict.ZOOM,
            ),
            // 用户的现场动作：横滑时手掌张开把间距带到 26dp，而中点才走 15dp。
            // 进度 26/24=1.08 vs 15/12=1.25 → 滚动。旧判据按「间距 26 ≥ 中点 15」判成缩放，
            // 这正是「滚轮很难触发」的机制。
            Case(
                "间距 26dp、中点 15dp（同帧都越阈值）→ 进度大的滚动赢",
                200f,
                listOf(Frame(15f, 0f, 26f), Frame(35f, 0f, 26f)),
                Verdict.SCROLL,
            ),
            // 上面那行的逐帧版本：第 1 帧都不定性，第 2 帧两边同帧越阈值。
            Case(
                "两帧内间距涨到 26dp、中点走到 15dp → 滚动",
                200f,
                listOf(Frame(8f, 0f, 13f), Frame(15f, 0f, 26f), Frame(35f, 0f, 26f)),
                Verdict.SCROLL,
            ),
            // 同帧恰好都到 1.0：按类注释的「判错代价不对称」判缩放（误判成滚动会翻远端页面，
            // 误判成缩放捏回去就恢复）。
            Case(
                "同帧恰好都到 1.0（24dp / 12dp）→ 缩放",
                200f,
                listOf(Frame(12f, 0f, 24f)),
                Verdict.ZOOM,
            ),
        )
        for (case in rows) {
            assertEquals(case.name, case.expected, judgeTable(case.startSpan, case.frames))
        }
    }

    /** 迟滞：锁定滚动之后，间距再怎么变（哪怕进度远超 1.0）也不许翻盘成缩放。 */
    @Test
    fun lockScroll_laterPinchOverProgressDoesNotFlip() {
        twoFingersDown()
        tracker.move(200f, 160f, 2, 200f)   // 中点下移 60px（进度 1.2）→ 锁定滚动
        tracker.move(200f, 280f, 2, 900f)   // 间距 200→900：进度 7.0，但已经迟滞锁死

        assertTrue("锁定后翻盘会让滚动中途突然缩放", zoomFactors.isEmpty())
        assertTrue("锁定的仍是滚动（这一帧还该照常出一格）", events.any { it.startsWith("wheel(") })
    }

    /** 迟滞：锁定缩放之后，中点再怎么走（哪怕进度远超 1.0）也不许翻盘成滚动。 */
    @Test
    fun lockZoom_laterScrollOverProgressDoesNotFlip() {
        twoFingersDown()
        tracker.move(200f, 100f, 2, 300f)   // 间距 +100px（进度 1.0）→ 锁定缩放
        tracker.move(900f, 900f, 2, 300f)   // 中点位移进度远超 1.0

        assertFalse("锁定后翻盘会让缩放中途突然翻页", events.any { it.startsWith("wheel(") })
    }

    // ---------- 双击（DESK-05：第二下照常点击并带 fromDoubleTap，本地不再缩放） ----------

    /** 双击：第二下落在窗口内且同一处 → 照常补发左键 down/up，且两帧都带 fromDoubleTap。 */
    @Test
    fun doubleTap_secondTapClicksThroughWithFlag() {
        tracker.down(100f, 100f, 0L)
        tracker.up(102f, 101f, 60L)                 // 第一下 tap：不带标记
        assertEquals(
            listOf("Left:down@(100.0,100.0)", "Left:up@(100.0,100.0)"),
            events,
        )
        events.clear()

        tracker.down(103f, 100f, 200L)               // 240ms 内、4px 内 → 双击的第二下
        tracker.up(103f, 100f, 250L)

        assertEquals(
            listOf("Left:down@(103.0,100.0)+dbl", "Left:up@(103.0,100.0)+dbl"),
            events,
        )
        assertTrue("本地缩放入口已让位给双击（缩放只剩双指捏合）", zoomFactors.isEmpty())
    }

    /** 三连按：第三下同样带标记（发送层并到同一位 → Windows 连续 down 合成三击选段落）。 */
    @Test
    fun tripleTap_thirdTapAlsoFlagged() {
        tracker.down(100f, 100f, 0L)
        tracker.up(100f, 100f, 60L)
        events.clear()
        tracker.down(100f, 100f, 200L)
        tracker.up(100f, 100f, 250L)
        events.clear()

        tracker.down(102f, 101f, 400L)
        tracker.up(102f, 101f, 450L)

        assertEquals(
            listOf("Left:down@(102.0,101.0)+dbl", "Left:up@(102.0,101.0)+dbl"),
            events,
        )
    }

    /** 双击的第二下若拖成了拖动：不发按键（普通拖动语义），标记一并作废。 */
    @Test
    fun doubleTapSecondTap_draggedBecomesPlainDrag() {
        tracker.down(200f, 200f, 0L)
        tracker.up(200f, 200f, 50L)
        events.clear()

        tracker.down(200f, 200f, 150L)      // 双击成立
        // 不抬手直接横向拖过阈值 → 定性为拖动（不带按键）。
        tracker.move(260f, 200f, 1, TouchGestureTracker.NO_SPAN, 220L)
        tracker.up(260f, 200f, 260L, 0)
        assertEquals("拖动不发按键", 0, events.count { it.startsWith("Left:") })

        // 拖动没完成 tap，不构成下一次双击的第一半：随后的 tap 是普通点击（无标记）。
        tracker.down(400f, 400f, 400L)
        tracker.up(400f, 400f, 460L)
        assertEquals(
            "随后的 tap 是普通点击",
            listOf("Left:down@(400.0,400.0)", "Left:up@(400.0,400.0)"),
            events.filter { it.startsWith("Left:") },
        )
    }

    /** 太慢或太远就不是双击：仍然只是一次普通点击（不带标记）。 */
    @Test
    fun doubleTap_tooSlowOrTooFarIsJustAClick() {
        tracker.down(100f, 100f, 0L)
        tracker.up(100f, 100f, 60L)
        events.clear()
        // 500ms 之后：超过 300ms 窗口。
        tracker.down(100f, 100f, 560L)
        tracker.up(100f, 100f, 600L)
        assertEquals(
            listOf("Left:down@(100.0,100.0)", "Left:up@(100.0,100.0)"),
            events,
        )

        // 80px 之外（> tapSlop 50）：不是双击。
        tracker.down(300f, 300f, 0L)
        tracker.up(300f, 300f, 40L)
        events.clear()
        tracker.down(300f, 300f, 100L)
        tracker.up(300f, 300f, 140L)
        assertEquals(2, events.size)
    }

    // ---------- 滚轮手感：速度自适应 / 抬手惯性 / 重新仲裁 / 单轴优先（2026-11-28） ----------

    /** 数「格」而不是数事件：一帧可以带多格（delta=240 就是两格）。 */
    private fun notches(prefix: String): Int = events
        .filter { it.startsWith("$prefix(") }
        .sumOf { kotlin.math.abs(it.substringAfter("(").substringBefore(")").toInt()) / 120 }

    /**
     * 同一段距离，划得越快、格数越多（速度自适应）。
     *
     * 慢：每帧 4px / 50ms = 80px/s；快：每帧 10px / 2ms = 5000px/s。
     * 阈值按生产默认（36/72 那种像素值会让比值失真，这里用 density=1 的 12/24/40）。
     */
    @Test
    fun speedAdaptive_fasterDragEmitsMoreNotchesOverSameDistance() {
        fun drag(framePx: Float, frameMs: Long): Int {
            events.clear()
            // 死区置 0：这张表的意义是「阈值与进度的比值」，死区会让每一行的阈值整体平移 5dp，
            // 那样表里的数字就不再对应「12dp 启动阈值 + 24dp 捏合阈值」这两个生产常量。
            val t = TouchGestureTracker(
                tapSlopPx = 12f, wheelStepPx = 40f, pinchSlopPx = 24f, pinchDeadZonePx = 0f,
            )
            var w = 0
            t.onWheel = { d, _, _ -> w += kotlin.math.abs(d) / 120 }
            var clock = 0L
            t.down(100f, 100f, clock)
            clock += 20
            t.down(100f, 100f, clock, 2, 200f)
            var y = 100f
            val frames = (200f / framePx).toInt()
            for (i in 1..frames) {
                clock += frameMs
                y += framePx
                t.move(100f, y, 2, 200f, clock)
            }
            t.up(100f, y, clock, 0)
            return w
        }
        val slow = drag(framePx = 4f, frameMs = 50L)
        val fast = drag(framePx = 10f, frameMs = 2L)
        assertTrue("慢划至少要出一格（实际 $slow）", slow >= 1)
        assertTrue("同样 200px，快划（$fast 格）必须明显多于慢划（$slow 格）", fast > slow * 2)
    }

    /** 抬手惯性：末速度够快 → 抬手后继续出格，并在 600ms 内自己停住。 */
    @Test
    fun inertia_afterQuickFlickKeepsEmittingThenStops() {
        tracker.down(100f, 100f, 0L)
        tracker.down(100f, 100f, 10L, 2, 200f)
        tracker.move(100f, 160f, 2, 200f, 26L)    // 中点 +60 > 50 → 定性为滚动
        tracker.move(100f, 200f, 2, 200f, 42L)    // 40px/16ms = 2500px/s
        tracker.move(100f, 240f, 2, 200f, 58L)
        val beforeUp = notches("wheel")
        tracker.up(100f, 240f, 58L, 0)

        assertTrue("末速度 2500px/s 应当甩出惯性", tracker.isInertiaActive)
        assertTrue("第一次推进就该补齐格数", tracker.advanceInertia(158L))
        val afterAdvance = notches("wheel")
        assertTrue("惯性必须真的发出格数（抬手前 $beforeUp，100ms 后 $afterAdvance）", afterAdvance > beforeUp)
        // 600ms 上限：到点必须自己停住，否则表现是「内容自己在那儿滚」。
        tracker.advanceInertia(58L + WheelFeel.INERTIA_MAX_DURATION_MS + 5L)
        assertFalse("超过 600ms 不该还在走", tracker.isInertiaActive)
        assertFalse("停下之后不再发格", tracker.advanceInertia(58L + 5_000L))
    }

    /** 抬手惯性不许超过一屏（10 格）。 */
    @Test
    fun inertia_cappedAtOneScreen() {
        tracker.down(100f, 100f, 0L)
        tracker.down(100f, 100f, 10L, 2, 200f)
        tracker.move(100f, 160f, 2, 200f, 26L)    // 定性为滚动
        tracker.move(100f, 260f, 2, 200f, 42L)    // 100px/16ms = 6250px/s
        tracker.up(100f, 260f, 42L, 0)
        val beforeInertia = notches("wheel")
        tracker.advanceInertia(42L + WheelFeel.INERTIA_MAX_DURATION_MS)
        // 只数**惯性**这一段：手势本身那一甩也会出格，混在一起就说不清上限管的是谁。
        assertEquals(
            WheelFeel.INERTIA_MAX_NOTCHES,
            notches("wheel") - beforeInertia,
        )
    }

    /** 慢速挪完抬手：不该有惯性（轻放手指，内容应当立刻停住）。 */
    @Test
    fun inertia_notTriggeredBySlowRelease() {
        tracker.down(100f, 100f, 0L)
        tracker.down(100f, 100f, 10L, 2, 200f)
        tracker.move(100f, 160f, 2, 200f, 26L)    // 定性为滚动
        tracker.move(100f, 165f, 2, 200f, 76L)    // 5px/50ms = 100px/s < 400
        tracker.up(100f, 165f, 76L, 0)

        assertFalse("慢速抬手不该继续滚", tracker.isInertiaActive)
    }

    /** 抬手后再次触摸立刻停止惯性：手已经在画面上，内容还在走会「抢」不动。 */
    @Test
    fun inertia_stopsOnNextTouch() {
        tracker.down(100f, 100f, 0L)
        tracker.down(100f, 100f, 10L, 2, 200f)
        tracker.move(100f, 160f, 2, 200f, 26L)    // 定性为滚动
        tracker.move(100f, 240f, 2, 200f, 42L)    // 80px/16ms = 5000px/s
        tracker.up(100f, 240f, 42L, 0)
        assertTrue(tracker.isInertiaActive)

        tracker.down(300f, 300f, 70L)
        assertFalse("再次按下必须掐掉惯性", tracker.isInertiaActive)
        assertFalse("掐掉之后推进不发格", tracker.advanceInertia(500L))
    }

    /** 重新仲裁：判定为滚动后 200ms 内张开两指 → 改判缩放（不用抬手重来）。 */
    @Test
    fun reArbitration_withinWindowFlipsToZoom() {
        tracker.down(500f, 500f, 0L)
        tracker.down(500f, 500f, 10L, 2, 200f)
        tracker.move(500f, 560f, 2, 200f, 26L)     // 中点进度 1.2 → 定性滚动
        // 94ms 之后把两指张开到 600：间距进度 4.0，超过中点峰值 1.2 的两倍。
        tracker.move(500f, 560f, 2, 600f, 120L)

        assertEquals("应当改判为缩放（倍数 = 600/200）", 1, zoomFactors.size)
        assertEquals(3f, zoomFactors[0], 1e-4f)
        val afterFlip = events.size
        tracker.move(500f, 700f, 2, 600f, 140L)
        assertTrue("改判之后不许再发滚轮", events.drop(afterFlip).none { it.startsWith("wheel(") })
    }

    /** 重新仲裁的窗口是 200ms：超过之后即使张得再开也不许翻盘。 */
    @Test
    fun reArbitration_afterWindowStaysScroll() {
        tracker.down(500f, 500f, 0L)
        tracker.down(500f, 500f, 10L, 2, 200f)
        tracker.move(500f, 560f, 2, 200f, 26L)     // t=26 定性滚动
        tracker.move(500f, 560f, 2, 600f, 300L)    // 274ms 之后才张开

        assertTrue("超窗之后不该改判", zoomFactors.isEmpty())
    }

    /** 改判只给一次：翻过去之后再怎么变也不回来。 */
    @Test
    fun reArbitration_happensAtMostOnce() {
        tracker.down(500f, 500f, 0L)
        tracker.down(500f, 500f, 10L, 2, 200f)
        tracker.move(500f, 560f, 2, 200f, 26L)
        tracker.move(500f, 560f, 2, 600f, 120L)    // 改判为缩放
        assertEquals(1, zoomFactors.size)
        // 再缩回原来的间距并大幅平移中点：状态已是缩放，不许再回到滚动。
        tracker.move(500f, 900f, 2, 200f, 160L)
        assertFalse("改判过一次就锁死", events.any { it.startsWith("wheel(") })
    }

    /** 横向明显大于纵向：只发 hwheel，纵向一格都不许发。 */
    @Test
    fun axisDominant_horizontalDragEmitsNoVerticalWheel() {
        tracker.down(200f, 500f, 0L)
        tracker.down(200f, 500f, 10L, 2, 200f)
        tracker.move(215f, 500f, 2, 200f, 26L)     // 先定性为滚动（横向）
        // 之后横向一路走、纵向只漏 5px/帧：远端 Chrome 会把两轴都吃掉，纵向这一格就是「斜着飘」。
        var x = 215f
        var y = 500f
        var clock = 26L
        for (i in 1..10) {
            clock += 16
            x += 30f
            y += 5f
            tracker.move(x, y, 2, 200f, clock)
        }
        assertTrue("横向应当出格", notches("hwheel") > 0)
        assertEquals("横向明显占优时纵向一格都不该发", 0, notches("wheel"))
    }

    /** 纵向明显大于纵向：只发 wheel，横向一格都不许发。 */
    @Test
    fun axisDominant_verticalDragEmitsNoHWheel() {
        tracker.down(500f, 200f, 0L)
        tracker.down(500f, 200f, 10L, 2, 200f)
        tracker.move(500f, 215f, 2, 200f, 26L)
        var x = 500f
        var y = 215f
        var clock = 26L
        for (i in 1..10) {
            clock += 16
            x += 5f
            y += 30f
            tracker.move(x, y, 2, 200f, clock)
        }
        assertTrue("纵向应当出格", notches("wheel") > 0)
        assertEquals("纵向明显占优时横向一格都不该发", 0, notches("hwheel"))
    }

    // ---------- 捏合要连续两帧才定性（2026-11-28 真机：落地瞬间的间距尖峰会锁成缩放） ----------

    /**
     * 第二根手指落地时手还在沉降：头一帧的间距变化可以远超捏合阈值，而中点还没走。
     *
     * 旧口径在这一帧就把整条手势锁成缩放 —— 真机上这比「这次没滚起来」严重得多：
     * 倍数变成 1.0x 出头的某个值（界面按 %.1f 显示仍是 1.0x），随后 `isZoomed` 为真，
     * 双指拖动被路由成平移视口，而 1.004x 没有可挪余量，于是**之后整场会话都滚不动**。
     */
    @Test
    fun landingSpike_singleFramePinchDoesNotLockZoom() {
        twoFingersDown()                       // 间距 200，阈值：捏合 100、中点 50
        // 第一帧：间距瞬间 +120（进度 1.2）、中点只走 5（进度 0.1）—— 这就是落地那一压。
        tracker.move(205f, 105f, 2, 320f)
        // 之后手稳住了：间距不再变，中点匀速往下。
        tracker.move(205f, 165f, 2, 320f)
        tracker.move(205f, 265f, 2, 320f)
        tracker.up(205f, 265f, 30L, 0)

        assertTrue("落地尖峰不该锁成缩放", zoomFactors.isEmpty())
        assertTrue("这一划应当判成滚动，实际 $events", events.any { it.startsWith("wheel(") })
    }

    /** 捏合确实要连续两帧成立才算数：一帧尖峰之后回到阈值内，就不该定性。 */
    @Test
    fun zoom_needsTwoConsecutiveFrames() {
        twoFingersDown()
        tracker.move(200f, 100f, 2, 320f)   // 间距进度 1.2（第 1 帧）
        tracker.move(200f, 100f, 2, 230f)   // 退回到 0.3 → 连续帧中断
        assertTrue("一帧尖峰不是捏合", zoomFactors.isEmpty())

        tracker.move(200f, 100f, 2, 340f)   // 又回到 1.4（第 1 帧）
        tracker.move(200f, 100f, 2, 350f)   // 连续第 2 帧 → 定性
        assertEquals(1, zoomFactors.size)
    }

    // ---------- 真实噪声下的双指拖动（2026-11-28 用户报「双指拖动不出滚轮」） ----------

    /**
     * 真人双指拖动的注入夹具：60Hz、两指各自**独立**抖动、间距缓慢漂移、中点匀速前进。
     *
     * 为什么合成事件测不出来：NYCD-55 的夹具让两根手指对称、间距恒定，判据永远不会被间距抢走，
     * 于是 20/20 判滚动。真人不是这样 —— 两根手指属于同一只手却不可能完全同步，
     * 落地瞬间还会压一下；间距的变化和「刻意捏合」在头几帧长得一模一样。
     *
     * 噪声模型（全部确定性，无随机数，跑多少次都一样）：
     *   * 每根手指两条不同频率的正弦叠加，幅度 [jitterMm]（±1–3mm 是手抖与落地压感的量级）；
     *   * 间距另加 [driftDp] 峰峰的缓慢漂移（手指没刻意捏，但绝不会一丝不动）；
     *   * 中点匀速 600px，60Hz。
     */
    private fun noisyTwoFingerDrag(
        jitterMm: Float,
        driftDp: Float = 8f,
        density: Float = 2.75f,
        frames: Int = 60,
        travelPx: Float = 600f,
    ): List<String> {
        val mm = jitterMm * 6.299f * density
        val dp = { v: Float -> v * density }
        val halfSpan = dp(55f)
        val cx = 540f
        val cy = 1000f
        val log = mutableListOf<String>()
        val t = TouchGestureTracker(
            tapSlopPx = dp(TouchGestureTracker.DEFAULT_TAP_SLOP_DP),
            wheelStepPx = dp(TouchGestureTracker.DEFAULT_WHEEL_STEP_DP),
            pinchSlopPx = dp(TouchGestureTracker.DEFAULT_PINCH_SLOP_DP),
        )
        t.onWheel = { d, _, _ -> log += "wheel($d)" }
        t.onHWheel = { d, _, _ -> log += "hwheel($d)" }
        t.onZoom = { _, _, f -> log += "zoom($f)" }

        var clock = 0L
        // 第一根手指先落，第二根 ~90ms 后才落下：真人两只手不可能同时到。
        t.down(cx, cy - halfSpan, clock)
        clock += 90L
        // 第二根手指落下时传**两指中点**（真机就是这么算的）：曾经这里传成 cy+halfSpan，
        // 于是「中点位移」多了一个 151px 的常数偏移，滚动进度一路虚高，判据与真机不是一回事。
        t.down(cx, cy, clock, 2, 2f * halfSpan)
        val perFrame = travelPx / frames
        for (i in 1..frames) {
            clock += 16L
            val p = i.toFloat()
            // 两根手指各自的抖动：频率/相位都不同，幅度是正弦的峰值。
            val nA = (sin(p * 0.55f) * 0.6f + sin(p * 1.7f + 1.3f) * 0.4f) * mm
            val nB = (sin(p * 0.47f + 2.1f) * 0.6f + sin(p * 1.9f) * 0.4f) * mm
            val drift = sin(p * 0.12f) * dp(driftDp / 2f)
            val midY = cy + perFrame * p
            val yA = midY - halfSpan + nA + drift
            val yB = midY + halfSpan + nB + drift
            t.move(cx + (nA + nB) * 0.15f, (yA + yB) / 2f, 2, yB - yA, clock)
        }
        t.up(cx, cy + travelPx, clock, 0)
        return log
    }

    /** 均匀抖动 ±1mm：手指在同一只手里，间隔最多抖一点，这种「正常手」必须判成滚动。 */
    @Test
    fun realNoise_jitterOneMillimetre_scrollsInsteadOfZooming() {
        val log = noisyTwoFingerDrag(jitterMm = 1f)
        assertTrue("真实抖动 ±1mm 下应判滚动，实际 $log", log.any { it.startsWith("wheel(") })
        assertTrue("不该被判成缩放，实际 $log", log.none { it.startsWith("zoom(") })
        // 600px 中点是 218dp，40dp 一格 → 5 格左右；前几帧被判定前的位移按旧口径不补。
        assertTrue("600px 至少要出 3 格，实际 $log", log.count { it.startsWith("wheel(") } >= 3)
    }

    /** 落地压感 ±3mm：第二根手指落下时手还在沉降，头几帧的间距变化是噪声而不是捏合。 */
    @Test
    fun realNoise_jitterThreeMillimetres_scrollsInsteadOfZooming() {
        val log = noisyTwoFingerDrag(jitterMm = 3f)
        assertTrue("落地抖动 ±3mm 下仍应判滚动，实际 $log", log.any { it.startsWith("wheel(") })
        assertTrue("落地瞬态不该把整条手势锁成缩放，实际 $log", log.none { it.startsWith("zoom(") })
    }
    // ---------- 四指滚轮（2026-12-30：原三指通道改由四指接替，三指让给系统截屏） ----------

    /** 四指落下：中点 (200,100)，初始间距 200px（与双指夹具同一套数字）。 */
    private fun fourFingersDown(spanPx: Float = 200f) {
        tracker.down(100f, 100f, 0L)
        tracker.down(200f, 100f, 10L, 2, spanPx)
        tracker.down(200f, 100f, 20L, 3, TouchGestureTracker.NO_SPAN)
        tracker.down(200f, 100f, 30L, 4, TouchGestureTracker.NO_SPAN)
    }

    /** 四指中点位移按「40dp 一格」换算成滚轮，而且走的是四指通道、判成滚动。 */
    @Test
    fun fourFinger_centroidMapsToWheelNotches() {
        fourFingersDown()
        // 中点匀速下移 100px：夹具一格 = 100px；不给时间戳 = 按慢速步长（1.0 倍）。
        for (i in 1..10) {
            tracker.move(200f, 100f + i * 10f, 4, TouchGestureTracker.NO_SPAN)
        }
        assertEquals(1, notches("wheel"))
        assertEquals(0, notches("hwheel"))
        assertTrue("四指手势不该产生缩放", zoomFactors.isEmpty())
        val diag = tracker.diag()
        assertEquals(GestureChannel.FOUR, diag.channel)
        assertEquals(GestureVerdict.SCROLL, diag.verdict)
        assertEquals(1, diag.wheelNotches)
    }

    /** 四指时两指间距怎么变都不算捏合：间距不是这条通道的输入。 */
    @Test
    fun fourFinger_ignoresSpanChange() {
        fourFingersDown(200f)
        var clock = 30L
        // 中点几乎不动（共 12px），间距从 200px 拉到 600px —— 在双指里那是 3 倍缩放。
        for (i in 1..6) {
            clock += 16L
            tracker.move(200f, 100f + i * 2f, 4, 200f + i * 66f, clock)
        }
        assertTrue("四指的间距变化一律忽略", zoomFactors.isEmpty())
        assertTrue("四指不平移视口", pans.isEmpty())
        assertEquals("只走了 12px，不到一格", 0, notches("wheel"))
    }

    /** 四指抬起一根剩三指、再剩两指：本场手势内**不重开**双指判定，全抬之后才恢复。 */
    @Test
    fun fourFinger_dropToThreeOrTwoDoesNotRestartTwoFingerDecision() {
        fourFingersDown()
        for (i in 1..10) {
            tracker.move(200f, 100f + i * 10f, 4, TouchGestureTracker.NO_SPAN)
        }
        assertEquals(1, notches("wheel"))
        val beforeCount = events.size

        // 剩三指：仍在四指通道的闩锁里，三指本身不得开启任何语义。
        tracker.up(200f, 200f, 300L, 3)
        tracker.move(600f, 700f, 3, 500f, 310L)
        assertEquals("四指手势内不许重开三指/双指判定", beforeCount, events.size)

        // 再抬一根剩两指：两指中点跳到远处、间距也大变：若在这里重开双指判定，这一帧就会判成滚动或缩放。
        tracker.up(600f, 700f, 320L, 2)
        tracker.move(600f, 700f, 2, 500f, 330L)
        assertEquals("四指手势内不许重开双指判定", beforeCount, events.size)
        assertTrue("更不许中途变成缩放", zoomFactors.isEmpty())

        // 再抬一根剩单指：也不许退化成光标移动。
        tracker.up(600f, 700f, 340L, 1)
        tracker.move(600f, 700f, 1, TouchGestureTracker.NO_SPAN, 360L)
        assertEquals(beforeCount, events.size)
        assertEquals(GestureChannel.FOUR, tracker.diag().channel)

        // 全部抬起：闩锁清掉，新的一场双指手势恢复正常。
        tracker.up(600f, 700f, 380L, 0)
        assertEquals(GestureChannel.NONE, tracker.diag().channel)
        events.clear()
        tracker.down(100f, 100f, 500L)
        tracker.down(200f, 100f, 510L, 2, 200f)
        for (i in 1..20) {
            tracker.move(200f, 100f + i * 10f, 2, 200f)
        }
        // 越过阈值那 50px 不计入滚动（双指本来就这样：定性当帧把起点重置到当前点），
        // 200px 里剩下的 150px 换格；这里要证的是「闩锁清掉了」，不是精确格数。
        assertTrue("全抬之后双指滚动必须恢复（实际 ${notches("wheel")} 格）", notches("wheel") >= 1)
    }

    /** 四指同样单轴优先：横向为主的划动只发 hwheel。 */
    @Test
    fun fourFinger_horizontalDominantEmitsOnlyHWheel() {
        fourFingersDown()
        // 每帧横 10px、纵 1px：横 120px 纵 12px，比值 10 → 只走横向。
        for (i in 1..12) {
            tracker.move(200f + i * 10f, 100f + i, 4, TouchGestureTracker.NO_SPAN)
        }
        assertEquals(1, notches("hwheel"))
        assertEquals("横向主导时纵向一个字都不发", 0, notches("wheel"))
    }

    /** 四指中途变五指：仍属同一滚轮通道，照常换算滚轮，不重开判定。 */
    @Test
    fun fourFinger_fiveFingersStayInWheelChannel() {
        fourFingersDown()
        // 先越过启动阈值：中点下移 60px。
        for (i in 1..6) {
            tracker.move(200f, 100f + i * 10f, 4, TouchGestureTracker.NO_SPAN)
        }
        // 第五根手指落下（down 事件带 pointers=5）：同一场四指滚轮重新起算，仍走同一通道。
        tracker.down(200f, 200f, 40L, 5, TouchGestureTracker.NO_SPAN)
        for (i in 1..20) {
            tracker.move(200f, 200f + i * 10f, 5, TouchGestureTracker.NO_SPAN)
        }
        assertTrue("五指必须继续走四指滚轮通道（实际 ${notches("wheel")} 格）", notches("wheel") >= 2)
        assertTrue("五指仍是四指滚轮通道，不许缩放", zoomFactors.isEmpty())
        assertEquals(GestureChannel.FOUR, tracker.diag().channel)
        tracker.up(200f, 400f, 600L, 0)
        assertEquals(GestureChannel.NONE, tracker.diag().channel)
    }

    /** 四指滚轮也有抬手惯性：末速度够快 → 抬手后继续出格，并在 600ms 内自己停住。 */
    @Test
    fun fourFinger_inertia_afterQuickFlickKeepsEmittingThenStops() {
        fourFingersDown()
        tracker.move(200f, 160f, 4, TouchGestureTracker.NO_SPAN, 46L)   // +60 > 50 → 定性为滚动
        tracker.move(200f, 200f, 4, TouchGestureTracker.NO_SPAN, 62L)   // 40px/16ms = 2500px/s
        tracker.move(200f, 240f, 4, TouchGestureTracker.NO_SPAN, 78L)
        val beforeUp = notches("wheel")
        tracker.up(200f, 240f, 78L, 0)

        assertTrue("末速度 2500px/s 应当甩出惯性", tracker.isInertiaActive)
        assertTrue("第一次推进就该补齐格数", tracker.advanceInertia(178L))
        val afterAdvance = notches("wheel")
        assertTrue("惯性必须真的发出格数（抬手前 $beforeUp，100ms 后 $afterAdvance）", afterAdvance > beforeUp)
        // 600ms 上限：到点必须自己停住，否则表现是「内容自己在那儿滚」。
        tracker.advanceInertia(78L + WheelFeel.INERTIA_MAX_DURATION_MS + 5L)
        assertFalse("超过 600ms 不该还在走", tracker.isInertiaActive)
        assertFalse("停下之后不再发格", tracker.advanceInertia(78L + 5_000L))
    }

    // ---------- 三指让给系统截屏：不拦截、不产生任何语义（2026-12-30） ----------

    /** 三指落下：中点 (200,100)，初始间距 200px（与四指夹具同一套数字）。 */
    private fun threeFingersDown() {
        tracker.down(100f, 100f, 0L)
        tracker.down(200f, 100f, 10L, 2, 200f)
        tracker.down(200f, 100f, 20L, 3, TouchGestureTracker.NO_SPAN)
    }

    /** 三指轻触（快速全抬）不产生任何回调：不点左/右键、不发中键、不滚、不缩放。 */
    @Test
    fun threeFingerTap_emitsNothing() {
        threeFingersDown()
        // 3 → 2 → 1 → 0，全抬在 400ms 之内：过去这是中键单击，现在必须一声不响。
        tracker.up(200f, 100f, 150L, 2)
        tracker.up(200f, 100f, 160L, 1)
        tracker.up(200f, 100f, 170L, 0)

        assertTrue("三指轻触不许发任何按键/滚轮/缩放，实际 $events", events.isEmpty())
        assertTrue("三指不许缩放", zoomFactors.isEmpty())
        assertTrue("三指不许平移视口", pans.isEmpty())
        assertEquals("全抬后通道必须回到空", GestureChannel.NONE, tracker.diag().channel)
        assertEquals("全抬后不能卡在非空状态", GestureVerdict.IDLE, tracker.diag().verdict)

        // 全抬之后单指 tap 照常工作（证明没有卡在中间状态）。
        tracker.down(100f, 100f, 1000L)
        tracker.up(100f, 100f, 1100L, 0)
        assertEquals(listOf("Left:down@(100.0,100.0)", "Left:up@(100.0,100.0)"), events)
    }

    /** 三指拖动不产生滚轮/横向滚轮/缩放；中途剩两指也不重开双指判定。 */
    @Test
    fun threeFingerDrag_emitsNoWheelOrZoom() {
        threeFingersDown()
        // 纵向大位移（过去会滚好几格）+ 横向位移 + 间距大改（过去双指里是捏合）。
        for (i in 1..12) {
            tracker.move(200f + i * 8f, 100f + i * 20f, 3, 200f + i * 30f, 20L + i * 16L)
        }
        assertEquals("三指拖动期间不许进入任何通道", GestureChannel.NONE, tracker.diag().channel)
        tracker.up(296f, 340f, 220L, 2)
        // 剩两指：中点继续走、间距变化 —— 若重开双指判定就会判成滚动或缩放。
        for (i in 1..6) {
            tracker.move(296f + i * 10f, 340f + i * 15f, 2, 500f + i * 20f, 230L + i * 16L)
        }
        tracker.up(356f, 430f, 330L, 1)
        tracker.move(356f, 430f, 1, TouchGestureTracker.NO_SPAN, 340L)
        tracker.up(356f, 430f, 350L, 0)

        assertTrue("三指拖动不许发任何按键/滚轮，实际 $events", events.isEmpty())
        assertTrue("三指不许发横向滚轮", notches("hwheel") == 0)
        assertTrue("三指不许缩放", zoomFactors.isEmpty())
        assertTrue("三指不许平移视口", pans.isEmpty())
        assertEquals(GestureChannel.NONE, tracker.diag().channel)

        // 全抬后双指滚轮恢复（没有卡在三指静默闩锁里）。
        events.clear()
        tracker.down(100f, 100f, 1000L)
        tracker.down(200f, 100f, 1010L, 2, 200f)
        for (i in 1..20) {
            tracker.move(200f, 100f + i * 10f, 2, 200f)
        }
        assertTrue("全抬之后双指滚动必须恢复（实际 ${notches("wheel")} 格）", notches("wheel") >= 1)
    }

    /** 双指滚动途中第三指落下（系统截屏抢事件前的几帧）：立即静默，不继续滚、不发点击。 */
    @Test
    fun threeFingerDuringTwoFingerScroll_goesSilent() {
        tracker.down(100f, 100f, 0L)
        tracker.down(200f, 100f, 10L, 2, 200f)
        tracker.move(200f, 160f, 2, 200f, 26L)   // 越过阈值 → 双指滚动
        tracker.move(200f, 200f, 2, 200f, 42L)
        val beforeCount = events.size
        // 第三指落下：转静默，之后三指/两指怎么动都不再发帧。
        tracker.down(200f, 100f, 58L, 3, TouchGestureTracker.NO_SPAN)
        for (i in 1..6) {
            tracker.move(200f, 200f + i * 20f, 3, TouchGestureTracker.NO_SPAN, 58L + i * 16L)
        }
        tracker.up(200f, 320f, 170L, 2)
        tracker.move(200f, 400f, 2, 500f, 190L)
        tracker.up(200f, 400f, 210L, 0)

        assertEquals("三指落下后不许再发任何帧", beforeCount, events.size)
        assertTrue(
            "三指不许补中键/左键/右键，实际 $events",
            events.none { it.startsWith("Middle:") || it.startsWith("Left:") || it.startsWith("Right:") },
        )
        assertEquals(GestureChannel.NONE, tracker.diag().channel)

        // 全抬后双指恢复。
        events.clear()
        tracker.down(100f, 100f, 1000L)
        tracker.down(200f, 100f, 1010L, 2, 200f)
        for (i in 1..20) {
            tracker.move(200f, 100f + i * 10f, 2, 200f)
        }
        assertTrue("全抬之后双指滚动必须恢复（实际 ${notches("wheel")} 格）", notches("wheel") >= 1)
    }

    // ---------- 交互体系 v2：方向锁定 / 灵敏度 / 死区 / 单击上限 ----------

    /** 灵敏度乘在位移上：同样 50px，灵敏度 2.0 等于走了 100px（一格的量）。 */
    @Test
    fun wheelSensitivity_scalesDisplacementBeforeNotch() {
        tracker.wheelSensitivity = 2f
        twoFingersDown()
        tracker.move(200f, 200f, 2, 200f)   // 中点下移 100px（≥50 判滚动）
        tracker.move(200f, 250f, 2, 200f)   // 再 50px：×2 = 100px = 一格
        assertEquals(1, notches("wheel"))
    }

    /** 灵敏度上下限被夹住：滑杆给到 10 也只会是 3.0。 */
    @Test
    fun wheelSensitivity_isClampedToRange() {
        tracker.wheelSensitivity = 10f
        assertEquals(TouchGestureTracker.MAX_WHEEL_SENSITIVITY, tracker.wheelSensitivity, 1e-6f)
        tracker.wheelSensitivity = 0.1f
        assertEquals(TouchGestureTracker.MIN_WHEEL_SENSITIVITY, tracker.wheelSensitivity, 1e-6f)
    }

    /** 方向锁定：偏离主轴 20° 以内（比值 > tan70°）锁单轴，锁定后不再翻盘。 */
    @Test
    fun directionLock_locksSingleAxisAndKeepsIt() {
        twoFingersDown()
        // 起步：横每帧 10px、纵每帧 1.7px（比值 6 > 2.75）→ 锁横向。
        for (i in 1..24) tracker.move(200f + i * 10f, 100f + i * 1.7f, 2, 200f)
        // 后半段纵向抖得更厉害（纵每帧 8px），锁定不该被翻掉。
        for (i in 1..6) tracker.move(440f + i * 2f, 140f + i * 8f, 2, 200f)
        assertEquals(0, notches("wheel"))
        assertTrue("锁定横向之后纵向一格都不该发", notches("hwheel") >= 1)
    }

    /** 斜着划（比值接近 1）允许两轴同发：方向锁定的死区只拦「明显偏轴」的抖动。 */
    @Test
    fun directionLock_diagonalEmitsBothAxes() {
        twoFingersDown()
        // 横纵同量：比值 1 < 2.75 → 不锁单轴，两轴各走各的。
        for (i in 1..24) tracker.move(200f + i * 10f, 100f + i * 10f, 2, 200f)
        assertTrue("斜划应当两轴都发（实际 wheel=${notches("wheel")} hwheel=${notches("hwheel")}）",
            notches("wheel") >= 1 && notches("hwheel") >= 1)
    }

    /** 5dp 死区：间距变化 4px 在死区里（进度 0），跨过 5px 才开始算进度。 */
    @Test
    fun pinchDeadZone_delaysDecision() {
        val zoned = TouchGestureTracker(
            tapSlopPx = 12f, wheelStepPx = 40f, pinchSlopPx = 24f, pinchDeadZonePx = 5f,
        )
        val zooms = mutableListOf<Float>()
        zoned.onZoom = { _, _, f -> zooms += f }
        zoned.down(0f, 0f, 0L)
        zoned.down(0f, 0f, 10L, 2, 100f)
        // 间距 100 → 104：变化 4 < 5 死区 → 进度 0，不该定性成捏合。
        zoned.move(0f, 0f, 2, 104f)
        zoned.move(0f, 0f, 2, 104f)
        assertTrue("死区内的间距变化不算捏合", zooms.isEmpty())
        // 100 → 140：变化 40，减掉死区 35 → 进度 35/24 > 1，连续两帧后定性。
        zoned.move(0f, 0f, 2, 140f)
        zoned.move(0f, 0f, 2, 140f)
        assertFalse(zooms.isEmpty())
    }

    /** 缩放是**比值**：所有增量倍数连乘 = 末间距 / 起手间距（不是逐帧累加的位移）。 */
    @Test
    fun zoomFactors_multiplyToFinalRatio() {
        twoFingersDown()
        tracker.move(200f, 100f, 2, 300f)
        tracker.move(200f, 100f, 2, 420f)
        tracker.move(200f, 100f, 2, 500f)
        val product = zoomFactors.fold(1f) { acc, f -> acc * f }
        assertEquals(500f / 200f, product, 1e-4f)
    }

    /**
     * 单击的分界就是长按阈值（400ms）：250ms 抬起仍是**左键单击**，不是右键。
     *
     * 曾经按交互稿把上限写成 200ms，于是 200–400ms 那一下既不满足「≤200ms 单击」也没到长按，
     * 掉进长按兜底变成右键 —— 慢手用户点一下弹右键菜单。2026-11-28 由 Captain 拍板撤回。
     */
    @Test
    fun tap_shorterThanLongPressThresholdIsAClick() {
        tracker.down(100f, 100f, 0L)
        tracker.up(100f, 100f, 250L)
        assertEquals(
            listOf("Left:down@(100.0,100.0)", "Left:up@(100.0,100.0)"),
            events,
        )
        // 同一处 250ms 若是**按满** 400ms 才抬手，仍然是长按兜底的右键。
        events.clear()
        tracker.down(300f, 300f, 1000L)
        tracker.up(300f, 300f, 1450L)
        assertEquals(
            listOf("Right:down@(300.0,300.0)", "Right:up@(300.0,300.0)"),
            events,
        )
    }

    // ---------- 四指轻触 = 中键单击（原三指轻触，2026-12-30 改四指） ----------

    /**
     * 四指落下后原地全部抬起（阈值内）= 中键单击。
     *
     * 落点取**抬起时的四指中点**：四指手势的位置输入本来就只有中点这一个量，
     * 拿某一根手指的坐标会让「中键点到哪儿」取决于哪根手指先落。
     */
    @Test
    fun fourFingerTap_emitsMiddleClick() {
        fourFingersDown()
        // 四指全部抬起：4 → 3 → 2 → 1 → 0，第四指落下 30ms、全抬 190ms，远在 400ms 之内。
        tracker.up(200f, 100f, 160L, 3)
        tracker.up(200f, 100f, 170L, 2)
        tracker.up(200f, 100f, 180L, 1)
        tracker.up(200f, 100f, 190L, 0)

        assertEquals(
            listOf("Middle:down@(200.0,100.0)", "Middle:up@(200.0,100.0)"),
            events,
        )
    }

    /**
     * 轻触期间那点微动也算「中点位移」，落点跟着走到抬起时的中点（仍远在 12dp 阈值内）。
     *
     * 这一条同时钉住「阈值之内不转滚轮」：走了 5px 一个滚轮格都不该发。
     */
    @Test
    fun fourFingerTap_landsAtCentroidWhenLifted() {
        fourFingersDown()
        tracker.move(205f, 100f, 4, TouchGestureTracker.NO_SPAN, 60L)
        tracker.up(205f, 100f, 200L, 0)

        assertEquals(
            listOf("Middle:down@(205.0,100.0)", "Middle:up@(205.0,100.0)"),
            events,
        )
    }

    /**
     * 四指拖动一旦越过启动阈值就转滚轮，抬手**不再**补一次中键单击。
     *
     * 这是四指轻触与「四指滚轮」共存的那条线：位移是唯一的判据，
     * 越过之后这场手势只剩滚轮一种结局（与双指定性后锁死同一个道理）。
     */
    @Test
    fun fourFingerDragBeyondSlop_emitsWheelAndNoMiddle() {
        fourFingersDown()
        // 中点下移 100px > 50px 阈值：越过之后每帧都进滚动通道。
        for (i in 1..10) tracker.move(200f, 100f + i * 10f, 4, TouchGestureTracker.NO_SPAN)
        tracker.up(200f, 200f, 300L, 0)

        assertTrue("四指拖动必须照旧滚轮（实际 $events）", notches("wheel") >= 1)
        assertTrue("越过阈值之后不许再补中键", events.none { it.startsWith("Middle:") })
    }

    /**
     * 四指按住超过长按阈值（400ms）再抬起：**不发**中键。
     *
     * 「轻触」这个词本身就有时长含义：按住四指半秒是「按住」而不是「点一下」，
     * 上限沿用长按阈值（判定器里只有这一个时间常量，不另造一个）。
     */
    @Test
    fun fourFingerHoldBeyondLongPress_emitsNothing() {
        fourFingersDown()
        tracker.up(200f, 100f, 500L, 3)
        tracker.up(200f, 100f, 520L, 2)
        tracker.up(200f, 100f, 540L, 1)
        tracker.up(200f, 100f, 560L, 0)

        assertTrue("按过 400ms 就不算轻触，实际 $events", events.isEmpty())
    }

    /** 四指轻触在任何双指路由下都发中键：四指通道不与任何手势竞争。 */
    @Test
    fun fourFingerTap_emitsMiddleRegardlessOfPanMode() {
        tracker.twoFingerPansViewport = true
        fourFingersDown()
        tracker.up(200f, 100f, 160L, 3)
        tracker.up(200f, 100f, 170L, 2)
        tracker.up(200f, 100f, 180L, 1)
        tracker.up(200f, 100f, 190L, 0)

        assertEquals(
            listOf("Middle:down@(200.0,100.0)", "Middle:up@(200.0,100.0)"),
            events,
        )
    }

    /** 手势被取消（ACTION_CANCEL）时四指轻触作废：不许在取消路径上补发中键。 */
    @Test
    fun fourFingerTap_cancelledEmitsNothing() {
        fourFingersDown()
        tracker.cancel()
        assertTrue("取消不许补中键，实际 $events", events.isEmpty())
        assertEquals(GestureChannel.NONE, tracker.diag().channel)
    }

    // ---------- 锁存键下的单指拖动（工具条「按住中键」） ----------

    /**
     * 中键锁存期间：单指拖动**不再补发第二个 Middle down**，只发位移。
     *
     * 为什么不能再发一次：锁存按钮按下时已经把 Middle down 发出去了，远端此刻就是「按住中键」。
     * 拖动手势要的是「按住的那个键 + 位移」，再补一对 down/up 会让远端收到两个 down 一个 up
     * （键位计数对不上），而且 during-drag 的 up 会把用户正按着的键提前放掉。
     * 所以拖动只负责「位移跟随」，键由锁存那一份状态持有 —— 与左键锁存的现有行为同构。
     */
    @Test
    fun middleLatch_dragEmitsMovesAndNoSecondMiddleDown() {
        tracker.latchedButton = TouchGestureTracker.BUTTON_MIDDLE
        tracker.down(100f, 100f, 0L)
        tracker.move(200f, 100f, 1, TouchGestureTracker.NO_SPAN, 16L)   // 越过 50px → 拖动
        tracker.move(250f, 100f, 1, TouchGestureTracker.NO_SPAN, 32L)
        tracker.up(250f, 100f, 48L, 0)

        assertEquals("拖动只发位移，不发任何按键帧", listOf("move(100.0,0.0)", "move(50.0,0.0)"), events)
        assertTrue("位移必须跟随手指（实际 $tracks）", tracks.size >= 3)
        assertEquals(
            "拖动挂在锁存的那个键上（不是自己另按一个）",
            TouchGestureTracker.BUTTON_MIDDLE,
            tracker.latchedButton,
        )
    }

    /** 中键锁存期间的单指轻触仍然发**左键**单击（与「按住左键」锁存的现有行为对齐）。 */
    @Test
    fun middleLatch_tapStillClicksLeft() {
        tracker.latchedButton = TouchGestureTracker.BUTTON_MIDDLE
        tracker.down(100f, 100f, 0L)
        tracker.up(100f, 100f, 100L, 0)

        assertEquals(listOf("Left:down@(100.0,100.0)", "Left:up@(100.0,100.0)"), events)
    }

    /**
     * 锁存期间**不武装长按**：长按那套语义（抬手右键 / 移动补左键）会按出第二个键。
     *
     * 远端已经有一个键被锁住时再按一个，就是「不许出现两个键同时被锁」的另一面 ——
     * 锁存状态下的慢手拖动必须仍然是那个锁存键的拖动。
     */
    @Test
    fun middleLatch_longPressDoesNotArmSecondButton() {
        tracker.latchedButton = TouchGestureTracker.BUTTON_MIDDLE
        tracker.down(100f, 100f, 0L)
        assertFalse("锁存按住时长按不许成立", tracker.longPressFired())

        tracker.move(200f, 100f, 1, TouchGestureTracker.NO_SPAN, 16L)
        tracker.up(200f, 100f, 32L, 0)
        assertTrue("不许补左键按下/抬起，实际 $events", events.none { it.startsWith("Left:") })
        assertTrue("更不许补右键", events.none { it.startsWith("Right:") })
    }

    /** 解除锁存后长按语义恢复：同一套输入又回到「右键单击」。 */
    @Test
    fun latchReleased_longPressStillClicksRight() {
        tracker.latchedButton = TouchGestureTracker.BUTTON_MIDDLE
        tracker.latchedButton = null
        tracker.down(100f, 100f, 0L)
        assertTrue(tracker.longPressFired())
        tracker.up(100f, 100f, 500L, 0)
        assertEquals(listOf("Right:down@(100.0,100.0)", "Right:up@(100.0,100.0)"), events)
    }

}
