package com.nycdesk.app.input

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test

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
        )
        // onMove 交的是**位移增量**（dx, dy），不是触点坐标。变量名用 d 提醒这一点，
        // 曾经这里写成 { x, y -> } 并在断言里填 60/120 这种绝对坐标，掩盖了真实缺陷。
        tracker.onMove = { dx, dy -> events += "move($dx,$dy)" }
        tracker.onTrack = { x, y -> tracks += "track($x,$y)" }
        tracker.onButton = { button, x, y, down ->
            events += "$button:${if (down) "down" else "up"}@($x,$y)"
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
    fun twoFingerDrag_whenZoomed_pansViewportWithoutWheelOrTrack() {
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
        assertEquals("平移期间不许挪光标", listOf("track(100.0,100.0)"), tracks)
    }

    @Test
    fun twoFingerDrag_whenZoomed_neverEmitsCursorMove() {
        tracker.twoFingerPansViewport = true
        twoFingersDown()
        tracker.move(200f, 160f, 2, 200f)
        tracker.move(260f, 200f, 2, 200f)

        assertFalse("平移视口不该发相对位移", events.any { it.startsWith("move(") })
    }

    @Test
    fun twoFingerPinch_whenZoomed_stillZoomsNotPans() {
        tracker.twoFingerPansViewport = true
        twoFingersDown()
        tracker.move(200f, 100f, 2, 300f)   // 间距 200→300，越过 100px 阈值

        assertEquals(1, zoomFactors.size)
        assertTrue("捏合优先于平移", pans.isEmpty())
    }

    @Test
    fun singleFinger_whenZoomed_stillDrivesCursor() {
        // 缺陷 A 的判定表：放大与否都只影响双指路由，单指永远是远端光标。
        tracker.twoFingerPansViewport = true
        tracker.down(10f, 20f, 0L)
        tracker.move(70f, 20f)   // 60px ≥ 50 → 拖动
        tracker.move(90f, 30f)
        tracker.up(90f, 30f, 90L)

        assertTrue("单指平移视口是旧行为（缩放后光标不跟随）", pans.isEmpty())
        assertEquals(
            listOf("track(10.0,20.0)", "track(70.0,20.0)", "track(90.0,30.0)"),
            tracks,
        )
        assertEquals(listOf("move(60.0,0.0)", "move(20.0,10.0)"), events)
    }

    @Test
    fun singleFinger_whenNotZoomed_drivesCursor() {
        tracker.twoFingerPansViewport = false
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
        tracker.move(200f, 100f, 2, 300f)   // 间距 200→300，越过 100px 阈值
        tracker.move(200f, 100f, 2, 400f)   // 再放大 100px
        tracker.up(200f, 100f, 20L, 1)
        tracker.up(200f, 100f, 30L, 0)

        assertEquals(2, zoomFactors.size)
        // 第一次要把「判定前已经发生的间距变化」一次性补上（否则画面会跳一下）。
        assertEquals(1.5f, zoomFactors[0], 1e-4f)
        assertEquals(400f / 300f, zoomFactors[1], 1e-4f)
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
}
