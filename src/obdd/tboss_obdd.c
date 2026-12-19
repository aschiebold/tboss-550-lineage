/*
 * tboss_obdd — Freestanding AArch64 Bluetooth SPP OBD2 Daemon for Android 10
 *
 * Connects directly to a paired Bluetooth SPP ELM327/Veepeak adapter via
 * Android's /dev/binder (IBluetoothManager -> IBluetooth ->
 * IBluetoothSocketManager.connectSocket), initializes ISO 14230-4 KWP2000
 * Fast Init for the Massimo T-Boss 550 Delphi MT05/LH500 ECU, continuously
 * polls all live Mode 01 PIDs, and serves live JSON at http://0.0.0.0:8081/api/obd.
 *
 * Usage:
 *   tboss_obdd [BT_MAC]      (default: 66:1E:87:04:34:D2)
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

#define SYS_ioctl   29
#define SYS_openat  56
#define SYS_close   57
#define SYS_read    63
#define SYS_write   64
#define SYS_ppoll   73
#define SYS_exit_g  94
#define SYS_nanoslp 101
#define SYS_clock_gettime 113
#define SYS_socket  198
#define SYS_bind    200
#define SYS_listen  201
#define SYS_setsock 208
#define SYS_mmap    222
#define SYS_accept4 242

#define AF_INET      2
#define SOCK_STREAM  1
#define SOL_SOCKET   1
#define SO_REUSEADDR 2
#define O_RDONLY     0
#define O_RDWR       2
#define O_CREAT_TR   01101 /* O_WRONLY | O_CREAT | O_TRUNC */
#define PROT_READ    1
#define MAP_PRIVATE  2

/* Android 64-bit Binder ABI */
#define BINDER_WRITE_READ       0xc0306201UL
#define BC_TRANSACTION          0x40406300U
#define BC_FREE_BUFFER          0x40086303U
#define BC_ACQUIRE              0x40046305U
#define BR_NOOP                 0x720cU
#define BR_TRANSACTION_COMPLETE 0x7206U
#define BR_REPLY                0x80407203U
#define BR_FAILED_REPLY         0x7211U
#define BR_DEAD_REPLY           0x7205U
#define BINDER_TYPE_HANDLE      0x73682a85U
#define BINDER_TYPE_BINDER      0x73622a85U
#define BINDER_TYPE_FD          0x66642a85U

struct binder_write_read {
    u64 write_size, write_consumed, write_buffer;
    u64 read_size, read_consumed, read_buffer;
};

struct binder_transaction_data {
    union { u32 handle; u64 ptr; } target;
    u64 cookie;
    u32 code, flags;
    i32 sender_pid;
    u32 sender_euid;
    u64 data_size, offsets_size;
    union {
        struct { u64 buffer, offsets; } ptr;
        u8 buf[8];
    } data;
};

struct flat_binder_object {
    u32 type, flags;
    union { u64 binder; u32 handle; };
    u64 cookie;
};

struct sockaddr_in {
    u16 sin_family, sin_port;
    u32 sin_addr;
    u8 zero[8];
};

struct pollfd {
    i32 fd;
    short events, revents;
};

struct parcel {
    u8 buf[512];
    u32 pos;
    u64 offsets[4];
    u32 noff;
};

/* Live ECU state */
static int g_connected = 0;
static u64 g_polls = 0;
static char g_mac[24];
static char g_status[32];
static i32 g_rpm_x4 = -1;
static i32 g_tps_raw = -1;
static i32 g_load_raw = -1;
static i32 g_map_kpa = -1;
static i32 g_baro_kpa = -1;
static i32 g_timing_raw = -1;
static i32 g_stft_raw = -1;
static i32 g_ltft_raw = -1;
static i32 g_o2_1_raw = -1;
static i32 g_ect_raw = -1;
static i32 g_iat_raw = -1;
static i32 g_fuel_raw = -1;
static i32 g_speed_kph = -1;
static i32 g_fuel_sys = -1;
static i32 g_runtime_s = -1;
static i32 g_eng_sec = -1;
static i32 g_volts_x10 = -1;
static i32 g_dtc_cnt = 0;

/* On-device CSV ride logger state */
static i32 g_log_fd = -1;
static u64 g_log_rows = 0;
static u64 g_log_t0_ms = 0;
static char g_log_path[96];
static char g_log_name[48];

static u8 g_rbuf[4096];
static char g_out[4096];
static i32 g_sfd = -1;

static void copy_str(char *dst, int maxn, const char *s) {
    int i = 0;
    while (s[i] && i < maxn - 1) { dst[i] = s[i]; i++; }
    dst[i] = 0;
}

static int app_str(char *dst, int p, const char *s) {
    while (*s) dst[p++] = *s++;
    return p;
}

static int app_i64(char *dst, int p, i64 v) {
    if (v < 0) { dst[p++] = '-'; v = -v; }
    char t[24]; int tl = 0;
    if (v == 0) t[tl++] = '0';
    else while (v > 0) { t[tl++] = '0' + (char)(v % 10); v /= 10; }
    while (tl > 0) dst[p++] = t[--tl];
    return p;
}

static void sleep_ms(u64 ms) {
    u64 ts[2] = { ms / 1000UL, (ms % 1000UL) * 1000000UL };
    SC(SYS_nanoslp, ts, 0, 0, 0, 0, 0);
}

static u64 now_ms(void) {
    u64 ts[2] = { 0, 0 };
    SC(SYS_clock_gettime, 0, ts, 0, 0, 0, 0); /* CLOCK_REALTIME */
    return ts[0] * 1000UL + ts[1] / 1000000UL;
}

/* Append fixed-point value v/scale with `dec` decimal places (dec=1,2,3) */
static int app_fx(char *dst, int p, i64 v, i64 scale, int dec) {
    if (v < 0) { dst[p++] = '-'; v = -v; }
    i64 whole = v / scale;
    i64 frac = v % scale;
    p = app_i64(dst, p, whole);
    dst[p++] = '.';
    for (int d = dec - 1; d >= 0; d--) {
        i64 div = 1;
        for (int k = 0; k < d; k++) div *= 10;
        dst[p++] = '0' + (char)((frac / div) % 10);
    }
    return p;
}

static void log_start(void) {
    if (g_log_fd >= 0) return;
    u64 ms = now_ms();
    u64 sec = ms / 1000UL;
    int p = 0;
    p = app_str(g_log_name, p, "tboss_log_");
    p = app_i64(g_log_name, p, (i64)sec);
    p = app_str(g_log_name, p, ".csv");
    g_log_name[p] = 0;

    p = 0;
    p = app_str(g_log_path, p, "/sdcard/Download/");
    p = app_str(g_log_path, p, g_log_name);
    g_log_path[p] = 0;

    g_log_fd = (i32)SC(SYS_openat, -100, g_log_path, O_CREAT_TR, 0664, 0, 0);
    if (g_log_fd >= 0) {
        const char *hdr = "epoch_s,elapsed_s,rpm,tps_pct,load_pct,map_kpa,baro_kpa,timing_deg,stft_pct,ltft_pct,o2_1_v,coolant_f,iat_f,fuel_pct,speed_mph,fuel_sys,runtime_s,eng_hours,obd_v,dtc_cnt\n";
        u64 hl = 0; while (hdr[hl]) hl++;
        SC(SYS_write, g_log_fd, hdr, hl, 0, 0, 0);
        g_log_rows = 0;
        g_log_t0_ms = ms;
    }
}

static void log_stop(void) {
    if (g_log_fd >= 0) {
        SC(SYS_close, g_log_fd, 0, 0, 0, 0, 0);
        g_log_fd = -1;
    }
}

static void log_write_row(void) {
    if (g_log_fd < 0) return;
    u64 ms = now_ms();
    i64 el_d10 = (i64)((ms >= g_log_t0_ms ? (ms - g_log_t0_ms) : 0) / 100UL);
    char ln[320];
    int p = 0;
    p = app_i64(ln, p, (i64)(ms / 1000UL)); ln[p++] = ',';
    p = app_fx(ln, p, el_d10, 10, 1); ln[p++] = ',';
    if (g_rpm_x4 >= 0) p = app_fx(ln, p, (i64)g_rpm_x4 * 10 / 4, 10, 1);
    ln[p++] = ',';
    if (g_tps_raw >= 0) p = app_fx(ln, p, (i64)g_tps_raw * 1000 / 255, 10, 1);
    ln[p++] = ',';
    if (g_load_raw >= 0) p = app_fx(ln, p, (i64)g_load_raw * 1000 / 255, 10, 1);
    ln[p++] = ',';
    if (g_map_kpa >= 0) p = app_i64(ln, p, g_map_kpa);
    ln[p++] = ',';
    if (g_baro_kpa >= 0) p = app_i64(ln, p, g_baro_kpa);
    ln[p++] = ',';
    if (g_timing_raw >= 0) p = app_fx(ln, p, (i64)g_timing_raw * 5 - 640, 10, 1);
    ln[p++] = ',';
    if (g_stft_raw >= 0) p = app_fx(ln, p, ((i64)g_stft_raw - 128) * 1000 / 128, 10, 1);
    ln[p++] = ',';
    if (g_ltft_raw >= 0) p = app_fx(ln, p, ((i64)g_ltft_raw - 128) * 1000 / 128, 10, 1);
    ln[p++] = ',';
    if (g_o2_1_raw >= 0) p = app_fx(ln, p, (i64)g_o2_1_raw * 5, 1000, 3);
    ln[p++] = ',';
    if (g_ect_raw >= 0) p = app_fx(ln, p, ((i64)g_ect_raw - 40) * 18 + 320, 10, 1);
    ln[p++] = ',';
    if (g_iat_raw >= 0) p = app_fx(ln, p, ((i64)g_iat_raw - 40) * 18 + 320, 10, 1);
    ln[p++] = ',';
    if (g_fuel_raw >= 0) p = app_fx(ln, p, (i64)g_fuel_raw * 1000 / 255, 10, 1);
    ln[p++] = ',';
    if (g_speed_kph >= 0) p = app_fx(ln, p, (i64)g_speed_kph * 621 / 100, 10, 1);
    ln[p++] = ',';
    if (g_fuel_sys >= 0) p = app_i64(ln, p, g_fuel_sys);
    ln[p++] = ',';
    if (g_runtime_s >= 0) p = app_i64(ln, p, g_runtime_s);
    ln[p++] = ',';
    if (g_eng_sec >= 0) p = app_fx(ln, p, (i64)g_eng_sec * 100 / 3600, 100, 2);
    ln[p++] = ',';
    if (g_volts_x10 > 0) p = app_fx(ln, p, g_volts_x10, 10, 1);
    ln[p++] = ',';
    p = app_i64(ln, p, g_dtc_cnt);
    ln[p++] = '\n';
    if (SC(SYS_write, g_log_fd, ln, (u64)p, 0, 0, 0) > 0) g_log_rows++;
}

static int req_starts(const char *req, const char *path) {
    /* Compare against "GET <path>" */
    if (req[0] != 'G' || req[1] != 'E' || req[2] != 'T' || req[3] != ' ') return 0;
    int i = 0;
    while (path[i]) { if (req[4 + i] != path[i]) return 0; i++; }
    return 1;
}

/* HTTP server: serve /api/obd without blocking polling */
static void serve_http_once(void) {
    if (g_sfd < 0) return;
    struct pollfd pfd = { g_sfd, 1, 0 };
    u64 ts[2] = { 0, 0 };
    if (SC(SYS_ppoll, &pfd, 1, ts, 0, 0, 0) <= 0) return;
    if (!(pfd.revents & 1)) return;

    i32 cfd = (i32)SC(SYS_accept4, g_sfd, 0, 0, 0, 0, 0);
    if (cfd < 0) return;
    char req[256];
    i64 rn = SC(SYS_read, cfd, req, sizeof(req) - 1, 0, 0, 0);
    if (rn < 0) rn = 0;
    req[rn] = 0;

    if (req_starts(req, "/api/log/start")) {
        log_start();
    } else if (req_starts(req, "/api/log/stop")) {
        log_stop();
    } else if (req_starts(req, "/api/log/latest") && g_log_path[0]) {
        i32 lfd = (i32)SC(SYS_openat, -100, g_log_path, O_RDONLY, 0, 0, 0);
        if (lfd >= 0) {
            int p = 0;
            p = app_str(g_out, p,
                "HTTP/1.1 200 OK\r\nContent-Type: text/csv\r\n"
                "Access-Control-Allow-Origin: *\r\n"
                "Content-Disposition: attachment; filename=\"");
            p = app_str(g_out, p, g_log_name);
            p = app_str(g_out, p, "\"\r\nConnection: close\r\n\r\n");
            SC(SYS_write, cfd, g_out, (u64)p, 0, 0, 0);
            char cbuf[1024];
            for (;;) {
                i64 n = SC(SYS_read, lfd, cbuf, sizeof(cbuf), 0, 0, 0);
                if (n <= 0) break;
                SC(SYS_write, cfd, cbuf, (u64)n, 0, 0, 0);
            }
            SC(SYS_close, lfd, 0, 0, 0, 0, 0);
            SC(SYS_close, cfd, 0, 0, 0, 0, 0);
            return;
        }
    }

    char body[1024];
    int bp = 0;
    bp = app_str(body, bp, "{\"connected\":");
    bp = app_str(body, bp, g_connected ? "true" : "false");
    bp = app_str(body, bp, ",\"mac\":\""); bp = app_str(body, bp, g_mac);
    bp = app_str(body, bp, "\",\"status\":\""); bp = app_str(body, bp, g_status);
    bp = app_str(body, bp, "\",\"polls\":"); bp = app_i64(body, bp, (i64)g_polls);
    bp = app_str(body, bp, ",\"rpm_x4\":"); bp = app_i64(body, bp, g_rpm_x4);
    bp = app_str(body, bp, ",\"tps_raw\":"); bp = app_i64(body, bp, g_tps_raw);
    bp = app_str(body, bp, ",\"load_raw\":"); bp = app_i64(body, bp, g_load_raw);
    bp = app_str(body, bp, ",\"map_kpa\":"); bp = app_i64(body, bp, g_map_kpa);
    bp = app_str(body, bp, ",\"baro_kpa\":"); bp = app_i64(body, bp, g_baro_kpa);
    bp = app_str(body, bp, ",\"timing_raw\":"); bp = app_i64(body, bp, g_timing_raw);
    bp = app_str(body, bp, ",\"stft_raw\":"); bp = app_i64(body, bp, g_stft_raw);
    bp = app_str(body, bp, ",\"ltft_raw\":"); bp = app_i64(body, bp, g_ltft_raw);
    bp = app_str(body, bp, ",\"o2_1_raw\":"); bp = app_i64(body, bp, g_o2_1_raw);
    bp = app_str(body, bp, ",\"ect_raw\":"); bp = app_i64(body, bp, g_ect_raw);
    bp = app_str(body, bp, ",\"iat_raw\":"); bp = app_i64(body, bp, g_iat_raw);
    bp = app_str(body, bp, ",\"fuel_raw\":"); bp = app_i64(body, bp, g_fuel_raw);
    bp = app_str(body, bp, ",\"speed_kph\":"); bp = app_i64(body, bp, g_speed_kph);
    bp = app_str(body, bp, ",\"fuel_sys\":"); bp = app_i64(body, bp, g_fuel_sys);
    bp = app_str(body, bp, ",\"runtime_s\":"); bp = app_i64(body, bp, g_runtime_s);
    bp = app_str(body, bp, ",\"eng_sec\":"); bp = app_i64(body, bp, g_eng_sec);
    bp = app_str(body, bp, ",\"volts_x10\":"); bp = app_i64(body, bp, g_volts_x10);
    bp = app_str(body, bp, ",\"dtc_cnt\":"); bp = app_i64(body, bp, g_dtc_cnt);
    bp = app_str(body, bp, ",\"logging\":"); bp = app_str(body, bp, g_log_fd >= 0 ? "true" : "false");
    bp = app_str(body, bp, ",\"log_rows\":"); bp = app_i64(body, bp, (i64)g_log_rows);
    bp = app_str(body, bp, ",\"log_file\":\""); bp = app_str(body, bp, g_log_name);
    bp = app_str(body, bp, "\"}");

    int p = 0;
    p = app_str(g_out, p,
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: application/json\r\n"
        "Access-Control-Allow-Origin: *\r\n"
        "Cache-Control: no-store\r\n"
        "Connection: close\r\n"
        "Content-Length: ");
    p = app_i64(g_out, p, bp);
    p = app_str(g_out, p, "\r\n\r\n");
    for (int i = 0; i < bp; i++) g_out[p++] = body[i];
    SC(SYS_write, cfd, g_out, (u64)p, 0, 0, 0);
    SC(SYS_close, cfd, 0, 0, 0, 0, 0);
}

/* Binder helpers */
static void p_init(struct parcel *p) { p->pos = 0; p->noff = 0; }
static void p_u32(struct parcel *p, u32 v) { *(u32*)(p->buf + p->pos) = v; p->pos += 4; }
static void p_u64(struct parcel *p, u64 v) { *(u64*)(p->buf + p->pos) = v; p->pos += 8; }
static void p_str16(struct parcel *p, const char *s) {
    u32 len = 0; while (s[len]) len++;
    p_u32(p, len);
    for (u32 i = 0; i < len; i++) { *(u16*)(p->buf + p->pos) = (u16)(u8)s[i]; p->pos += 2; }
    *(u16*)(p->buf + p->pos) = 0; p->pos += 2;
    while (p->pos & 3) p->buf[p->pos++] = 0;
}
static void p_token(struct parcel *p, const char *desc) {
    p_u32(p, 0);
    p_u32(p, 0xffffffffU);
    p_str16(p, desc);
}

static int binder_call(i32 bfd, u32 handle, u32 code, struct parcel *req,
                       u8 *rep_out, u32 *rep_len, u64 *rep_buf_ptr) {
    u8 wbuf[128];
    *(u32*)wbuf = BC_TRANSACTION;
    struct binder_transaction_data *tr = (struct binder_transaction_data*)(wbuf + 4);
    for (u32 i = 0; i < sizeof(*tr); i++) ((u8*)tr)[i] = 0;
    tr->target.handle = handle;
    tr->code = code;
    tr->flags = 0x10;
    tr->data_size = req->pos;
    tr->offsets_size = req->noff * 8;
    tr->data.ptr.buffer = (u64)req->buf;
    tr->data.ptr.offsets = (u64)req->offsets;

    struct binder_write_read bwr = { 4 + sizeof(*tr), 0, (u64)wbuf, sizeof(g_rbuf), 0, (u64)g_rbuf };
    for (int tries = 0; tries < 10; tries++) {
        if (SC(SYS_ioctl, bfd, BINDER_WRITE_READ, &bwr, 0, 0, 0) < 0) return -1;
        bwr.write_size = 0; bwr.write_consumed = 0;
        u64 p = 0;
        while (p + 4 <= bwr.read_consumed) {
            u32 cmd = *(u32*)(g_rbuf + p); p += 4;
            if (cmd == BR_NOOP || cmd == BR_TRANSACTION_COMPLETE) continue;
            if (cmd == 0x80107207U || cmd == 0x80107208U || cmd == 0x80107209U || cmd == 0x8010720aU) {
                p += 16; continue;
            }
            if (cmd == BR_FAILED_REPLY || cmd == BR_DEAD_REPLY) return -2;
            if (cmd == BR_REPLY) {
                struct binder_transaction_data *rtr = (struct binder_transaction_data*)(g_rbuf + p);
                u32 sz = (u32)rtr->data_size; if (sz > 512) sz = 512;
                const u8 *src = (const u8*)rtr->data.ptr.buffer;
                for (u32 i = 0; i < sz; i++) rep_out[i] = src[i];
                *rep_len = sz;
                *rep_buf_ptr = rtr->data.ptr.buffer;
                return 0;
            }
            break;
        }
        bwr.read_consumed = 0;
    }
    return -3;
}

static void binder_free(i32 bfd, u64 ptr) {
    if (!ptr) return;
    u8 wbuf[16]; *(u32*)wbuf = BC_FREE_BUFFER; *(u64*)(wbuf + 4) = ptr;
    struct binder_write_read bwr = { 12, 0, (u64)wbuf, 0, 0, 0 };
    SC(SYS_ioctl, bfd, BINDER_WRITE_READ, &bwr, 0, 0, 0);
}

static void binder_acquire(i32 bfd, u32 h) {
    u32 wbuf[2] = { BC_ACQUIRE, h };
    struct binder_write_read bwr = { 8, 0, (u64)wbuf, 0, 0, 0 };
    SC(SYS_ioctl, bfd, BINDER_WRITE_READ, &bwr, 0, 0, 0);
}

static int find_obj(const u8 *rep, u32 len, u32 want, u32 *out) {
    for (u32 off = 0; off + sizeof(struct flat_binder_object) <= len; off += 4) {
        const struct flat_binder_object *o = (const struct flat_binder_object*)(rep + off);
        if (o->type == want) { *out = o->handle; return 0; }
    }
    return -1;
}

static i32 bt_connect_spp(const char *mac) {
    i32 bfd = (i32)SC(SYS_openat, -100, "/dev/binder", O_RDWR, 0, 0, 0);
    if (bfd < 0) return -1;
    SC(SYS_mmap, 0, 128 * 1024, PROT_READ, MAP_PRIVATE, bfd, 0);

    struct parcel req;
    u8 rep[512]; u32 rlen = 0; u64 rptr = 0;
    u32 h_mgr = 0, h_bt = 0, h_sock = 0, bt_fd = 0;

    p_init(&req); p_token(&req, "android.os.IServiceManager"); p_str16(&req, "bluetooth_manager");
    if (binder_call(bfd, 0, 2, &req, rep, &rlen, &rptr) < 0 || find_obj(rep, rlen, BINDER_TYPE_HANDLE, &h_mgr) < 0) {
        SC(SYS_close, bfd, 0,0,0,0,0); return -2;
    }
    binder_acquire(bfd, h_mgr); binder_free(bfd, rptr);

    p_init(&req); p_token(&req, "android.bluetooth.IBluetoothManager");
    req.offsets[req.noff++] = req.pos;
    p_u32(&req, BINDER_TYPE_BINDER); p_u32(&req, 0x17f); p_u64(&req, 0x11223344UL); p_u64(&req, 0);
    if (binder_call(bfd, h_mgr, 1, &req, rep, &rlen, &rptr) < 0 || find_obj(rep, rlen, BINDER_TYPE_HANDLE, &h_bt) < 0) {
        SC(SYS_close, bfd, 0,0,0,0,0); return -3;
    }
    binder_acquire(bfd, h_bt); binder_free(bfd, rptr);

    p_init(&req); p_token(&req, "android.bluetooth.IBluetooth");
    if (binder_call(bfd, h_bt, 62, &req, rep, &rlen, &rptr) < 0 || find_obj(rep, rlen, BINDER_TYPE_HANDLE, &h_sock) < 0) {
        SC(SYS_close, bfd, 0,0,0,0,0); return -4;
    }
    binder_acquire(bfd, h_sock); binder_free(bfd, rptr);

    p_init(&req); p_token(&req, "android.bluetooth.IBluetoothSocketManager");
    p_u32(&req, 1); p_str16(&req, mac);
    p_u32(&req, 1); /* TYPE_RFCOMM */
    p_u32(&req, 1); p_u64(&req, 0x0000110100001000UL); p_u64(&req, 0x800000805f9b34fbUL);
    p_u32(&req, 0xffffffffU); /* port = -1 */
    p_u32(&req, 0); /* flag = 0 */
    if (binder_call(bfd, h_sock, 1, &req, rep, &rlen, &rptr) < 0 || find_obj(rep, rlen, BINDER_TYPE_FD, &bt_fd) < 0) {
        SC(SYS_close, bfd, 0,0,0,0,0); return -5;
    }
    binder_free(bfd, rptr);
    SC(SYS_close, bfd, 0,0,0,0,0);

    /* Wait for Bluedroid 4-byte channel + 20-byte connect signal */
    struct pollfd pfd = { (i32)bt_fd, 1, 0 };
    u64 ts[2] = { 8, 0 };
    u8 hdr[32];
    if (SC(SYS_ppoll, &pfd, 1, ts, 0, 0, 0) <= 0 || SC(SYS_read, bt_fd, hdr, 4, 0, 0, 0) != 4) {
        SC(SYS_close, bt_fd, 0,0,0,0,0); return -6;
    }
    ts[0] = 8; ts[1] = 0;
    if (SC(SYS_ppoll, &pfd, 1, ts, 0, 0, 0) <= 0 || SC(SYS_read, bt_fd, hdr, 20, 0, 0, 0) != 20) {
        SC(SYS_close, bt_fd, 0,0,0,0,0); return -7;
    }
    return (i32)bt_fd;
}

/* ELM327 command helper (services HTTP while waiting!) */
static int elm_cmd(i32 fd, const char *cmd, char *out, int max_out, int max_ms) {
    u64 clen = 0; while (cmd[clen]) clen++;
    if (SC(SYS_write, fd, cmd, clen, 0, 0, 0) <= 0) return -1;
    int pos = 0;
    int elapsed = 0;
    while (elapsed < max_ms && pos < max_out - 1) {
        serve_http_once();
        struct pollfd pfds[2];
        pfds[0].fd = fd; pfds[0].events = 1; pfds[0].revents = 0;
        int nfds = 1;
        if (g_sfd >= 0) { pfds[1].fd = g_sfd; pfds[1].events = 1; pfds[1].revents = 0; nfds = 2; }
        u64 ts[2] = { 0, 80000000UL }; /* 80ms */
        i64 r = SC(SYS_ppoll, pfds, nfds, ts, 0, 0, 0);
        if (nfds == 2 && (pfds[1].revents & 1)) serve_http_once();
        if (r > 0 && (pfds[0].revents & (1 | 16 | 8))) {
            i64 n = SC(SYS_read, fd, out + pos, (u64)(max_out - 1 - pos), 0, 0, 0);
            if (n <= 0) return -1;
            int done = 0;
            for (i64 i = 0; i < n; i++) if (out[pos + i] == '>') done = 1;
            pos += (int)n;
            out[pos] = 0;
            if (done) return pos;
        } else {
            elapsed += 80;
        }
    }
    out[pos] = 0;
    return pos;
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

/* Parse "41 <pid> <b0> <b1> ..." from ELM response (works with or without spaces) */
static int parse_pid(const char *s, u8 pid, u8 *out, int maxn) {
    u8 bs[32]; int nb = 0;
    for (int i = 0; s[i] && nb < 32; ) {
        int h1 = hex_val(s[i]);
        if (h1 >= 0 && s[i + 1]) {
            int h2 = hex_val(s[i + 1]);
            if (h2 >= 0) {
                bs[nb++] = (u8)((h1 << 4) | h2);
                i += 2;
                continue;
            }
        }
        i++;
    }
    for (int i = 0; i + 2 < nb; i++) {
        if (bs[i] == 0x41 && bs[i + 1] == pid) {
            int cnt = nb - (i + 2);
            if (cnt > maxn) cnt = maxn;
            for (int k = 0; k < cnt; k++) out[k] = bs[i + 2 + k];
            return cnt;
        }
    }
    return 0;
}

static i32 parse_volts_x10(const char *s) {
    for (int i = 0; s[i]; i++) {
        if (s[i] >= '0' && s[i] <= '9') {
            i32 whole = 0;
            while (s[i] >= '0' && s[i] <= '9') { whole = whole * 10 + (s[i++] - '0'); }
            i32 frac = 0;
            if (s[i] == '.' && s[i + 1] >= '0' && s[i + 1] <= '9') frac = s[i + 1] - '0';
            return whole * 10 + frac;
        }
    }
    return -1;
}

__attribute__((naked)) void _start(void) {
    __asm__ volatile("mov x0, sp\nb c_main\n");
}

void c_main(u64 *sp) {
    u64 argc = sp[0];
    char **argv = (char**)&sp[1];
    copy_str(g_mac, sizeof(g_mac), (argc >= 2 && argv[1]) ? argv[1] : "66:1E:87:04:34:D2");
    copy_str(g_status, sizeof(g_status), "STARTING");

    /* Open HTTP server on 0.0.0.0:8081 */
    g_sfd = (i32)SC(SYS_socket, AF_INET, SOCK_STREAM, 0, 0, 0, 0);
    i32 one = 1;
    SC(SYS_setsock, g_sfd, SOL_SOCKET, SO_REUSEADDR, &one, 4, 0);
    struct sockaddr_in addr;
    for (u32 i = 0; i < sizeof(addr); i++) ((u8*)&addr)[i] = 0;
    addr.sin_family = AF_INET;
    addr.sin_port = (u16)((8081 >> 8) | ((8081 & 0xff) << 8));
    addr.sin_addr = 0;
    SC(SYS_bind, g_sfd, &addr, sizeof(addr), 0, 0, 0);
    SC(SYS_listen, g_sfd, 8, 0, 0, 0, 0);

    for (;;) {
        g_connected = 0;
        copy_str(g_status, sizeof(g_status), "CONNECTING_BT");
        serve_http_once();
        i32 bt = bt_connect_spp(g_mac);
        if (bt < 0) {
            copy_str(g_status, sizeof(g_status), "BT_WAIT");
            for (int w = 0; w < 25; w++) { serve_http_once(); sleep_ms(100); }
            continue;
        }

        char rsp[256];
        copy_str(g_status, sizeof(g_status), "INIT_ELM");
        if (elm_cmd(bt, "ATZ\r", rsp, sizeof(rsp), 2500) < 0) { SC(SYS_close, bt, 0,0,0,0,0); continue; }
        elm_cmd(bt, "ATE0\r", rsp, sizeof(rsp), 800);
        elm_cmd(bt, "ATL0\r", rsp, sizeof(rsp), 800);
        elm_cmd(bt, "ATS0\r", rsp, sizeof(rsp), 800);
        elm_cmd(bt, "ATST10\r", rsp, sizeof(rsp), 800);
        elm_cmd(bt, "ATSP5\r", rsp, sizeof(rsp), 800);

        copy_str(g_status, sizeof(g_status), "INIT_ECU");
        if (elm_cmd(bt, "0100\r", rsp, sizeof(rsp), 6000) < 0) { SC(SYS_close, bt, 0,0,0,0,0); continue; }
        u8 d[8];
        if (parse_pid(rsp, 0x00, d, 4) < 4) {
            copy_str(g_status, sizeof(g_status), "ECU_OFF");
            SC(SYS_close, bt, 0,0,0,0,0);
            for (int w = 0; w < 30; w++) { serve_http_once(); sleep_ms(100); }
            continue;
        }

        g_connected = 1;
        copy_str(g_status, sizeof(g_status), "LIVE");
        u32 cycle = 0;

        for (;;) {
            int ok = 1;
            /* Fast live PIDs */
            if (elm_cmd(bt, "010C\r", rsp, sizeof(rsp), 1000) < 0) { ok = 0; }
            else if (parse_pid(rsp, 0x0C, d, 2) >= 2) g_rpm_x4 = ((i32)d[0] << 8) | d[1];

            if (ok && elm_cmd(bt, "0111\r", rsp, sizeof(rsp), 1000) < 0) ok = 0;
            else if (ok && parse_pid(rsp, 0x11, d, 1) >= 1) g_tps_raw = d[0];

            if (ok && elm_cmd(bt, "0104\r", rsp, sizeof(rsp), 1000) < 0) ok = 0;
            else if (ok && parse_pid(rsp, 0x04, d, 1) >= 1) g_load_raw = d[0];

            if (ok && elm_cmd(bt, "010B\r", rsp, sizeof(rsp), 1000) < 0) ok = 0;
            else if (ok && parse_pid(rsp, 0x0B, d, 1) >= 1) g_map_kpa = d[0];

            if (ok && elm_cmd(bt, "010E\r", rsp, sizeof(rsp), 1000) < 0) ok = 0;
            else if (ok && parse_pid(rsp, 0x0E, d, 1) >= 1) g_timing_raw = d[0];

            if (ok && elm_cmd(bt, "0106\r", rsp, sizeof(rsp), 1000) < 0) ok = 0;
            else if (ok && parse_pid(rsp, 0x06, d, 1) >= 1) g_stft_raw = d[0];

            if (ok && elm_cmd(bt, "0107\r", rsp, sizeof(rsp), 1000) < 0) ok = 0;
            else if (ok && parse_pid(rsp, 0x07, d, 1) >= 1) g_ltft_raw = d[0];

            if (ok && elm_cmd(bt, "0114\r", rsp, sizeof(rsp), 1000) < 0) ok = 0;
            else if (ok && parse_pid(rsp, 0x14, d, 2) >= 1) g_o2_1_raw = d[0];

            if (ok && elm_cmd(bt, "0105\r", rsp, sizeof(rsp), 1000) < 0) ok = 0;
            else if (ok && parse_pid(rsp, 0x05, d, 1) >= 1) g_ect_raw = d[0];

            if (ok && elm_cmd(bt, "010F\r", rsp, sizeof(rsp), 1000) < 0) ok = 0;
            else if (ok && parse_pid(rsp, 0x0F, d, 1) >= 1) g_iat_raw = d[0];

            if (ok && elm_cmd(bt, "010D\r", rsp, sizeof(rsp), 1000) < 0) ok = 0;
            else if (ok && parse_pid(rsp, 0x0D, d, 1) >= 1) g_speed_kph = d[0];

            if (ok && elm_cmd(bt, "ATRV\r", rsp, sizeof(rsp), 800) < 0) ok = 0;
            else if (ok) { i32 vx = parse_volts_x10(rsp); if (vx > 0) g_volts_x10 = vx; }

            /* Slow PIDs every 10 cycles */
            if (ok && (cycle % 10 == 0)) {
                if (elm_cmd(bt, "0103\r", rsp, sizeof(rsp), 1000) >= 0 && parse_pid(rsp, 0x03, d, 1) >= 1)
                    g_fuel_sys = d[0];
                if (elm_cmd(bt, "012F\r", rsp, sizeof(rsp), 1000) >= 0 && parse_pid(rsp, 0x2F, d, 1) >= 1)
                    g_fuel_raw = d[0];
                if (elm_cmd(bt, "0133\r", rsp, sizeof(rsp), 1000) >= 0 && parse_pid(rsp, 0x33, d, 1) >= 1)
                    g_baro_kpa = d[0];
                if (elm_cmd(bt, "011F\r", rsp, sizeof(rsp), 1000) >= 0 && parse_pid(rsp, 0x1F, d, 2) >= 2)
                    g_runtime_s = ((i32)d[0] << 8) | d[1];
                if (elm_cmd(bt, "017F\r", rsp, sizeof(rsp), 1000) >= 0 && parse_pid(rsp, 0x7F, d, 5) >= 5)
                    g_eng_sec = ((i32)d[1] << 24) | ((i32)d[2] << 16) | ((i32)d[3] << 8) | d[4];
                if (elm_cmd(bt, "0101\r", rsp, sizeof(rsp), 1000) >= 0 && parse_pid(rsp, 0x01, d, 1) >= 1)
                    g_dtc_cnt = d[0] & 0x7F;
            }

            if (!ok) break;
            g_polls++;
            cycle++;
            log_write_row();
            serve_http_once();
        }
        SC(SYS_close, bt, 0,0,0,0,0);
    }
}
