/* canlite on a real (virtual) Linux CAN interface.
 *
 * What it does, on a SocketCAN interface such as vcan0:
 *   1. sends classic, extended, remote and FD frames from one raw socket to another
 *      and checks they arrive unchanged,
 *   2. runs canlite's ISO-TP-lite against the Linux kernel's own ISO-TP
 *      implementation (can-isotp), in both directions, with classic 8-byte frames
 *      and with 64-byte FD frames, with different block sizes and STmin,
 *   3. writes every frame it saw on the wire to a candump -L style log file.
 *
 * If the interface is missing it prints SKIP and exits 0. See tools/vcan_demo.sh,
 * which makes vcan0 inside a private network namespace so no root is needed.
 *
 * Usage: vcan_demo [interface] [logfile]
 */
#ifdef __linux__

#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <linux/can.h>
#include <linux/can/isotp.h>
#include <linux/can/raw.h>

#include "canlite/can_bus.h"
#include "canlite/isotp.h"

static int g_failures;
static FILE *g_log;
static const char *g_ifname = "vcan0";
static struct timespec g_start;

static uint64_t elapsed_ns(void) {
    struct timespec now;
    (void)clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)(now.tv_sec - g_start.tv_sec) * 1000000000ULL +
           (uint64_t)(now.tv_nsec - g_start.tv_nsec);
}

static uint32_t now_ms(void) {
    return (uint32_t)(elapsed_ns() / 1000000ULL);
}

static void report(bool ok, const char *what) {
    (void)printf("%s: %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) {
        g_failures++;
    }
}

/* ------------------------------------------------------------ raw sockets */

static int open_raw(int ifindex) {
    const int s = socket(PF_CAN, SOCK_RAW, CAN_RAW);
    if (s < 0) {
        return -1;
    }
    const int on = 1;
    if (setsockopt(s, SOL_CAN_RAW, CAN_RAW_FD_FRAMES, &on, sizeof(on)) < 0) {
        (void)close(s);
        return -1;
    }
    struct sockaddr_can addr;
    memset(&addr, 0, sizeof(addr));
    addr.can_family = AF_CAN;
    addr.can_ifindex = ifindex;
    if (bind(s, (const struct sockaddr *)&addr, sizeof(addr)) < 0) {
        (void)close(s);
        return -1;
    }
    return s;
}

static void to_linux(const can_frame_t *f, struct canfd_frame *out) {
    memset(out, 0, sizeof(*out));
    out->can_id = f->id;
    if ((f->flags & CAN_FLAG_EXT) != 0U) {
        out->can_id |= CAN_EFF_FLAG;
    }
    if ((f->flags & CAN_FLAG_RTR) != 0U) {
        out->can_id |= CAN_RTR_FLAG;
    }
    out->len = f->len;
    if ((f->flags & CAN_FLAG_BRS) != 0U) {
        out->flags |= CANFD_BRS;
    }
    if ((f->flags & CAN_FLAG_ESI) != 0U) {
        out->flags |= CANFD_ESI;
    }
    if ((f->flags & CAN_FLAG_RTR) == 0U) {
        memcpy(out->data, f->data, f->len);
    }
}

static void from_linux(const struct canfd_frame *in, bool fd, can_frame_t *out) {
    memset(out, 0, sizeof(*out));
    const bool ext = (in->can_id & CAN_EFF_FLAG) != 0U;
    out->id = in->can_id & (ext ? CAN_EFF_MASK : CAN_SFF_MASK);
    out->flags = (uint8_t)(ext ? CAN_FLAG_EXT : 0U);
    if ((in->can_id & CAN_RTR_FLAG) != 0U) {
        out->flags |= CAN_FLAG_RTR;
    }
    if (fd) {
        out->flags |= CAN_FLAG_FD;
        out->flags |= (uint8_t)((in->flags & CANFD_BRS) != 0U ? CAN_FLAG_BRS : 0U);
        out->flags |= (uint8_t)((in->flags & CANFD_ESI) != 0U ? CAN_FLAG_ESI : 0U);
    }
    out->len = in->len;
    if ((out->flags & CAN_FLAG_RTR) == 0U) {
        memcpy(out->data, in->data, in->len);
    }
}

static int send_frame(int s, const can_frame_t *f) {
    struct canfd_frame cf;
    to_linux(f, &cf);
    const size_t size = ((f->flags & CAN_FLAG_FD) != 0U) ? CANFD_MTU : CAN_MTU;
    return (write(s, &cf, size) == (ssize_t)size) ? 0 : -1;
}

/* 1 = got a frame, 0 = nothing waiting, -1 = error */
static int recv_frame(int s, can_frame_t *f) {
    struct canfd_frame cf;
    const ssize_t n = recv(s, &cf, sizeof(cf), MSG_DONTWAIT);
    if (n < 0) {
        return (errno == EAGAIN || errno == EWOULDBLOCK) ? 0 : -1;
    }
    if (n != (ssize_t)CAN_MTU && n != (ssize_t)CANFD_MTU) {
        return -1;
    }
    from_linux(&cf, n == (ssize_t)CANFD_MTU, f);
    return 1;
}

static void log_frame(const can_frame_t *f) {
    if (g_log == NULL) {
        return;
    }
    can_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = CAN_EV_FRAME;
    ev.t_ns = elapsed_ns();
    ev.frame = *f;
    char line[256];
    if (can_event_format(&ev, g_ifname, line, sizeof(line)) > 0) {
        (void)fprintf(g_log, "%s\n", line);
    }
}

/* The logger socket sees every frame the others put on the wire. */
static void drain_logger(int logger) {
    can_frame_t f;
    while (recv_frame(logger, &f) == 1) {
        log_frame(&f);
    }
}

/* ------------------------------------------------------- 1: raw frame test */

static void test_raw_frames(int tx, int rx, int logger) {
    static const can_frame_t cases[] = {
        {0x123, 0, 8, {1, 2, 3, 4, 5, 6, 7, 8}},
        {0x7FF, 0, 0, {0}},
        {0x1ABCDE01, CAN_FLAG_EXT, 3, {0xA0, 0xA1, 0xA2}},
        {0x321, CAN_FLAG_RTR, 4, {0}},
        {0x456, CAN_FLAG_FD, 12, {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12}},
        {0x1FFFFFF0, CAN_FLAG_FD | CAN_FLAG_EXT | CAN_FLAG_BRS, 64, {0}},
    };
    unsigned ok = 0U;
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        can_frame_t sent = cases[i];
        if (sent.len == 64U) {
            for (uint8_t k = 0; k < 64U; k++) {
                sent.data[k] = (uint8_t)(k * 3U);
            }
        }
        if (send_frame(tx, &sent) != 0) {
            continue;
        }
        struct pollfd p = {rx, POLLIN, 0};
        can_frame_t got;
        if (poll(&p, 1, 500) == 1 && recv_frame(rx, &got) == 1 && can_frame_equal(&sent, &got)) {
            ok++;
        }
    }
    drain_logger(logger);
    char what[96];
    (void)snprintf(what, sizeof(what), "raw frames over %s: %u of %zu arrived unchanged", g_ifname,
                   ok, sizeof(cases) / sizeof(cases[0]));
    report(ok == sizeof(cases) / sizeof(cases[0]), what);
}

/* ---------------------------------------------- 2: ISO-TP against the kernel */

typedef struct {
    int raw; /* canlite's socket */
    int logger;
    int kernel; /* the kernel ISO-TP socket */
    isotp_t tp;
    uint8_t buf[4096];
} duel_t;

static void duel_pump(duel_t *d, uint32_t ms) {
    struct pollfd p[2] = {{d->raw, POLLIN, 0}, {d->kernel, POLLIN, 0}};
    (void)poll(p, 2, (int)ms);
    can_frame_t f;
    while (recv_frame(d->raw, &f) == 1) {
        (void)isotp_on_frame(&d->tp, &f, now_ms());
    }
    while (isotp_poll(&d->tp, now_ms(), &f) == CL_OK) {
        (void)send_frame(d->raw, &f);
    }
    drain_logger(d->logger);
}

static int open_kernel_isotp(int ifindex, uint32_t rx_id, uint32_t tx_id, uint8_t bs, uint8_t stmin,
                             bool fd) {
    const int k = socket(PF_CAN, SOCK_DGRAM, CAN_ISOTP);
    if (k < 0) {
        return -1;
    }
    struct can_isotp_fc_options fc;
    memset(&fc, 0, sizeof(fc));
    fc.bs = bs;
    fc.stmin = stmin;
    if (setsockopt(k, SOL_CAN_ISOTP, CAN_ISOTP_RECV_FC, &fc, sizeof(fc)) < 0) {
        (void)close(k);
        return -1;
    }
    if (fd) {
        struct can_isotp_ll_options ll;
        memset(&ll, 0, sizeof(ll));
        ll.mtu = CANFD_MTU;
        ll.tx_dl = 64;
        ll.tx_flags = 0;
        if (setsockopt(k, SOL_CAN_ISOTP, CAN_ISOTP_LL_OPTS, &ll, sizeof(ll)) < 0) {
            (void)close(k);
            return -1;
        }
    }
    struct sockaddr_can addr;
    memset(&addr, 0, sizeof(addr));
    addr.can_family = AF_CAN;
    addr.can_ifindex = ifindex;
    addr.can_addr.tp.rx_id = rx_id;
    addr.can_addr.tp.tx_id = tx_id;
    if (bind(k, (const struct sockaddr *)&addr, sizeof(addr)) < 0) {
        (void)close(k);
        return -1;
    }
    (void)fcntl(k, F_SETFL, O_NONBLOCK);
    return k;
}

static void make_payload(uint8_t *p, size_t n, uint8_t seed) {
    for (size_t i = 0; i < n; i++) {
        p[i] = (uint8_t)(seed + i * 5U + (i >> 7U));
    }
}

/* canlite sends, the kernel receives. */
static bool canlite_to_kernel(int ifindex, int raw, int logger, size_t len, uint8_t frame_len,
                              uint8_t kernel_bs, uint8_t kernel_stmin) {
    static duel_t d;
    memset(&d, 0, sizeof(d));
    d.raw = raw;
    d.logger = logger;
    d.kernel = open_kernel_isotp(ifindex, 0x7E0, 0x7E8, kernel_bs, kernel_stmin, frame_len > 8U);
    if (d.kernel < 0) {
        return false;
    }
    isotp_cfg_t c;
    memset(&c, 0, sizeof(c));
    c.tx_id = 0x7E0;
    c.rx_id = 0x7E8;
    c.frame_len = frame_len;
    c.pad_byte = 0xCC;
    c.timeout_ms = 1000;
    bool ok = isotp_init(&d.tp, &c, d.buf, sizeof(d.buf)) == CL_OK;
    static uint8_t msg[4096];
    static uint8_t got[4096];
    make_payload(msg, len, (uint8_t)len);
    ok = ok && isotp_send(&d.tp, msg, len, now_ms()) == CL_OK;
    ssize_t n = 0;
    const uint32_t deadline = now_ms() + 5000U;
    while (ok && n <= 0 && now_ms() < deadline) {
        duel_pump(&d, 5);
        n = recv(d.kernel, got, sizeof(got), MSG_DONTWAIT);
    }
    ok = ok && n == (ssize_t)len && memcmp(got, msg, len) == 0 && isotp_tx_result(&d.tp) == CL_OK;
    (void)close(d.kernel);
    return ok;
}

/* The kernel sends, canlite receives. */
static bool kernel_to_canlite(int ifindex, int raw, int logger, size_t len, uint8_t frame_len,
                              uint8_t our_bs, uint8_t our_stmin) {
    static duel_t d;
    memset(&d, 0, sizeof(d));
    d.raw = raw;
    d.logger = logger;
    d.kernel = open_kernel_isotp(ifindex, 0x7E0, 0x7E8, 0, 0, frame_len > 8U);
    if (d.kernel < 0) {
        return false;
    }
    isotp_cfg_t c;
    memset(&c, 0, sizeof(c));
    c.tx_id = 0x7E0;
    c.rx_id = 0x7E8;
    c.frame_len = frame_len;
    c.block_size = our_bs;
    c.stmin = our_stmin;
    c.timeout_ms = 1000;
    bool ok = isotp_init(&d.tp, &c, d.buf, sizeof(d.buf)) == CL_OK;
    static uint8_t msg[4096];
    make_payload(msg, len, (uint8_t)(len + 1U));
    ok = ok && write(d.kernel, msg, len) == (ssize_t)len;
    const uint8_t *got = NULL;
    size_t got_len = 0U;
    const uint32_t deadline = now_ms() + 5000U;
    while (ok && isotp_rx_take(&d.tp, &got, &got_len) != CL_OK && now_ms() < deadline) {
        duel_pump(&d, 5);
    }
    ok = ok && got != NULL && got_len == len && memcmp(got, msg, len) == 0;
    (void)close(d.kernel);
    return ok;
}

static void test_isotp_interop(int ifindex, int raw, int logger) {
    static const struct {
        size_t len;
        uint8_t frame_len;
        uint8_t bs;
        uint8_t stmin;
    } runs[] = {
        {5, 8, 0, 0},   {7, 8, 0, 0},     {8, 8, 0, 0},     {100, 8, 0, 0},
        {300, 8, 4, 2}, {1000, 8, 8, 0},  {4095, 8, 0, 0},  {62, 64, 0, 0},
        {63, 64, 0, 0}, {1000, 64, 3, 1}, {4095, 64, 0, 0},
    };
    for (size_t i = 0; i < sizeof(runs) / sizeof(runs[0]); i++) {
        char what[128];
        (void)snprintf(what, sizeof(what),
                       "canlite -> kernel ISO-TP: %zu bytes, %u-byte frames, BS %u STmin %u ms",
                       runs[i].len, runs[i].frame_len, runs[i].bs, runs[i].stmin);
        report(canlite_to_kernel(ifindex, raw, logger, runs[i].len, runs[i].frame_len, runs[i].bs,
                                 runs[i].stmin),
               what);
        (void)snprintf(what, sizeof(what),
                       "kernel ISO-TP -> canlite: %zu bytes, %u-byte frames, BS %u STmin %u ms",
                       runs[i].len, runs[i].frame_len, runs[i].bs, runs[i].stmin);
        report(kernel_to_canlite(ifindex, raw, logger, runs[i].len, runs[i].frame_len, runs[i].bs,
                                 runs[i].stmin),
               what);
    }
}

int main(int argc, char **argv) {
    if (argc > 1) {
        g_ifname = argv[1];
    }
    (void)clock_gettime(CLOCK_MONOTONIC, &g_start);
    const unsigned ifindex = if_nametoindex(g_ifname);
    if (ifindex == 0U) {
        (void)printf("SKIP: interface %s does not exist (see tools/vcan_demo.sh)\n", g_ifname);
        return 0;
    }
    const int tx = open_raw((int)ifindex);
    const int rx = open_raw((int)ifindex);
    const int raw = open_raw((int)ifindex);
    const int logger = open_raw((int)ifindex);
    if (tx < 0 || rx < 0 || raw < 0 || logger < 0) {
        (void)printf("SKIP: cannot open CAN sockets on %s: %s\n", g_ifname, strerror(errno));
        return 0;
    }
    if (argc > 2) {
        g_log = fopen(argv[2], "w");
        if (g_log != NULL) {
            (void)fprintf(
                g_log, "# canlite vcan_demo: real SocketCAN traffic on %s (a virtual interface)\n",
                g_ifname);
        }
    }
    test_raw_frames(tx, rx, logger);
    const int probe = socket(PF_CAN, SOCK_DGRAM, CAN_ISOTP);
    if (probe < 0) {
        (void)printf("SKIP: the kernel has no ISO-TP support (can-isotp): %s\n", strerror(errno));
    } else {
        (void)close(probe);
        test_isotp_interop((int)ifindex, raw, logger);
    }
    if (g_log != NULL) {
        (void)fclose(g_log);
    }
    (void)printf("%s\n", g_failures == 0 ? "ALL PASSED" : "SOME FAILED");
    return g_failures == 0 ? 0 : 1;
}

#else

#include <stdio.h>

int main(void) {
    (void)printf("SKIP: SocketCAN needs Linux\n");
    return 0;
}

#endif
