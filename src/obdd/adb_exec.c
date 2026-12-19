/*
 * adb_exec — Tiny freestanding AArch64 client that executes a shell command
 * via local adbd (127.0.0.1:5555) so tboss_obdd starts cleanly in u:r:shell:s0
 * on every cold boot without needing a laptop connected.
 *
 * Usage: adb_exec "<shell command>"
 */

typedef unsigned long u64;
typedef long i64;
typedef unsigned int u32;
typedef int i32;
typedef unsigned short u16;
typedef unsigned char u8;

__attribute__((naked, noinline))
static i64 sc7(u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5, u64 n) {
    __asm__ volatile("mov x8, x6\nsvc #0\nret\n");
}
#define SC(n, a0, a1, a2, a3, a4, a5) \
    sc7((u64)(a0),(u64)(a1),(u64)(a2),(u64)(a3),(u64)(a4),(u64)(a5),(u64)(n))

#define SYS_close   57
#define SYS_read    63
#define SYS_write   64
#define SYS_ppoll   73
#define SYS_exit_g  94
#define SYS_nanoslp 101
#define SYS_socket  198
#define SYS_connect 203

struct sockaddr_in { u16 fam, port; u32 addr; u8 zero[8]; };
struct amsg { u32 cmd, arg0, arg1, dlen, dcheck, magic; };

static void send_pkt(i32 fd, u32 cmd, u32 a0, u32 a1, const u8 *data, u32 len) {
    u32 sum = 0;
    for (u32 i = 0; i < len; i++) sum += data[i];
    struct amsg m = { cmd, a0, a1, len, sum, cmd ^ 0xffffffffU };
    SC(SYS_write, fd, &m, sizeof(m), 0, 0, 0);
    if (len > 0) SC(SYS_write, fd, data, len, 0, 0, 0);
}

static int read_exact(i32 fd, u8 *buf, u32 n) {
    u32 got = 0;
    while (got < n) {
        struct { i32 fd; short ev, rev; } p = { fd, 1, 0 };
        u64 ts[2] = { 3, 0 };
        if (SC(SYS_ppoll, &p, 1, ts, 0, 0, 0) <= 0) return -1;
        i64 r = SC(SYS_read, fd, buf + got, n - got, 0, 0, 0);
        if (r <= 0) return -1;
        got += (u32)r;
    }
    return 0;
}

__attribute__((naked)) void _start(void) {
    __asm__ volatile("mov x0, sp\nb c_main\n");
}

void c_main(u64 *sp) {
    u64 argc = sp[0];
    char **argv = (char**)&sp[1];
    if (argc < 2) SC(SYS_exit_g, 1,0,0,0,0,0);

    i32 fd = (i32)SC(SYS_socket, 2, 1, 0, 0, 0, 0);
    struct sockaddr_in sa = { 2, (u16)((5555 >> 8) | ((5555 & 0xff) << 8)), 0x0100007fU, {0} };
    if (SC(SYS_connect, fd, &sa, sizeof(sa), 0, 0, 0) < 0) SC(SYS_exit_g, 2,0,0,0,0,0);

    const char *id = "host::tboss\0";
    send_pkt(fd, 0x4e584e43U, 0x01000000U, 4096, (const u8*)id, 12); /* CNXN */

    struct amsg m;
    u8 drain[1024];
    if (read_exact(fd, (u8*)&m, sizeof(m)) < 0 || m.cmd != 0x4e584e43U) SC(SYS_exit_g, 3,0,0,0,0,0);
    if (m.dlen > 0 && m.dlen <= sizeof(drain)) read_exact(fd, drain, m.dlen);

    /* OPEN "shell:<cmd>\0" */
    char svc[256];
    const char *pfx = "shell:";
    u32 p = 0;
    while (pfx[p]) { svc[p] = pfx[p]; p++; }
    for (u32 i = 0; argv[1][i] && p < 254; i++) svc[p++] = argv[1][i];
    svc[p++] = 0;
    send_pkt(fd, 0x4e45504fU, 1, 0, (const u8*)svc, p); /* OPEN */

    /* Wait briefly for OKAY/CLSE so adbd finishes spawning */
    for (int k = 0; k < 4; k++) {
        if (read_exact(fd, (u8*)&m, sizeof(m)) < 0) break;
        if (m.dlen > 0 && m.dlen <= sizeof(drain)) read_exact(fd, drain, m.dlen);
        if (m.cmd == 0x45534c43U) break; /* CLSE */
    }
    SC(SYS_close, fd, 0,0,0,0,0);
    SC(SYS_exit_g, 0,0,0,0,0,0);
}
