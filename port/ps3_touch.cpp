/*
 * On-screen controls (Android) into cellPad's port 0.
 *
 * TouchPad.java sends the control state over JNI; this file converts it to
 * CELL_PAD_CTRL_* bits and exposes it through cellPad_set_host_input(), the
 * toolkit's port-0 host-input hook (the same one the desktop mouse/keyboard
 * path uses). Adapted from the PES 2013 recomp port (MIT, Erik Martins).
 */
#ifdef __ANDROID__
#include "ps3_touch.h"
#include "cellPad.h"
#include <jni.h>
#include <atomic>
#include <cstdint>

namespace {
std::atomic<uint32_t> s_buttons{0};
std::atomic<int32_t> s_lx{128}, s_ly{128}, s_rx{128}, s_ry{128}, s_l2{0}, s_r2{0};

/* SDL_GameControllerButton bits from TouchPad.java (A=0, B=1, X=2, Y=3,
 * BACK=4, START=6, L1=9, R1=10, UP=11, DOWN=12, LEFT=13, RIGHT=14, plus the
 * port's pseudo L2=30 / R2=31). */
int host_input(void*, int focused, CellPadHostInput* out)
{
    if (!focused) return 0;
    const uint32_t b = s_buttons.load(std::memory_order_relaxed);
    const int32_t lx = s_lx.load(std::memory_order_relaxed);
    const int32_t ly = s_ly.load(std::memory_order_relaxed);
    const int32_t rx = s_rx.load(std::memory_order_relaxed);
    const int32_t ry = s_ry.load(std::memory_order_relaxed);
    const int32_t l2 = s_l2.load(std::memory_order_relaxed);
    const int32_t r2 = s_r2.load(std::memory_order_relaxed);
    out->buttons = (u16)b;
    out->lx = (u8)lx; out->ly = (u8)ly;
    out->rx = (u8)rx; out->ry = (u8)ry;
    out->l2 = (u8)l2; out->r2 = (u8)r2;
    return b != 0 || l2 || r2 || lx != 128 || ly != 128 || rx != 128 || ry != 128;
}
}  // namespace

extern "C" void ps3_touch_register(void)
{
    cellPad_set_host_input(host_input, nullptr);
}

extern "C" JNIEXPORT void JNICALL
Java_io_github_dragonscrownps3_TouchPad_nativeState(
    JNIEnv*, jclass, jint buttons, jint lx, jint ly, jint rx, jint ry, jint l2, jint r2)
{
    auto bit = [buttons](int n) { return (buttons >> n) & 1; };
    uint32_t b = 0;
    if (bit(0))  b |= CELL_PAD_CTRL_CROSS;
    if (bit(1))  b |= CELL_PAD_CTRL_CIRCLE;
    if (bit(2))  b |= CELL_PAD_CTRL_SQUARE;
    if (bit(3))  b |= CELL_PAD_CTRL_TRIANGLE;
    if (bit(4))  b |= CELL_PAD_CTRL_SELECT;
    if (bit(6))  b |= CELL_PAD_CTRL_START;
    if (bit(9))  b |= CELL_PAD_CTRL_L1;
    if (bit(10)) b |= CELL_PAD_CTRL_R1;
    if (bit(11)) b |= CELL_PAD_CTRL_UP;
    if (bit(12)) b |= CELL_PAD_CTRL_DOWN;
    if (bit(13)) b |= CELL_PAD_CTRL_LEFT;
    if (bit(14)) b |= CELL_PAD_CTRL_RIGHT;
    if (bit(30) || l2 >= 128) b |= CELL_PAD_CTRL_L2;
    if (bit(31) || r2 >= 128) b |= CELL_PAD_CTRL_R2;
    auto clamp = [](jint v, int lo, int hi) {
        return (int32_t)(v < lo ? lo : v > hi ? hi : v);
    };
    s_buttons.store(b, std::memory_order_relaxed);
    /* SDL axes are -32768..32767 (Y down); PS3 sticks are 0..255, 128 centre. */
    s_lx.store(128 + (clamp(lx, -32768, 32767) * 127) / 32768, std::memory_order_relaxed);
    s_ly.store(128 + (clamp(ly, -32768, 32767) * 127) / 32768, std::memory_order_relaxed);
    s_rx.store(128 + (clamp(rx, -32768, 32767) * 127) / 32768, std::memory_order_relaxed);
    s_ry.store(128 + (clamp(ry, -32768, 32767) * 127) / 32768, std::memory_order_relaxed);
    s_l2.store(clamp(l2, 0, 255), std::memory_order_relaxed);
    s_r2.store(clamp(r2, 0, 255), std::memory_order_relaxed);
}

extern "C" JNIEXPORT jint JNICALL
Java_io_github_dragonscrownps3_TouchPad_nativeAttach(JNIEnv*, jclass)
{
    return 1;
}

extern "C" JNIEXPORT void JNICALL
Java_io_github_dragonscrownps3_TouchPad_nativeDetach(JNIEnv*, jclass)
{
    s_buttons.store(0, std::memory_order_relaxed);
    s_lx.store(128, std::memory_order_relaxed); s_ly.store(128, std::memory_order_relaxed);
    s_rx.store(128, std::memory_order_relaxed); s_ry.store(128, std::memory_order_relaxed);
    s_l2.store(0, std::memory_order_relaxed); s_r2.store(0, std::memory_order_relaxed);
}
#endif
