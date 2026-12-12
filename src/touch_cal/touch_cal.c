/*
 * Freestanding aarch64 touchscreen calibration utility for AutoChips/Forfan
 * head units exposing /proc/forfan_touch_ctrl (ioctl 0x752).
 *
 * Transformation applied by kernel driver:
 *   x' = (cal[0] + cal[1]*x + cal[2]*y) / cal[6]
 *   y' = (cal[3] + cal[4]*x + cal[5]*y) / cal[6]
 *
 * Usage on Massimo T-Boss 550 (1024x600, X-axis mirrored):
 *   touch_cal 1024 -1 0 0 0 1 1 0
 */

typedef unsigned long u64;
typedef long i64;
typedef unsigned short u16;
typedef int i32;

__attribute__((naked, noinline))
static i64 sc7(u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5, u64 n) {
    __asm__ volatile("mov x8, x6\nsvc #0\nret\n");
}

#define SC(n, a0, a1, a2, a3, a4, a5) \
    sc7((u64)(a0),(u64)(a1),(u64)(a2),(u64)(a3),(u64)(a4),(u64)(a5),(u64)(n))

struct touch_cal {
    u16 w, h;
    i32 cal[7];
    u16 vx, vy;
    i32 swap;
};

static i32 parse_i32(const char *s) {
    i32 neg = 0, v = 0;
    if (*s == '-') { neg = 1; s++; }
    while (*s >= '0' && *s <= '9') { v = v * 10 + (*s - '0'); s++; }
    return neg ? -v : v;
}

__attribute__((naked)) void _start(void) {
    __asm__ volatile("mov x0, sp\nb c_main\n");
}

void c_main(u64 *sp) {
    u64 argc = sp[0];
    char **argv = (char **)&sp[1];
    struct touch_cal tc;
    tc.w = 1024; tc.h = 600;
    tc.cal[0] = 1024; tc.cal[1] = -1; tc.cal[2] = 0;
    tc.cal[3] = 0;    tc.cal[4] = 0;  tc.cal[5] = 1;
    tc.cal[6] = 1;
    tc.vx = 1024; tc.vy = 600; tc.swap = 0;

    if (argc >= 8) {
        for (int i = 0; i < 7; i++) tc.cal[i] = parse_i32(argv[1 + i]);
    }
    if (argc >= 9) tc.swap = parse_i32(argv[8]);

    i64 fd = SC(56, -100, "/proc/forfan_touch_ctrl", 2, 0, 0, 0);
    i64 rc = (fd >= 0) ? SC(29, fd, 0x752, &tc, 0, 0, 0) : fd;
    SC(94, rc < 0 ? 1 : 0, 0, 0, 0, 0, 0);
}
