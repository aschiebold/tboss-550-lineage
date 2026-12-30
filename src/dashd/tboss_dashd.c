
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
#define SC(n, a0, a1, a2, a3, a4, a5) sc7((u64)(a0),(u64)(a1),(u64)(a2),(u64)(a3),(u64)(a4),(u64)(a5),(u64)(n))

// Linux aarch64 syscall numbers
#define SYS_ioctl   29
#define SYS_openat  56
#define SYS_close   57
#define SYS_read    63
#define SYS_write   64
#define SYS_ppoll   73
#define SYS_exit_g  94
#define SYS_nanoslp 101
#define SYS_socket  198
#define SYS_bind    200
#define SYS_listen  201
#define SYS_setsock 208
#define SYS_clone   220
#define SYS_execve  221
#define SYS_accept4 242
#define SYS_wait4   260

#define AF_INET     2
#define SOCK_STREAM 1
#define SOL_SOCKET  1
#define SO_REUSEADDR 2
#define O_WRONLY    1
#define O_RDWR      2
#define O_CREAT     0100
#define O_NOCTTY    0400
#define O_NONBLOCK  04000
#define TCGETS      0x5401
#define TCSETS      0x5402

struct termios_k {
    u32 c_iflag, c_oflag, c_cflag, c_lflag;
    u8 c_line;
    u8 c_cc[19];
};

struct sockaddr_in {
    u16 sin_family;
    u16 sin_port;
    u32 sin_addr;
    u8 zero[8];
};

struct pollfd {
    i32 fd;
    short events;
    short revents;
};

static u8 g_d[17];
static u64 g_frames = 0;
static u64 g_raw_bytes = 0;
static char g_port[24];
static u32 g_baud = 0;
static u8 g_ring[256];
static u32 g_ring_len = 0;
static u8 g_html[65536];
static i64 g_html_len = 0;
static char g_out[8192];

static int append_str(char *dst, int p, const char *s) {
    while (*s) dst[p++] = *s++;
    return p;
}

static int append_u64(char *dst, int p, u64 v) {
    char t[24]; int tl = 0;
    if (v == 0) t[tl++] = '0';
    else while (v > 0) { t[tl++] = '0' + (char)(v % 10); v /= 10; }
    while (tl > 0) dst[p++] = t[--tl];
    return p;
}

static int append_hex2(char *dst, int p, u8 v) {
    const char *h = "0123456789ABCDEF";
    dst[p++] = h[(v >> 4) & 0xf];
    dst[p++] = h[v & 0xf];
    return p;
}

static void set_port_str(const char *s) {
    int i = 0;
    while (s[i] && i < 23) { g_port[i] = s[i]; i++; }
    g_port[i] = 0;
}

static i32 open_uart(const char *path, u32 cbaud) {
    i32 fd = (i32)SC(SYS_openat, -100, path, O_RDWR | O_NOCTTY | O_NONBLOCK, 0, 0, 0);
    if (fd < 0) return -1;
    struct termios_k t;
    for (int i = 0; i < (int)sizeof(t); i++) ((u8*)&t)[i] = 0;
    if (SC(SYS_ioctl, fd, TCGETS, &t, 0, 0, 0) < 0) { SC(SYS_close, fd, 0,0,0,0,0); return -1; }
    t.c_iflag = 0;
    t.c_oflag = 0;
    t.c_lflag = 0;
    t.c_cflag = (t.c_cflag & ~0010017U) | cbaud | 0000060U | 0000200U | 0004000U; // CS8|CREAD|CLOCAL
    t.c_cc[6] = 0; // VMIN
    t.c_cc[5] = 0; // VTIME
    SC(SYS_ioctl, fd, TCSETS, &t, 0, 0, 0);
    return fd;
}

static char **g_envp = 0;

static void run_sh(const char *cmdline) {
    i64 pid = SC(SYS_clone, 17, 0, 0, 0, 0, 0); // SIGCHLD
    if (pid == 0) {
        const char *argv[4];
        argv[0] = "/system/bin/sh";
        argv[1] = "-c";
        argv[2] = cmdline;
        argv[3] = 0;
        const char *fallback_envp[5];
        fallback_envp[0] = "PATH=/system/bin:/vendor/bin";
        fallback_envp[1] = "ANDROID_ROOT=/system";
        fallback_envp[2] = "ANDROID_DATA=/data";
        fallback_envp[3] = "BOOTCLASSPATH=/system/framework/core-oj.jar:/system/framework/core-libart.jar:/system/framework/framework.jar";
        fallback_envp[4] = 0;
        SC(SYS_execve, "/system/bin/sh", argv, g_envp ? g_envp : (char**)fallback_envp, 0, 0, 0);
        SC(SYS_exit_g, 0, 0, 0, 0, 0, 0);
    } else if (pid > 0) {
        SC(SYS_wait4, pid, 0, 0, 0, 0, 0);
    }
}

static void launch_camera(void) {
    run_sh("am start -n com.ts.zkcamera/.CameraActivity >/dev/null 2>&1 &");
}

static void launch_reverse_camera(void) {
    run_sh("am start -n com.ts.zkcamera/.CameraActivity --ei isFullScreen 1 >/dev/null 2>&1 &");
}

static void close_camera(void) {
    run_sh("am broadcast -a com.ts.zkcamera.STOP_BACKCAR >/dev/null 2>&1 &");
}

static int g_rev_cam_open = 0;
static int g_rev_on_cnt = 0;
static int g_rev_off_cnt = 0;

static void check_reverse_gear(u8 gear) {
    if (gear == 82) { // 'R' (Reverse)
        g_rev_off_cnt = 0;
        if (g_rev_on_cnt < 10) g_rev_on_cnt++;
        if (g_rev_on_cnt == 2 && !g_rev_cam_open) {
            g_rev_cam_open = 1;
            launch_reverse_camera();
        }
    } else {
        g_rev_on_cnt = 0;
        if (g_rev_cam_open) {
            if (g_rev_off_cnt < 10) g_rev_off_cnt++;
            if (g_rev_off_cnt == 5) {
                g_rev_cam_open = 0;
                close_camera();
            }
        }
    }
}

// Ring parser for 2E 09 11 d[0..16] csum
static u8 rx_buf[512];
static int rx_len = 0;

static void feed_bytes(const u8 *b, int n) {
    g_raw_bytes += (u64)n;
    for (int i = 0; i < n; i++) {
        if (g_frames == 0) {
            if (g_ring_len < 128) g_ring[g_ring_len++] = b[i];
            else {
                for (int k = 1; k < 128; k++) g_ring[k-1] = g_ring[k];
                g_ring[127] = b[i];
            }
        }
        if (rx_len < 512) rx_buf[rx_len++] = b[i];
    }
    int pos = 0;
    while (pos + 21 <= rx_len) {
        if (rx_buf[pos] == 0x2E && rx_buf[pos+1] == 0x09 && rx_buf[pos+2] == 0x11) {
            u32 sum = 0;
            for (int k = 1; k <= 19; k++) sum += rx_buf[pos + k];
            u8 expect = (u8)((~sum) & 0xFF);
            if (rx_buf[pos + 20] == expect) {
                for (int k = 0; k < 17; k++) g_d[k] = rx_buf[pos + 3 + k];
                for (int k = 0; k < 21; k++) g_ring[k] = rx_buf[pos + k];
                g_ring_len = 21;
                g_frames++;
                check_reverse_gear(g_d[0]);
                pos += 21;
                continue;
            }
        }
        pos++;
    }
    if (pos > 0) {
        int rem = rx_len - pos;
        for (int i = 0; i < rem; i++) rx_buf[i] = rx_buf[pos + i];
        rx_len = rem;
    }
    if (rx_len > 256) rx_len = 0;
}

static void handle_client(i32 cfd) {
    char req[512];
    i64 rn = SC(SYS_read, cfd, req, sizeof(req) - 1, 0, 0, 0);
    if (rn <= 0) { SC(SYS_close, cfd, 0,0,0,0,0); return; }
    req[rn] = 0;

    int is_cam = (rn > 13 && req[4] == '/' && req[5] == 'a' && req[6] == 'p' && req[7] == 'i' && req[8] == '/' && req[9] == 'c');
    if (is_cam) {
        launch_camera();
        const char *resp = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: 11\r\n\r\n{\"ok\":true}";
        int len = 0; while (resp[len]) len++;
        SC(SYS_write, cfd, resp, (u64)len, 0, 0, 0);
        SC(SYS_close, cfd, 0,0,0,0,0);
        return;
    }

    int is_api = (rn > 10 && req[4] == '/' && req[5] == 'a' && req[6] == 'p' && req[7] == 'i');
    if (is_api) {
        int p = 0;
        char body[2048];
        int bp = 0;
        bp = append_str(body, bp, "{\"port\":\"");
        bp = append_str(body, bp, g_port);
        bp = append_str(body, bp, "\",\"baud\":");
        bp = append_u64(body, bp, g_baud);
        bp = append_str(body, bp, ",\"frames\":");
        bp = append_u64(body, bp, g_frames);
        bp = append_str(body, bp, ",\"raw_bytes\":");
        bp = append_u64(body, bp, g_raw_bytes);
        bp = append_str(body, bp, ",\"d\":[");
        for (int i = 0; i < 17; i++) {
            if (i) body[bp++] = ',';
            bp = append_u64(body, bp, g_d[i]);
        }
        bp = append_str(body, bp, "],\"last_hex\":\"");
        int start = g_ring_len > 64 ? (int)g_ring_len - 64 : 0;
        for (int i = start; i < (int)g_ring_len; i++) {
            if (i > start) body[bp++] = ' ';
            bp = append_hex2(body, bp, g_ring[i]);
        }
        bp = append_str(body, bp, "\"}");

        p = append_str(g_out, p, "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: ");
        p = append_u64(g_out, p, (u64)bp);
        p = append_str(g_out, p, "\r\n\r\n");
        for (int i = 0; i < bp; i++) g_out[p++] = body[i];
        SC(SYS_write, cfd, g_out, (u64)p, 0, 0, 0);
    } else {
        i32 hfd = (i32)SC(SYS_openat, -100, "/data/adb/dash/index.html", 0, 0, 0, 0);
        if (hfd >= 0) {
            g_html_len = SC(SYS_read, hfd, g_html, sizeof(g_html), 0, 0, 0);
            SC(SYS_close, hfd, 0,0,0,0,0);
        }
        int p = 0;
        p = append_str(g_out, p, "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nConnection: close\r\nContent-Length: ");
        p = append_u64(g_out, p, (u64)g_html_len);
        p = append_str(g_out, p, "\r\n\r\n");
        SC(SYS_write, cfd, g_out, (u64)p, 0, 0, 0);
        if (g_html_len > 0) SC(SYS_write, cfd, g_html, (u64)g_html_len, 0, 0, 0);
    }
    SC(SYS_close, cfd, 0,0,0,0,0);
}

__attribute__((naked)) void _start(void) {
    __asm__ volatile("mov x0, sp\nb c_main\n");
}

static void send_mcu_pkt(i32 fd, u8 cmd, const u8 *data, u8 len) {
    u8 buf[96];
    buf[0] = 0x23;
    buf[1] = cmd;
    buf[2] = len;
    u8 xr = cmd ^ len;
    for (int i = 0; i < (int)len; i++) {
        buf[3 + i] = data[i];
        xr ^= data[i];
    }
    buf[3 + len] = xr;
    SC(SYS_write, fd, buf, (u64)(len + 4), 0, 0, 0);
}

static void send_mcu_init(i32 fd, int step) {
    if (fd < 0) return;
    if (step == 0) {
        u8 hold[1] = {0};
        send_mcu_pkt(fd, 0x48, hold, 1); // 'H' c_SendHold
    } else if (step == 1) {
        u8 arm[10] = {0, 0, 0, 0, 0, 0, 0, 0x32, 0, 0};
        send_mcu_pkt(fd, 0x53, arm, 10); // 'S' SendArmState
    } else if (step == 2) {
        u8 p[60];
        for (int i = 0; i < 60; i++) p[i] = 0;
        p[56] = 0x01; // armconfg[0x38]
        p[57] = 0x01; // CAN box flag
        send_mcu_pkt(fd, 0x50, p, 60); // 'P' MCU Param Config
    } else if (step == 3) {
        u8 k[46];
        for (int i = 0; i < 46; i++) k[i] = 0;
        send_mcu_pkt(fd, 0x4B, k, 46); // 'K' MCU Key Config
    } else if (step == 4) {
        u8 can_conn[5] = {0x2E, 0x81, 0x01, 0x01, 0x7C};
        send_mcu_pkt(fd, 0x43, can_conn, 5); // 'C' CAN Connect
    } else if (step == 5) {
        u8 can_start[5] = {0x2E, 0x83, 0x01, 0x01, 0x7A};
        send_mcu_pkt(fd, 0x43, can_start, 5); // 'C' CAN Start (Massimo subType=1!)
    }
}

static void send_kpd_key(i32 kfd, u16 code) {
    if (kfd < 0) return;
    struct { u64 sec, usec; u16 type, code; i32 val; } ev[4];
    for (int i = 0; i < 4; i++) { ev[i].sec = 0; ev[i].usec = 0; ev[i].type = 0; ev[i].code = 0; ev[i].val = 0; }
    ev[0].type = 1; ev[0].code = code; ev[0].val = 1; // KEY down
    ev[1].type = 0; ev[1].code = 0;    ev[1].val = 0; // SYN
    ev[2].type = 1; ev[2].code = code; ev[2].val = 0; // KEY up
    ev[3].type = 0; ev[3].code = 0;    ev[3].val = 0; // SYN
    SC(SYS_write, kfd, ev, sizeof(ev), 0, 0, 0);
}

static void poll_bezel_keys(i32 tfd, i32 kfd) {
    static i32 prev_down = 0;
    if (tfd < 0) return;
    i32 ext[4] = { 0, 0, 0, 0 };
    if (SC(SYS_ioctl, tfd, 0x753UL, ext, 0, 0, 0) < 0) return;
    if (ext[0] == 1 && prev_down == 0 && ext[1] > 1024) {
        i32 y = ext[2];
        if (y < 75)        send_kpd_key(kfd, 116); // KEY_POWER (instant)
        else if (y < 170)  run_sh("input keyevent 3 >/dev/null 2>&1 &"); // Home
        else if (y < 265)  run_sh("input keyevent 4 >/dev/null 2>&1 &"); // Back
        else if (y < 360)  send_kpd_key(kfd, 115); // KEY_VOLUMEUP (instant)
        else if (y < 480)  send_kpd_key(kfd, 114); // KEY_VOLUMEDOWN (instant)
    }
    prev_down = ext[0];
}

void c_main(u64 *sp) {
    u64 argc = sp[0];
    g_envp = (char**)&sp[1 + argc + 1];
    // Tell ARM2 RTOS to release ISP/camera/CMDQ hardware to Linux (strictly once per boot!)
    i32 mfd = (i32)SC(SYS_openat, -100, "/dev/.arm2_stopped", 0, 0, 0, 0);
    if (mfd >= 0) {
        SC(SYS_close, mfd, 0, 0, 0, 0, 0);
    } else {
        i32 bfd = (i32)SC(SYS_openat, -100, "/dev/backcardrv", O_RDWR, 0, 0, 0);
        if (bfd >= 0) {
            u32 st = 0;
            SC(SYS_ioctl, bfd, 0x80044d06UL, 0, 0, 0, 0); // sendReadyToArm2
            SC(SYS_ioctl, bfd, 0x80044d15UL, 0, 0, 0, 0); // IOCTL_BC_FORCE_STOP_ARM2
            SC(SYS_ioctl, bfd, 0x80044d01UL, &st, 0, 0, 0); // waitArm2Exit
            SC(SYS_close, bfd, 0, 0, 0, 0, 0);
        }
        i32 cfd = (i32)SC(SYS_openat, -100, "/dev/.arm2_stopped", O_WRONLY | O_CREAT, 0644, 0, 0);
        if (cfd >= 0) SC(SYS_close, cfd, 0, 0, 0, 0, 0);
    }

    // Load HTML file
    i32 hfd = (i32)SC(SYS_openat, -100, "/data/adb/dash/index.html", 0, 0, 0, 0);
    if (hfd >= 0) {
        g_html_len = SC(SYS_read, hfd, g_html, sizeof(g_html), 0, 0, 0);
        SC(SYS_close, hfd, 0,0,0,0,0);
    }

    // Open HTTP server on 0.0.0.0:8080
    i32 sfd = (i32)SC(SYS_socket, AF_INET, SOCK_STREAM, 0, 0, 0, 0);
    i32 one = 1;
    SC(SYS_setsock, sfd, SOL_SOCKET, SO_REUSEADDR, &one, 4, 0);
    struct sockaddr_in addr;
    for (int i = 0; i < (int)sizeof(addr); i++) ((u8*)&addr)[i] = 0;
    addr.sin_family = AF_INET;
    addr.sin_port = (u16)((8080 >> 8) | ((8080 & 0xff) << 8));
    addr.sin_addr = 0;
    SC(SYS_bind, sfd, &addr, sizeof(addr), 0, 0, 0);
    SC(SYS_listen, sfd, 8, 0, 0, 0, 0);

    // MCU UART is /dev/ttyS2 @ 38400 (B38400 = 0000017)
    i32 ufd = open_uart("/dev/ttyS2", 0000017U);
    i32 tfd = (i32)SC(SYS_openat, -100, "/proc/forfan_touch_ctrl", O_RDWR, 0, 0, 0);
    i32 kfd = (i32)SC(SYS_openat, -100, "/dev/input/event1", O_RDWR, 0, 0, 0);
    set_port_str("/dev/ttyS2"); g_baud = 38400;
    int tick = 0;

    for (;;) {
        struct pollfd pfds[2];
        pfds[0].fd = sfd; pfds[0].events = 1; pfds[0].revents = 0;
        int nfds = 1;
        if (ufd >= 0) {
            pfds[1].fd = ufd; pfds[1].events = 1; pfds[1].revents = 0;
            nfds = 2;
        }
        u64 ts[2] = {0, 50000000UL}; // 50ms for snappy bezel button response
        i64 r = SC(SYS_ppoll, pfds, nfds, ts, 0, 0, 0);
        if (r > 0 && (pfds[0].revents & 1)) {
            i32 cfd = (i32)SC(SYS_accept4, sfd, 0, 0, 0, 0, 0);
            if (cfd >= 0) handle_client(cfd);
        }
        if (nfds == 2 && (pfds[1].revents & 1)) {
            u8 tmp[128];
            i64 n = SC(SYS_read, ufd, tmp, sizeof(tmp), 0, 0, 0);
            if (n > 0) {
                feed_bytes(tmp, (int)n);
            }
        }
        poll_bezel_keys(tfd, kfd);
        tick++;
        if (tick == 2) send_mcu_init(ufd, 0);
        else if (tick == 4) send_mcu_init(ufd, 1);
        else if (tick == 6) send_mcu_init(ufd, 2);
        else if (tick == 8) send_mcu_init(ufd, 3);
        else if (tick == 12) send_mcu_init(ufd, 4);
        else if (tick == 14) send_mcu_init(ufd, 5);
        else if (tick % 20 == 0) {
            send_mcu_init(ufd, 1); // periodic SendArmState heartbeat every 1s
            if (g_frames == 0 && tick % 100 == 0) {
                send_mcu_init(ufd, 4);
                send_mcu_init(ufd, 5);
            }
        }
    }
}
