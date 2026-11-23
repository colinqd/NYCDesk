// 本文件曾是 G-CAD-0 的**探针骨架**（本机没有 MSVC + Windows SDK 时，只能先把调用顺序写成注释）。
// 骨架已经被真实实现取代，不要再往这里加代码。
//
// 探针现在在这里：`tests/hil/gcad0/probe/win_capture_probe.cpp`
//   * 真实调用 native/win_media 的平台实现（链接 nycdesk_win_media.lib），不是另一份复制；
//   * 支持 `--level wgc-display|dxgi|gdi|wgc-window`、`--frames N`、`--no-stimulus`、
//     `--wake`、`--diagnose`，输出一行 JSON + 一张 32 位 BMP；
//   * 黑帧/亮度判定复用 `native/common/src/black_frame.cpp`（阈值只有一份）。
// 构建：`bash tools/build/build_win_media.sh`（MSVC，`/W4 /WX`）。
//
// 之所以保留这个文件而不是删掉：`tests/hil/gcad0/README.md`、`capture_matrix.md` 与历史报告
// 都按文件名引用它；删掉会让那些记录出现悬空引用。保留成一句「去哪找」的指路牌最省事，
// 也避免同一份探针逻辑存在两处（那正是复制工程的老毛病）。
//
// 骨架里那些**坑位说明**（黄色边框授权、窗口最小化仍出帧、`WDA_EXCLUDEFROMCAPTURE`、
// 全屏独占会换句柄、窗口 item 的 Size 是逻辑像素）没有丢：已经写进
// `probe/win_capture_probe.cpp` 的头注释与 `reports/stage-c-gcad0-local.md` 的对应小节。
