// Linux-Implementierung der Plattform-Schnittstelle - nur fuer die automatischen Tests.
#include "../src/platform.h"
#include "../src/uobject.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>

static pid_t g_pid = 0;
static int   g_memfd = -1;
static bool  g_use_vm = true;

void linux_attach(pid_t pid) {
    g_pid = pid;
    if (g_memfd >= 0) close(g_memfd);
    char p[64];
    snprintf(p, sizeof p, "/proc/%d/mem", (int)pid);
    g_memfd = open(p, O_RDWR);
}

bool linux_module_info(pid_t pid, ModuleInfo* mi) {
    char p[64], exe[512];
    snprintf(p, sizeof p, "/proc/%d/exe", (int)pid);
    ssize_t n = readlink(p, exe, sizeof exe - 1);
    if (n <= 0) return false;
    exe[n] = 0;
    snprintf(p, sizeof p, "/proc/%d/maps", (int)pid);
    FILE* f = fopen(p, "r");
    if (!f) return false;
    unsigned long long lo = ~0ull, hi = 0, bssEnd = 0;
    char line[1024];
    while (fgets(line, sizeof line, f)) {
        unsigned long long a, b;
        int consumed = 0;
        if (sscanf(line, "%llx-%llx %*s %*s %*s %*s%n", &a, &b, &consumed) < 2) continue;
        const char* rest = line + consumed;
        while (*rest == ' ' || *rest == '\t') rest++;
        size_t L = strlen(rest);
        while (L && (rest[L - 1] == '\n' || rest[L - 1] == ' ')) L--;
        if (L == strlen(exe) && strncmp(rest, exe, L) == 0) {
            if (a < lo) lo = a;
            if (b > hi) hi = b;
        } else if (hi && a == hi && L == 0 && !bssEnd) {
            bssEnd = b;   // anonyme .bss direkt hinter dem Programm (unter Windows Teil des Images)
        }
    }
    fclose(f);
    if (hi <= lo) return false;
    memset(mi, 0, sizeof(*mi));
    mi->base = lo;
    mi->size = hi - lo;
    mi->rdataBegin = lo;
    mi->rdataEnd = hi;
    mi->dataBegin = lo;
    mi->dataEnd = bssEnd ? bssEnd : hi;
    mi->hasData = true;
    mi->timestamp = 0x12345678;
    mi->sizeOfImage = (u32)(hi - lo);
    return true;
}

namespace plat {

void* mem_alloc(u64 n) { return malloc(n ? n : 1); }
void* mem_realloc(void* p, u64 n) { return realloc(p, n ? n : 1); }
void  mem_free(void* p) { free(p); }

u64 now_ms() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (u64)ts.tv_sec * 1000ull + (u64)ts.tv_nsec / 1000000ull;
}
void sleep_ms(u32 ms) { usleep(ms * 1000u); }

struct TCtx { ThreadFn fn; void* arg; };
static void* tramp(void* p) {
    TCtx c = *(TCtx*)p;
    free(p);
    c.fn(c.arg);
    return nullptr;
}
bool thread_start(ThreadFn fn, void* arg) {
    TCtx* c = (TCtx*)malloc(sizeof(TCtx));
    c->fn = fn;
    c->arg = arg;
    pthread_t t;
    if (pthread_create(&t, nullptr, tramp, c) != 0) { free(c); return false; }
    pthread_detach(t);
    return true;
}

bool proc_read(u64 addr, void* buf, u64 size) {
    if (size == 0) return true;
    if (g_use_vm) {
        iovec l = { buf, (size_t)size }, r = { (void*)addr, (size_t)size };
        ssize_t n = process_vm_readv(g_pid, &l, 1, &r, 1, 0);
        if (n == (ssize_t)size) return true;
        if (n < 0 && (errno == ENOSYS || errno == EPERM)) g_use_vm = false;
        else return false;
    }
    return pread(g_memfd, buf, size, (off_t)addr) == (ssize_t)size;
}

bool proc_write(u64 addr, const void* buf, u64 size) {
    if (size == 0) return true;
    if (g_use_vm) {
        iovec l = { (void*)buf, (size_t)size }, r = { (void*)addr, (size_t)size };
        ssize_t n = process_vm_writev(g_pid, &l, 1, &r, 1, 0);
        if (n == (ssize_t)size) return true;
        if (n < 0 && (errno == ENOSYS || errno == EPERM)) g_use_vm = false;
        else return false;
    }
    return pwrite(g_memfd, buf, size, (off_t)addr) == (ssize_t)size;
}

u32 last_error() { return (u32)errno; }

bool proc_regions(RegionCb cb, void* ctx) {
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/maps", (int)g_pid);
    FILE* f = fopen(path, "r");
    if (!f) return false;
    char line[1024];
    while (fgets(line, sizeof line, f)) {
        unsigned long long a, b;
        char perms[8] = {0};
        int consumed = 0;
        if (sscanf(line, "%llx-%llx %7s %*s %*s %*s%n", &a, &b, perms, &consumed) < 3) continue;
        const char* rest = line + consumed;
        while (*rest == ' ' || *rest == '\t') rest++;
        size_t L = strlen(rest);
        while (L && (rest[L - 1] == '\n' || rest[L - 1] == ' ')) L--;
        const bool anon = (L == 0) || (L == 6 && strncmp(rest, "[heap]", 6) == 0);
        if (strcmp(perms, "rw-p") == 0 && anon) {
            if (!cb(ctx, a, b - a)) break;
        }
    }
    fclose(f);
    return true;
}

struct TempFile { int fd; };

TempFile* tmp_create(u64, int* err) {
    char path[] = "/tmp/di2snap_XXXXXX";
    int fd = mkstemp(path);
    if (fd < 0) { *err = 2; return nullptr; }
    unlink(path);
    TempFile* t = (TempFile*)malloc(sizeof(TempFile));
    t->fd = fd;
    return t;
}
bool tmp_write(TempFile* t, const void* buf, u64 size) {
    const char* p = (const char*)buf;
    while (size) {
        ssize_t n = write(t->fd, p, size);
        if (n <= 0) return false;
        p += n;
        size -= (u64)n;
    }
    return true;
}
bool tmp_rewind(TempFile* t) { return lseek(t->fd, 0, SEEK_SET) == 0; }
bool tmp_read(TempFile* t, void* buf, u64 size) {
    char* p = (char*)buf;
    while (size) {
        ssize_t n = read(t->fd, p, size);
        if (n <= 0) return false;
        p += n;
        size -= (u64)n;
    }
    return true;
}
void tmp_close(TempFile* t) {
    close(t->fd);
    free(t);
}

}  // namespace plat
