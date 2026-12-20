/* Minimal libgsl.so for the HMI bench.
 * libadreno_utils.so imports these seven symbols from libgsl.so.
 * This library does not open /dev/ion or a kgsl node.
 */
#include <stdarg.h>
#include <stdio.h>

int gsl_library_open(unsigned int flags) {
    (void)flags;
    return 0;
}

int gsl_library_close(void) {
    return 0;
}

/* Firmware caller treats a zero return as failure to obtain a device handle. */
unsigned int gsl_device_open(unsigned int device_id, unsigned int flags) {
    (void)device_id;
    (void)flags;
    return 0;
}

int gsl_device_close(unsigned int handle) {
    (void)handle;
    return 0;
}

int gsl_device_getinfo(unsigned int handle, void *info) {
    (void)handle;
    (void)info;
    return -1;
}

int os_snprintf(char *buf, unsigned int size, const char *fmt, ...) {
    va_list ap;
    int n;
    if (!buf || !size) return -1;
    va_start(ap, fmt);
    n = vsnprintf(buf, size, fmt ? fmt : "", ap);
    va_end(ap);
    return n;
}

void os_alog(int level, const char *tag, ...) {
    (void)level;
    (void)tag;
}
