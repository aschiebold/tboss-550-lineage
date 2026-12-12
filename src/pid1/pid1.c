/*
 * Minimal freestanding aarch64 PID 1 (/init) shim for AutoChips AC8257V/WAB
 * running a system-as-root Android 10 GSI on a stock Android 9 (Linux 4.9.117) kernel.
 *
 * Mounts tmpfs on /dev, creates essential base device nodes (intentionally
 * omitting /dev/kmsg so init creates it cleanly with O_CLOEXEC), closes any
 * inherited fds 3..15, and execs /system/bin/init.
 */

typedef unsigned long u64;
typedef long i64;

__attribute__((naked, noinline))
static i64 sc7(u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5, u64 n) {
    __asm__ volatile(
        "mov x8, x6\n"
        "svc #0\n"
        "ret\n"
    );
}

#define SC(n, a0, a1, a2, a3, a4, a5) \
    sc7((u64)(a0),(u64)(a1),(u64)(a2),(u64)(a3),(u64)(a4),(u64)(a5),(u64)(n))

__attribute__((naked)) void _start(void) {
    __asm__ volatile(
        "mov x0, sp\n"
        "b c_main\n"
    );
}

void c_main(u64 *sp) {
    u64 argc = sp[0];
    char **argv = (char **)&sp[1];
    char **envp = (char **)&sp[1 + argc + 1];

    SC(40, "tmpfs", "/dev", "tmpfs", 0, 0, 0); /* mount */

    /* mknodat(AT_FDCWD, path, S_IFCHR | 0666, makedev(1, minor)) */
    SC(33, -100, "/dev/null",    0020666, (1UL << 8) | 3UL, 0, 0);
    SC(33, -100, "/dev/zero",    0020666, (1UL << 8) | 5UL, 0, 0);
    SC(33, -100, "/dev/random",  0020666, (1UL << 8) | 8UL, 0, 0);
    SC(33, -100, "/dev/urandom", 0020666, (1UL << 8) | 9UL, 0, 0);

    for (u64 fd = 3; fd < 16; fd++) {
        SC(57, fd, 0, 0, 0, 0, 0); /* close */
    }

    SC(221, "/system/bin/init", argv, envp, 0, 0, 0); /* execve */

    for (;;) {
        u64 ts[2] = {10, 0};
        SC(101, ts, 0, 0, 0, 0, 0); /* nanosleep */
    }
}
