/* Local SIGSEGV chain for the HMI bench.
 * libDSIService.so replaces the JVM SIGSEGV handler and does not
 * save the previous action. This preload keeps the JVM handler and
 * calls it when libDSIService installs its crash handler.
 *
 * Built for the guest glibc. rt_sigaction is used directly so the
 * interposer does not recurse, and the kernel sigaction layout is
 * converted explicitly.
 */
#define _GNU_SOURCE
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

struct kernel_sigaction {
    unsigned long handler;
    unsigned long flags;
    unsigned long restorer;
    unsigned long mask;
};

#ifndef SA_RESTORER
#define SA_RESTORER 0x04000000
#endif

static struct sigaction saved_jvm;
static struct sigaction saved_dsi;
static int have_jvm;
static int have_dsi;
static int installing_chain;

static long sys_call4(long n, long a, long b, long c, long d) {
    register long x8 __asm__("x8") = n;
    register long x0 __asm__("x0") = a;
    register long x1 __asm__("x1") = b;
    register long x2 __asm__("x2") = c;
    register long x3 __asm__("x3") = d;
    __asm__ volatile("svc #0"
                     : "+r"(x0)
                     : "r"(x1), "r"(x2), "r"(x3), "r"(x8)
                     : "memory");
    return x0;
}

static void to_kernel(const struct sigaction *in, struct kernel_sigaction *out) {
    memset(out, 0, sizeof *out);
    if (!in) return;
    out->handler = (unsigned long)in->sa_handler;
    out->flags = (unsigned long)(unsigned int)in->sa_flags;
    out->restorer = (unsigned long)in->sa_restorer;
    memcpy(&out->mask, &in->sa_mask, sizeof out->mask);
}

static void from_kernel(const struct kernel_sigaction *in, struct sigaction *out) {
    memset(out, 0, sizeof *out);
    out->sa_handler = (void (*)(int))in->handler;
    out->sa_flags = (int)in->flags;
    out->sa_restorer = (void (*)(void))in->restorer;
    memcpy(&out->sa_mask, &in->mask, sizeof in->mask);
}

static int raw_sigaction(int sig, const struct sigaction *act, struct sigaction *oldact) {
    struct kernel_sigaction kact, kold;
    struct kernel_sigaction *pk = NULL;
    struct kernel_sigaction *po = NULL;
    if (act) {
        to_kernel(act, &kact);
        pk = &kact;
    }
    if (oldact) po = &kold;
    long rc = sys_call4(SYS_rt_sigaction, sig, (long)pk, (long)po, 8);
    if (rc < 0) return -1;
    if (oldact) from_kernel(&kold, oldact);
    return 0;
}

static void note(const char *msg) {
    size_t n = 0;
    while (msg[n]) n++;
    (void)!write(2, msg, n);
}

static int maps_contains(unsigned long addr, const char *needle) {
    long fd = sys_call4(SYS_openat, AT_FDCWD, (long)"/proc/self/maps", 0, 0);
    if (fd < 0) return 0;
    char buf[512];
    char line[256];
    int line_len = 0;
    int found = 0;
    for (;;) {
        long n = syscall(SYS_read, fd, buf, sizeof buf);
        if (n <= 0) break;
        for (long i = 0; i < n; i++) {
            char c = buf[i];
            if (c != '\n' && line_len < (int)sizeof line - 1) {
                line[line_len++] = c;
                continue;
            }
            line[line_len] = 0;
            unsigned long start = 0, end = 0;
            int pos = 0;
            while (line[pos] && line[pos] != '-') {
                char h = line[pos++];
                start = (start << 4) + (h <= '9' ? h - '0' : (h | 32) - 'a' + 10);
            }
            if (line[pos] == '-') pos++;
            while (line[pos] && line[pos] != ' ') {
                char h = line[pos++];
                end = (end << 4) + (h <= '9' ? h - '0' : (h | 32) - 'a' + 10);
            }
            if (addr >= start && addr < end && strstr(line, needle)) found = 1;
            line_len = 0;
            if (found) break;
        }
        if (found) break;
    }
    syscall(SYS_close, fd);
    return found;
}

static void *handler_of(const struct sigaction *sa) {
    if (sa->sa_flags & SA_SIGINFO) return (void *)sa->sa_sigaction;
    return (void *)sa->sa_handler;
}

static void remember_current_jvm(void) {
    struct sigaction cur;
    if (raw_sigaction(SIGSEGV, NULL, &cur) != 0) return;
    void *fn = handler_of(&cur);
    if (fn && maps_contains((unsigned long)fn, "libjvm.so")) {
        saved_jvm = cur;
        have_jvm = 1;
    }
}

static void chain_handler(int sig, siginfo_t *info, void *uctx) {
    /* The JVM installs a 3-argument SA_SIGINFO wrapper around
     * JVM_handle_linux_signal. A handled Java fault returns here
     * after the wrapper rewrites the saved PC. */
    if (have_jvm && (saved_jvm.sa_flags & SA_SIGINFO) && saved_jvm.sa_sigaction) {
        saved_jvm.sa_sigaction(sig, info, uctx);
        return;
    }
    if (have_jvm && saved_jvm.sa_handler &&
        saved_jvm.sa_handler != SIG_DFL && saved_jvm.sa_handler != SIG_IGN) {
        saved_jvm.sa_handler(sig);
        return;
    }
    if (have_dsi && (saved_dsi.sa_flags & SA_SIGINFO) && saved_dsi.sa_sigaction) {
        saved_dsi.sa_sigaction(sig, info, uctx);
        return;
    }
    signal(sig, SIG_DFL);
    raise(sig);
}

static int install_chain(struct sigaction *oldact) {
    struct sigaction chain;
    memset(&chain, 0, sizeof chain);
    chain.sa_sigaction = chain_handler;
    chain.sa_flags = SA_SIGINFO | SA_RESTART;
    if (have_jvm) {
        chain.sa_mask = saved_jvm.sa_mask;
        if (saved_jvm.sa_flags & SA_RESTORER) {
            chain.sa_flags |= SA_RESTORER;
            chain.sa_restorer = saved_jvm.sa_restorer;
        }
    } else {
        sigemptyset(&chain.sa_mask);
    }
    installing_chain = 1;
    int rc = raw_sigaction(SIGSEGV, &chain, NULL);
    installing_chain = 0;
    if (oldact) {
        if (have_jvm) *oldact = saved_jvm;
        else memset(oldact, 0, sizeof *oldact);
    }
    return rc;
}

int sigaction(int sig, const struct sigaction *act, struct sigaction *oldact) {
    if (sig != SIGSEGV || !act || installing_chain) {
        return raw_sigaction(sig, act, oldact);
    }

    void *fn = handler_of(act);
    if (fn && maps_contains((unsigned long)fn, "libjvm.so")) {
        saved_jvm = *act;
        have_jvm = 1;
        note("sigsegv-chain: saved JVM SIGSEGV handler\n");
        if (have_dsi) return install_chain(oldact);
        return raw_sigaction(sig, act, oldact);
    }
    if (fn && maps_contains((unsigned long)fn, "libDSIService.so")) {
        if (!have_jvm) remember_current_jvm();
        saved_dsi = *act;
        have_dsi = 1;
        note("sigsegv-chain: DSI replaced SIGSEGV, chaining to JVM handler\n");
        if (have_jvm) return install_chain(oldact);
        return raw_sigaction(sig, act, oldact);
    }
    return raw_sigaction(sig, act, oldact);
}
