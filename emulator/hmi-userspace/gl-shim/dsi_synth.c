/* Local synthetic DSI responders for the HMI services already
 * requested, plus DSIKeyPanel and DSIDisplayManagement.
 * Intercepts the firmware kipc device nodes and answers with
 * firmware welcome packets plus generic placeholder values.
 * No vehicle connection.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <time.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <ucontext.h>
#include <unistd.h>

#define MAX_FD 32
#define MAX_PKT 128
#define PAYLOAD_MAX 0x6800

#define PID_HMI 0x8000ull
#define PID_BAP 0x10ull
#define PID_MCU 0x400000ull
#define PID_PERS 0x10000000000000ull
#define PID_DIAG 0x800000000000000ull
#define PID_KEY 0x80000000000ull
#define PID_DISP 0x4000ull

struct msgpkt {
    uint64_t source;
    uint64_t dest;
    uint32_t length;
    uint32_t pad;
    char *data;
};

struct packet {
    uint64_t source;
    uint32_t length;
    unsigned char data[512];
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t have_pkt = PTHREAD_COND_INITIALIZER;
static int read_fds[MAX_FD];
static int write_fds[MAX_FD];
static int nread, nwrite;
static struct packet queue[MAX_PKT];
static int qhead, qcount;
static int welcomes_sent;
static int time_sent, vehicle_sent, key_sent;
static void queue_diagnosis_locked(void);
static int diagnosis_payload(uint32_t ns, uint64_t key, unsigned char *out, int cap);

static int real_openat(int dirfd, const char *path, int flags, mode_t mode) {
    return (int)syscall(SYS_openat, dirfd, path, flags, mode);
}

static int real_ioctl(int fd, unsigned long req, void *arg) {
    return (int)syscall(SYS_ioctl, fd, req, arg);
}

static int real_close(int fd) {
    return (int)syscall(SYS_close, fd);
}

static int is_csr(const char *path) { return path && strcmp(path, "/dev/csr") == 0; }
static int is_css(const char *path) { return path && strcmp(path, "/dev/css") == 0; }

static int known_fd(int *fds, int n, int fd) {
    int i;
    for (i = 0; i < n; i++) if (fds[i] == fd) return 1;
    return 0;
}

static void remember(int *fds, int *n, int fd) {
    if (*n < MAX_FD) fds[(*n)++] = fd;
}

static void forget(int *fds, int *n, int fd) {
    int i;
    for (i = 0; i < *n; i++) {
        if (fds[i] == fd) {
            fds[i] = fds[*n - 1];
            (*n)--;
            return;
        }
    }
}

static void put32(unsigned char *p, uint32_t v) {
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
    p[2] = (unsigned char)(v >> 16);
    p[3] = (unsigned char)(v >> 24);
}

static uint32_t get32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void enqueue_locked(uint64_t source, const unsigned char *data, uint32_t length) {
    struct packet *pkt;
    if (qcount >= MAX_PKT || length > sizeof queue[0].data) {
        fprintf(stderr, "dsi-synth: drop packet source 0x%llx len %u qcount %d\n",
                (unsigned long long)source, length, qcount);
        return;
    }
    pkt = &queue[(qhead + qcount) % MAX_PKT];
    pkt->source = source;
    pkt->length = length;
    memcpy(pkt->data, data, length);
    qcount++;
    pthread_cond_broadcast(&have_pkt);
}

static void welcome_locked(void) {
    unsigned char pers[20];
    unsigned char mcu[12];
    unsigned char bap[20];
    unsigned char key[20];
    unsigned char disp[20];
    if (welcomes_sent) return;
    welcomes_sent = 1;
    memset(pers, 0, sizeof pers);
    put32(pers, 9000);
    memcpy(pers + 12, "WELCOME", 8);
    enqueue_locked(PID_PERS, pers, 20);
    memset(mcu, 0, sizeof mcu);
    put32(mcu, 9000);
    memcpy(mcu + 4, "WELCOME", 8);
    enqueue_locked(PID_MCU, mcu, 12);
    memset(bap, 0, sizeof bap);
    put32(bap, 9000);
    memcpy(bap + 12, "WELCOME", 8);
    enqueue_locked(PID_BAP, bap, 20);
    memset(key, 0, sizeof key);
    put32(key, 9000);
    memcpy(key + 12, "WELCOME", 8);
    enqueue_locked(PID_KEY, key, 20);
    memset(disp, 0, sizeof disp);
    put32(disp, 9000);
    memcpy(disp + 12, "WELCOME", 8);
    enqueue_locked(PID_DISP, disp, 20);
    fprintf(stderr, "dsi-synth: queued welcomes for persistence, power, time, vehicle, keypanel, display\n");
    queue_diagnosis_locked();
}

/* ValuesFromDiag is filled only from domain 0x800000000000000 before the
 * first readBuffer. Lookup is by 16-bit key. Clock coding needs key 2845
 * bit and car-function key 2843 bit. At least 44 packets set the MCU flag. */
static void queue_diagnosis_locked(void) {
    static const struct {
        uint32_t ns;
        uint64_t key;
    } keys[] = {
        {50331648u, 61831}, {50331648u, 61836}, {50331648u, 61841}, {50331648u, 61859},
        {33554432u, 1536}, {16777472u, 2843},
        {16777216u, 1363}, {16777216u, 2834}, {16777216u, 2906}, {16777216u, 1361},
        {16777216u, 2863}, {16777216u, 2889}, {16777216u, 1368}, {16777216u, 9282},
        {16777216u, 1365}, {16777216u, 1372}, {16777216u, 2854}, {16777216u, 2433},
        {16777216u, 1370}, {16777216u, 1371}, {16777216u, 1367}, {16777216u, 1364},
        {16777216u, 2888}, {16777216u, 2845}, {16777216u, 2539}, {16777216u, 2883},
        {16777216u, 1369}, {16777216u, 2438}, {16777216u, 2867}, {16777216u, 2818},
        {16777216u, 2507}, {16777216u, 9279}, {16777216u, 1285}, {16777216u, 1366},
        {16777216u, 1360}, {16777216u, 1278}, {16777216u, 1362}, {16777216u, 3640},
        {16777216u, 1302}, {16777216u, 1393}, {16777216u, 1298}, {16777216u, 1409},
        {16777216u, 1331}, {16777216u, 1328}, {16777216u, 1308},
        {67108864u, 29193}, {67108864u, 29197},
    };
    int i, queued = 0;
    for (i = 0; i < (int)(sizeof keys / sizeof keys[0]); i++) {
        unsigned char payload[256];
        unsigned char pkt[5 + 256];
        int len = diagnosis_payload(keys[i].ns, keys[i].key, payload, (int)sizeof payload);
        if (len < 1) continue;
        memset(pkt, 0, 5);
        pkt[3] = (unsigned char)((keys[i].key >> 8) & 0xff);
        pkt[4] = (unsigned char)(keys[i].key & 0xff);
        memcpy(pkt + 5, payload, (size_t)len);
        enqueue_locked(PID_DIAG, pkt, (uint32_t)(5 + len));
        queued++;
    }
    fprintf(stderr, "dsi-synth: queued %d diagnosis keys on domain 0x800000000000000\n", queued);
}

static int read_varint(const unsigned char *p, int n, int *i, uint64_t *out) {
    uint64_t v = 0;
    int shift = 0;
    while (*i < n && shift < 64) {
        unsigned char b = p[(*i)++];
        v |= (uint64_t)(b & 0x7f) << shift;
        if ((b & 0x80) == 0) { *out = v; return 0; }
        shift += 7;
    }
    return -1;
}

static int parse_ns_key(const unsigned char *p, int n, uint32_t *ns, uint64_t *key) {
    int i = 0;
    *ns = 0;
    *key = 0;
    while (i < n) {
        uint64_t tag, val;
        if (read_varint(p, n, &i, &tag) != 0) return -1;
        if ((tag & 7) == 0) {
            if (read_varint(p, n, &i, &val) != 0) return -1;
            if ((tag >> 3) == 1) *ns = (uint32_t)val;
            else if ((tag >> 3) == 2) *key = val;
        } else if ((tag & 7) == 2) {
            if (read_varint(p, n, &i, &val) != 0) return -1;
            if (val > (uint64_t)(n - i)) return -1;
            i += (int)val;
        } else if ((tag & 7) == 5) {
            i += 4;
        } else if ((tag & 7) == 1) {
            i += 8;
        } else return -1;
    }
    return 0;
}

static int put_varint(unsigned char *out, int cap, int n, uint64_t v) {
    while (v >= 0x80) {
        if (n >= cap) return -1;
        out[n++] = (unsigned char)(v | 0x80);
        v >>= 7;
    }
    if (n >= cap) return -1;
    out[n++] = (unsigned char)v;
    return n;
}

static int put_key(unsigned char *out, int cap, int n, uint32_t field, uint32_t wire) {
    return put_varint(out, cap, n, ((uint64_t)field << 3) | wire);
}

static int put_u32_field(unsigned char *out, int cap, int n, uint32_t field, uint32_t v) {
    n = put_key(out, cap, n, field, 0);
    if (n < 0) return -1;
    return put_varint(out, cap, n, v);
}

/* Power listener fields are protobuf sint32. A plain varint 1 decodes as -1,
 * and the ASL callbacks accept only validFlag 1. */
static int put_sint32_field(unsigned char *out, int cap, int n, uint32_t field, int32_t v) {
    uint32_t zz = ((uint32_t)v << 1) ^ (uint32_t)(v >> 31);
    return put_u32_field(out, cap, n, field, zz);
}

static int put_f32_field(unsigned char *out, int cap, int n, uint32_t field, float v) {
    uint32_t bits;
    n = put_key(out, cap, n, field, 5);
    if (n < 0 || n + 4 > cap) return -1;
    memcpy(&bits, &v, 4);
    out[n++] = (unsigned char)bits;
    out[n++] = (unsigned char)(bits >> 8);
    out[n++] = (unsigned char)(bits >> 16);
    out[n++] = (unsigned char)(bits >> 24);
    return n;
}

static int put_u64_field(unsigned char *out, int cap, int n, uint32_t field, uint64_t v) {
    n = put_key(out, cap, n, field, 0);
    if (n < 0) return -1;
    return put_varint(out, cap, n, v);
}

static int put_bytes_field(unsigned char *out, int cap, int n, uint32_t field, const unsigned char *v, uint32_t len) {
    n = put_key(out, cap, n, field, 2);
    if (n < 0) return -1;
    n = put_varint(out, cap, n, len);
    if (n < 0 || n + (int)len > cap) return -1;
    memcpy(out + n, v, len);
    return n + (int)len;
}

static void reply12(uint64_t source, uint32_t iface, uint32_t api, const unsigned char *body, uint32_t body_len) {
    unsigned char buf[512];
    if (12 + body_len > sizeof buf) return;
    put32(buf, iface);
    put32(buf + 4, 0);
    put32(buf + 8, api);
    if (body_len) memcpy(buf + 12, body, body_len);
    pthread_mutex_lock(&lock);
    enqueue_locked(source, buf, 12 + body_len);
    pthread_mutex_unlock(&lock);
}

/* Diagnosis reads need a payload of the length the HMI expects.
 * Clock coding uses adaptation value 447 and car-function boolean 1013.
 * Adaptation 447 is a 2-bit field at byte 61, bit 6 of the assembled
 * adaptation blob. That byte sits in key 2845, which starts at offset 44.
 * Car-function 1013 is bit 7 of byte 20 in key 2843. */
static int diagnosis_payload(uint32_t ns, uint64_t key, unsigned char *out, int cap) {
    static const struct {
        uint32_t ns;
        uint64_t key;
        int len;
    } known[] = {
        {50331648u, 61831, 11},
        {50331648u, 61836, 20},
        {50331648u, 61841, 11},
        {50331648u, 61859, 3},
        {33554432u, 1536, 25},
        {16777472u, 2843, 256},
        {16777216u, 1363, 3},
        {16777216u, 2834, 1},
        {16777216u, 2906, 8},
        {16777216u, 1361, 1},
        {16777216u, 2863, 1},
        {16777216u, 2889, 2},
        {16777216u, 1368, 4},
        {16777216u, 9282, 1},
        {16777216u, 1365, 6},
        {16777216u, 1372, 1},
        {16777216u, 2854, 3},
        {16777216u, 2433, 4},
        {16777216u, 1370, 2},
        {16777216u, 1371, 1},
        {16777216u, 1367, 3},
        {16777216u, 1364, 1},
        {16777216u, 2888, 2},
        {16777216u, 2845, 256},
        {16777216u, 2539, 23},
        {16777216u, 2883, 1},
        {16777216u, 1369, 8},
        {16777216u, 2438, 1},
        {16777216u, 2867, 1},
        {16777216u, 2818, 23},
        {16777216u, 2507, 2},
        {16777216u, 9279, 1},
        {16777216u, 1285, 3},
        {16777216u, 1366, 5},
        {16777216u, 1360, 10},
        {16777216u, 1278, 3},
        {16777216u, 1362, 2},
        {16777216u, 3640, 2},
        {16777216u, 1302, 1},
        {16777216u, 1393, 2},
        {16777216u, 1298, 2},
        {16777216u, 1409, 2},
        {16777216u, 1331, 1},
        {16777216u, 1328, 2},
        {16777216u, 1308, 2},
        {67108864u, 29193, 8},
        {67108864u, 29197, 8},
    };
    int i, len = -1;
    for (i = 0; i < (int)(sizeof known / sizeof known[0]); i++) {
        if (known[i].ns == ns && known[i].key == key) {
            len = known[i].len;
            break;
        }
    }
    if (len < 0 || len > cap) return -1;
    memset(out, 0, (size_t)len);
    if (ns == 16777472u && key == 2843 && len > 20) out[20] = (unsigned char)(out[20] | 0x80);
    if (ns == 16777216u && key == 2845 && len > 17) out[17] = (unsigned char)(out[17] | 0x40);
    return len;
}

static void persistence_read(uint32_t api, const unsigned char *body, uint32_t body_len) {
    uint32_t ns = 0;
    uint64_t key = 0;
    unsigned char pb[400];
    unsigned char diag[256];
    int n = 0;
    int diag_len;
    uint32_t resp = 0;
    parse_ns_key(body, (int)body_len, &ns, &key);
    n = put_u32_field(pb, (int)sizeof pb, n, 1, ns);
    n = put_u64_field(pb, (int)sizeof pb, n, 2, key);
    if (api == 1001 || api == 1019) {
        resp = 2001;
        n = put_u32_field(pb, (int)sizeof pb, n, 3, 0);
    } else if (api == 1003 || api == 1020) {
        resp = 2003;
        diag_len = diagnosis_payload(ns, key, diag, (int)sizeof diag);
        if (diag_len >= 0)
            n = put_bytes_field(pb, (int)sizeof pb, n, 3, diag, (uint32_t)diag_len);
        else
            n = put_bytes_field(pb, (int)sizeof pb, n, 3, (const unsigned char *)"", 0);
        if (diag_len >= 0)
            fprintf(stderr, "dsi-synth: diagnosis reply ns %u key %llu len %d\n",
                    ns, (unsigned long long)key, diag_len);
    } else if (api == 1005 || api == 1021) {
        resp = 2006;
        n = put_bytes_field(pb, (int)sizeof pb, n, 3, (const unsigned char *)"placeholder", 11);
    } else if (api == 1007 || api == 1022) {
        resp = 2008;
        n = put_u32_field(pb, (int)sizeof pb, n, 3, 0);
    } else if (api == 1009 || api == 1023) {
        resp = 2009;
        n = put_bytes_field(pb, (int)sizeof pb, n, 3, (const unsigned char *)"placeholder", 11);
    } else {
        return;
    }
    n = put_u32_field(pb, (int)sizeof pb, n, 4, 0);
    if (n < 0) return;
    reply12(PID_PERS, 1401, resp, pb, (uint32_t)n);
    fprintf(stderr, "dsi-synth: persistence placeholder reply api %u\n", resp);
}

static void push_power(void) {
    unsigned char pb[16];
    unsigned char clamp[8];
    unsigned char nested[16];
    int n = 0, cn = 0, nn = 0;
    /* POWERSTATE_ON is 1. The first MCU write arrives before the power
     * handler exists, so every later MCU write resends the same state. */
    n = put_sint32_field(pb, (int)sizeof pb, n, 1, 1);
    n = put_sint32_field(pb, (int)sizeof pb, n, 2, 0);
    n = put_sint32_field(pb, (int)sizeof pb, n, 3, 1);
    if (n > 0) reply12(PID_MCU, 1101, 1, pb, (uint32_t)n);
    /* Clamp 15 is listener api 4. Status clock visibility uses that flag.
     * The nested clamp bits are bools. The valid flag is sint32. */
    cn = put_u32_field(clamp, (int)sizeof clamp, cn, 1, 0);
    cn = put_u32_field(clamp, (int)sizeof clamp, cn, 2, 1);
    cn = put_u32_field(clamp, (int)sizeof clamp, cn, 3, 0);
    cn = put_u32_field(clamp, (int)sizeof clamp, cn, 4, 0);
    nn = put_bytes_field(nested, (int)sizeof nested, nn, 1, clamp, (uint32_t)cn);
    nn = put_sint32_field(nested, (int)sizeof nested, nn, 2, 1);
    if (nn > 0) reply12(PID_MCU, 1101, 4, nested, (uint32_t)nn);
    fprintf(stderr, "dsi-synth: power state 1 clamp15 active\n");
}

/* The qemu guest has no TZ, so localtime is UTC. Europe/Warsaw is the
 * host zone for this bench. ClockDate year, month, day and the date
 * valid flag are sint32, the same encoding as the clock fields.
 * DsiTimeDateApiHandler adds 2000 to ClockDate year, so the year field
 * is the offset from 2000. */
static void warsaw_now(struct tm *tm) {
    time_t now;
    setenv("TZ", "Europe/Warsaw", 1);
    tzset();
    now = time(NULL);
    localtime_r(&now, tm);
}

static void push_date(void) {
    unsigned char nested[24];
    unsigned char pb[40];
    int nn = 0, n = 0;
    struct tm tm;
    warsaw_now(&tm);
    nn = put_sint32_field(nested, (int)sizeof nested, nn, 1, tm.tm_year - 100);
    nn = put_sint32_field(nested, (int)sizeof nested, nn, 2, tm.tm_mon + 1);
    nn = put_sint32_field(nested, (int)sizeof nested, nn, 3, tm.tm_mday);
    n = put_bytes_field(pb, (int)sizeof pb, n, 1, nested, (uint32_t)nn);
    n = put_sint32_field(pb, (int)sizeof pb, n, 2, 1);
    if (n > 0) reply12(PID_BAP, 814, 2, pb, (uint32_t)n);
    fprintf(stderr, "dsi-synth: clock date %04d-%02d-%02d\n",
            tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
}

static void push_time(void) {
    unsigned char nested[48];
    unsigned char pb[64];
    int nn = 0, n = 0;
    struct tm tm;
    float zone_hours;
    /* ClockTime hours, minutes, seconds and updateClockTime validFlag are
     * sint32. DsiTimeDateApiHandler.updateClockTime stores the time only
     * when validFlag is 1. A plain varint 1 decodes as -1 and is dropped. */
    warsaw_now(&tm);
    zone_hours = (float)tm.tm_gmtoff / 3600.0f;
    nn = put_sint32_field(nested, (int)sizeof nested, nn, 1, tm.tm_hour);
    nn = put_sint32_field(nested, (int)sizeof nested, nn, 2, tm.tm_min);
    nn = put_sint32_field(nested, (int)sizeof nested, nn, 3, tm.tm_sec);
    nn = put_f32_field(nested, (int)sizeof nested, nn, 4, zone_hours);
    nn = put_u32_field(nested, (int)sizeof nested, nn, 5, tm.tm_isdst > 0 ? 1 : 0);
    n = put_bytes_field(pb, (int)sizeof pb, n, 1, nested, (uint32_t)nn);
    n = put_sint32_field(pb, (int)sizeof pb, n, 2, 1);
    if (n > 0) reply12(PID_BAP, 814, 3, pb, (uint32_t)n);
    push_date();
    time_sent = 1;
    fprintf(stderr, "dsi-synth: clock host %02d:%02d:%02d zone %.1f\n",
            tm.tm_hour, tm.tm_min, tm.tm_sec, zone_hours);
}

/* The HMI reads the clock a few times at startup and then waits for
 * updates. Keep sending the current Warsaw time after that first read. */
static void *clock_thread(void *arg) {
    (void)arg;
    for (;;) {
        sleep(1);
        if (time_sent) push_time();
    }
    return NULL;
}

static uint32_t pb_u32(const unsigned char *body, uint32_t body_len, uint32_t field) {
    int i = 0;
    while (i < (int)body_len) {
        uint64_t tag, val;
        if (read_varint(body, (int)body_len, &i, &tag) != 0) return 0;
        if ((tag & 7) == 0) {
            if (read_varint(body, (int)body_len, &i, &val) != 0) return 0;
            if ((tag >> 3) == field) return (uint32_t)val;
        } else if ((tag & 7) == 2) {
            if (read_varint(body, (int)body_len, &i, &val) != 0) return 0;
            if (val > (uint64_t)((int)body_len - i)) return 0;
            i += (int)val;
        } else if ((tag & 7) == 5) {
            i += 4;
        } else if ((tag & 7) == 1) {
            i += 8;
        } else {
            return 0;
        }
    }
    return 0;
}

/* Guest glibc is 2.23. Host headers otherwise bind these to newer versions. */
__asm__(".symver pthread_create, pthread_create@GLIBC_2.17");
__asm__(".symver pthread_detach, pthread_detach@GLIBC_2.17");

static int parse_touch_line(const char *s, int *gesture, int *x, int *y) {
    int vals[3] = {0, 0, 0};
    int i, neg;
    for (i = 0; i < 3; i++) {
        while (*s == ' ') s++;
        neg = 0;
        if (*s == '-') { neg = 1; s++; }
        if (*s < '0' || *s > '9') return -1;
        while (*s >= '0' && *s <= '9') {
            vals[i] = vals[i] * 10 + (*s - '0');
            s++;
        }
        if (neg) vals[i] = -vals[i];
    }
    *gesture = vals[0];
    *x = vals[1];
    *y = vals[2];
    return 0;
}

/* Screen presses use DSIKeyPanel updateTouchInput, api 28.
 * keyboardID 13 is the front touchscreen. Gesture 4 is press,
 * 5 is drag, and 3 is release. A release stays in the point
 * list so the hover handler can remove that point. */
static void send_touch_input(int gesture, int x, int y) {
    unsigned char point[32];
    unsigned char pb[96];
    int pn = 0, n = 0;
    struct timespec ts;
    int time_ms;
    int active;
    if (!key_sent) return;
    if (gesture != 3 && gesture != 4 && gesture != 5) return;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x > 1559) x = 1559;
    if (y > 699) y = 699;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    time_ms = (int)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
    pn = put_u32_field(point, (int)sizeof point, pn, 1, 0);
    pn = put_u32_field(point, (int)sizeof point, pn, 2, 1);
    pn = put_u32_field(point, (int)sizeof point, pn, 3, (uint32_t)gesture);
    pn = put_u32_field(point, (int)sizeof point, pn, 4, 0);
    pn = put_u32_field(point, (int)sizeof point, pn, 5, (uint32_t)x);
    pn = put_u32_field(point, (int)sizeof point, pn, 6, (uint32_t)y);
    if (pn < 0) return;
    active = (gesture == 3) ? 0 : 1;
    n = put_u32_field(pb, (int)sizeof pb, n, 1, 13);
    n = put_bytes_field(pb, (int)sizeof pb, n, 2, point, (uint32_t)pn);
    n = put_u32_field(pb, (int)sizeof pb, n, 3, (uint32_t)active);
    n = put_u32_field(pb, (int)sizeof pb, n, 4, 1);
    n = put_u32_field(pb, (int)sizeof pb, n, 5, (uint32_t)time_ms);
    n = put_u32_field(pb, (int)sizeof pb, n, 6, 1);
    if (n > 0) reply12(PID_KEY, 301, 28, pb, (uint32_t)n);
    fprintf(stderr, "dsi-synth: touch input gesture %d x %d y %d keyboard 13\n", gesture, x, y);
}

static void *touch_thread(void *arg) {
    const char *path = getenv("MOI3_TOUCH_SOCK");
    int srv;
    struct sockaddr_un addr;
    (void)arg;
    if (!path) path = "/tmp/moi3-touch.sock";
    unlink(path);
    srv = socket(AF_UNIX, SOCK_STREAM, 0);
    if (srv < 0) return NULL;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, path, sizeof addr.sun_path - 1);
    if (bind(srv, (struct sockaddr *)&addr, sizeof addr) || listen(srv, 1)) {
        close(srv);
        return NULL;
    }
    fprintf(stderr, "dsi-synth: touch socket %s\n", path);
    for (;;) {
        int fd = accept(srv, NULL, NULL);
        char buf[128];
        int used = 0;
        if (fd < 0) continue;
        for (;;) {
            ssize_t n = read(fd, buf + used, sizeof buf - 1 - (size_t)used);
            char *nl;
            if (n <= 0) break;
            used += (int)n;
            buf[used] = 0;
            while ((nl = strchr(buf, '\n')) != NULL) {
                int gesture = 0, x = 0, y = 0;
                *nl = 0;
                if (parse_touch_line(buf, &gesture, &x, &y) == 0) send_touch_input(gesture, x, y);
                used -= (int)(nl + 1 - buf);
                memmove(buf, nl + 1, (size_t)used + 1);
            }
            if (used >= (int)sizeof buf - 1) used = 0;
        }
        close(fd);
    }
}

static void push_keypanel_ready(void) {
    unsigned char pb[16];
    int n;
    if (key_sent) return;
    key_sent = 1;
    n = 0;
    n = put_u32_field(pb, (int)sizeof pb, n, 1, 0);
    n = put_u32_field(pb, (int)sizeof pb, n, 2, 1);
    if (n > 0) reply12(PID_KEY, 301, 19, pb, (uint32_t)n);
    n = 0;
    n = put_u32_field(pb, (int)sizeof pb, n, 1, 0);
    n = put_u32_field(pb, (int)sizeof pb, n, 2, 1);
    n = put_u32_field(pb, (int)sizeof pb, n, 3, 1);
    if (n > 0) reply12(PID_KEY, 301, 26, pb, (uint32_t)n);
    fprintf(stderr, "dsi-synth: keypanel placeholder ready\n");
}

static void keypanel_request(uint32_t api, const unsigned char *body, uint32_t body_len) {
    unsigned char pb[64];
    int n = 0;
    uint32_t keyboard = pb_u32(body, body_len, 1);
    if (api == 9999) {
        push_keypanel_ready();
        return;
    }
    if (api == 9998) return;
    if (api == 1010) {
        n = put_u32_field(pb, (int)sizeof pb, n, 1, keyboard);
        n = put_u32_field(pb, (int)sizeof pb, n, 2, 0);
        n = put_u32_field(pb, (int)sizeof pb, n, 3, 0);
        if (n > 0) reply12(PID_KEY, 301, 2001, pb, (uint32_t)n);
        fprintf(stderr, "dsi-synth: keypanel last-key placeholder\n");
        return;
    }
    if (api == 1013) {
        n = put_u32_field(pb, (int)sizeof pb, n, 1, keyboard);
        n = put_u32_field(pb, (int)sizeof pb, n, 2, pb_u32(body, body_len, 2));
        n = put_bytes_field(pb, (int)sizeof pb, n, 3, (const unsigned char *)"placeholder", 11);
        if (n > 0) reply12(PID_KEY, 301, 2002, pb, (uint32_t)n);
        fprintf(stderr, "dsi-synth: keypanel version placeholder\n");
        return;
    }
    if (api == 1009) {
        n = put_u32_field(pb, (int)sizeof pb, n, 1, keyboard);
        n = put_u32_field(pb, (int)sizeof pb, n, 2, pb_u32(body, body_len, 2));
        n = put_u32_field(pb, (int)sizeof pb, n, 3, 0);
        if (n > 0) reply12(PID_KEY, 301, 2000, pb, (uint32_t)n);
        fprintf(stderr, "dsi-synth: keypanel setting placeholder\n");
        return;
    }
    if (api == 1016) {
        n = put_u32_field(pb, (int)sizeof pb, n, 1, keyboard);
        n = put_u32_field(pb, (int)sizeof pb, n, 2, pb_u32(body, body_len, 2));
        n = put_u32_field(pb, (int)sizeof pb, n, 3, pb_u32(body, body_len, 3));
        n = put_u32_field(pb, (int)sizeof pb, n, 4, 0);
        n = put_bytes_field(pb, (int)sizeof pb, n, 5, (const unsigned char *)"", 0);
        if (n > 0) reply12(PID_KEY, 301, 2003, pb, (uint32_t)n);
        fprintf(stderr, "dsi-synth: keypanel property placeholder\n");
    }
}

static void push_vehicle(void) {
    unsigned char pb[16];
    int n = 0;
    if (vehicle_sent) return;
    vehicle_sent = 1;
    n = put_u32_field(pb, (int)sizeof pb, n, 1, 1);
    n = put_u32_field(pb, (int)sizeof pb, n, 2, 1);
    if (n > 0) reply12(PID_BAP, 830, 22, pb, (uint32_t)n);
    fprintf(stderr, "dsi-synth: vehicle standstill placeholder\n");
}

static void display_request(uint32_t api, const unsigned char *body, uint32_t body_len) {
    unsigned char pb[32];
    int n = 0;
    uint32_t id = pb_u32(body, body_len, 1);
    fprintf(stderr, "dsi-synth: display request api %u\n", api);
    if (api == 1043) {
        /* The HMI frame is 1560x700. Display 0 returns that size so the
         * painted image fills the frame instead of a 1280x640 inset. */
        uint32_t width = (id == 0) ? 1560u : 0u;
        uint32_t height = (id == 0) ? 700u : 0u;
        n = put_u32_field(pb, (int)sizeof pb, n, 1, id);
        n = put_u32_field(pb, (int)sizeof pb, n, 2, width);
        n = put_u32_field(pb, (int)sizeof pb, n, 3, height);
        n = put_u32_field(pb, (int)sizeof pb, n, 4, 0);
        if (n > 0) reply12(PID_DISP, 101, 2029, pb, (uint32_t)n);
        fprintf(stderr, "dsi-synth: display size %u %ux%u\n", id, width, height);
        return;
    }
    if (api == 1010) {
        n = put_u32_field(pb, (int)sizeof pb, n, 1, id);
        n = put_u32_field(pb, (int)sizeof pb, n, 2, 0);
        if (n > 0) reply12(PID_DISP, 101, 2004, pb, (uint32_t)n);
        fprintf(stderr, "dsi-synth: display power placeholder 0\n");
        return;
    }
    if (api == 1005) {
        n = put_u32_field(pb, (int)sizeof pb, n, 1, id);
        n = put_u32_field(pb, (int)sizeof pb, n, 2, 0);
        n = put_u32_field(pb, (int)sizeof pb, n, 3, 0);
        if (n > 0) reply12(PID_DISP, 101, 2000, pb, (uint32_t)n);
        fprintf(stderr, "dsi-synth: display extents placeholder 0x0\n");
        return;
    }
    if (api == 1022) {
        n = put_u32_field(pb, (int)sizeof pb, n, 1, id);
        n = put_u32_field(pb, (int)sizeof pb, n, 2, 0);
        if (n > 0) reply12(PID_DISP, 101, 2012, pb, (uint32_t)n);
        fprintf(stderr, "dsi-synth: display brightness placeholder 0\n");
        return;
    }
    if (api == 1013) {
        n = put_u32_field(pb, (int)sizeof pb, n, 1, id);
        n = put_u32_field(pb, (int)sizeof pb, n, 2, 0);
        if (n > 0) reply12(PID_DISP, 101, 2005, pb, (uint32_t)n);
        fprintf(stderr, "dsi-synth: surface brightness placeholder 0\n");
        return;
    }
    if (api == 1044) {
        fprintf(stderr, "dsi-synth: display available-displays request, firmware daemon sends no reply\n");
    }
}

static void crash_write(const char *s) {
    size_t n = 0;
    while (s[n]) n++;
    syscall(SYS_write, 2, s, n);
}

static void crash_hex(unsigned long v) {
    char buf[2 + sizeof(unsigned long) * 2];
    int i;
    buf[0] = '0';
    buf[1] = 'x';
    for (i = (int)sizeof(unsigned long) * 2 - 1; i >= 0; i--) {
        unsigned int d = (unsigned int)(v & 0xf);
        buf[2 + i] = (char)(d < 10 ? '0' + d : 'a' + (d - 10));
        v >>= 4;
    }
    syscall(SYS_write, 2, buf, sizeof buf);
}

static void crash_handler(int sig, siginfo_t *info, void *uctx) {
    ucontext_t *uc = (ucontext_t *)uctx;
    unsigned long pc = uc ? (unsigned long)uc->uc_mcontext.pc : 0;
    int fd;
    crash_write("dsi-synth: crash signal ");
    crash_hex((unsigned long)sig);
    crash_write(" pc ");
    crash_hex(pc);
    crash_write(" addr ");
    crash_hex(info ? (unsigned long)info->si_addr : 0);
    crash_write("\n");
    fd = (int)syscall(SYS_openat, AT_FDCWD, "/proc/self/maps", O_RDONLY, 0);
    if (fd >= 0) {
        char buf[512];
        for (;;) {
            long n = syscall(SYS_read, fd, buf, sizeof buf);
            if (n <= 0) break;
            syscall(SYS_write, 2, buf, (size_t)n);
        }
        syscall(SYS_close, fd);
    }
    signal(sig, SIG_DFL);
    raise(sig);
}

/* Power updates sent before the ASL listener registers are dropped.
 * Resend after startup so a later notification can apply ignition. */
static void *power_thread(void *arg) {
    int i;
    (void)arg;
    for (i = 0; i < 30; i++) {
        sleep(1);
        if (welcomes_sent) push_power();
    }
    return NULL;
}

__attribute__((constructor)) static void install_crash_handler(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = crash_handler;
    sa.sa_flags = SA_SIGINFO | SA_RESETHAND;
    sigemptyset(&sa.sa_mask);
    pthread_t thread;
    pthread_t power;
    pthread_t clock;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    pthread_create(&thread, NULL, touch_thread, NULL);
    pthread_detach(thread);
    pthread_create(&power, NULL, power_thread, NULL);
    pthread_detach(power);
    pthread_create(&clock, NULL, clock_thread, NULL);
    pthread_detach(clock);
}

static void handle_write(uint64_t dest, const unsigned char *data, uint32_t length) {
    uint32_t iface, api;
    const unsigned char *body;
    uint32_t body_len;
    fprintf(stderr, "dsi-synth: write dest 0x%llx len %u\n", (unsigned long long)dest, length);
    if (dest == PID_PERS && length >= 12) {
        iface = get32(data);
        api = get32(data + 8);
        body = data + 12;
        body_len = length - 12;
        if (iface == 1400 && (api == 1001 || api == 1003 || api == 1005 || api == 1007 || api == 1009 ||
                              api == 1019 || api == 1020 || api == 1021 || api == 1022 || api == 1023))
            persistence_read(api, body, body_len);
        return;
    }
    if (dest == PID_MCU && length >= 4) {
        iface = get32(data);
        api = length >= 12 ? get32(data + 8) : 0;
        fprintf(stderr, "dsi-synth: mcu write iface %u api %u len %u\n", iface, api, length);
        if (iface == 1100) push_power();
        return;
    }
    if (dest == PID_BAP && length >= 4) {
        iface = get32(data);
        if (iface == 813) push_time();
        if (iface == 829) push_vehicle();
        if (iface == 827 && length >= 12) {
            api = get32(data + 8);
            fprintf(stderr, "dsi-synth: car vehicle states api %u len %u, no cluster reply defined\n",
                    api, length);
        }
        return;
    }
    if (dest == PID_KEY && length >= 12) {
        iface = get32(data);
        api = get32(data + 8);
        if (iface == 300) keypanel_request(api, data + 12, length - 12);
        return;
    }
    if (dest == PID_DISP && length >= 12) {
        iface = get32(data);
        api = get32(data + 8);
        if (iface == 100) display_request(api, data + 12, length - 12);
    }
}

static int fake_open(const char *path) {
    int fds[2];
    if (!is_csr(path) && !is_css(path)) return -2;
    if (pipe(fds) != 0) return -1;
    pthread_mutex_lock(&lock);
    if (is_csr(path)) {
        remember(read_fds, &nread, fds[0]);
        real_close(fds[1]);
        pthread_mutex_unlock(&lock);
        fprintf(stderr, "dsi-synth: opened /dev/csr\n");
        return fds[0];
    }
    remember(write_fds, &nwrite, fds[1]);
    real_close(fds[0]);
    pthread_mutex_unlock(&lock);
    fprintf(stderr, "dsi-synth: opened /dev/css\n");
    return fds[1];
}

int open(const char *path, int flags, ...) {
    int fd;
    mode_t mode = 0;
    fd = fake_open(path);
    if (fd != -2) return fd;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = va_arg(ap, mode_t);
        va_end(ap);
    }
    return real_openat(AT_FDCWD, path, flags, mode);
}

int open64(const char *path, int flags, ...) {
    return open(path, flags);
}

int openat(int dirfd, const char *path, int flags, ...) {
    int fd;
    mode_t mode = 0;
    if (path && path[0] == '/') {
        fd = fake_open(path);
        if (fd != -2) return fd;
    }
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = va_arg(ap, mode_t);
        va_end(ap);
    }
    return real_openat(dirfd, path, flags, mode);
}

int openat64(int dirfd, const char *path, int flags, ...) {
    va_list ap;
    mode_t mode = 0;
    if (flags & O_CREAT) {
        va_start(ap, flags);
        mode = va_arg(ap, mode_t);
        va_end(ap);
        return openat(dirfd, path, flags, mode);
    }
    return openat(dirfd, path, flags);
}

int ioctl(int fd, unsigned long req, ...) {
    void *arg = NULL;
    struct msgpkt *pkt;
    va_list ap;
    va_start(ap, req);
    arg = va_arg(ap, void *);
    va_end(ap);
    pthread_mutex_lock(&lock);
    if (known_fd(read_fds, nread, fd) && req == 0) {
        welcome_locked();
        while (qcount == 0) pthread_cond_wait(&have_pkt, &lock);
        pkt = (struct msgpkt *)arg;
        if (!pkt || !pkt->data) {
            pthread_mutex_unlock(&lock);
            errno = EINVAL;
            return -1;
        }
        {
            struct packet *src = &queue[qhead];
            uint32_t n = src->length;
            if (n > PAYLOAD_MAX) n = PAYLOAD_MAX;
            pkt->source = src->source;
            pkt->length = n;
            memcpy(pkt->data, src->data, n);
            if (src->source == PID_KEY && n >= 12 && get32(src->data + 8) == 28)
                fprintf(stderr, "dsi-synth: delivered touch packet\n");
            if (src->source == PID_MCU && n >= 4)
                fprintf(stderr, "dsi-synth: delivered mcu first %u api %u len %u\n",
                        get32(src->data), n >= 12 ? get32(src->data + 8) : 0, n);
            if (src->source == PID_DIAG && n >= 5)
                fprintf(stderr, "dsi-synth: delivered diagnosis key %u len %u\n",
                        ((unsigned)src->data[3] << 8) | src->data[4], n);
            qhead = (qhead + 1) % MAX_PKT;
            qcount--;
        }
        pthread_mutex_unlock(&lock);
        return 0;
    }
    if (known_fd(write_fds, nwrite, fd) && req == 0) {
        pkt = (struct msgpkt *)arg;
        pthread_mutex_unlock(&lock);
        if (!pkt || !pkt->data) {
            errno = EINVAL;
            return -1;
        }
        handle_write(pkt->dest, (const unsigned char *)pkt->data, pkt->length);
        return 0;
    }
    pthread_mutex_unlock(&lock);
    return real_ioctl(fd, req, arg);
}

int close(int fd) {
    pthread_mutex_lock(&lock);
    forget(read_fds, &nread, fd);
    forget(write_fds, &nwrite, fd);
    pthread_mutex_unlock(&lock);
    return real_close(fd);
}
