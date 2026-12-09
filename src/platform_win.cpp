// Windows-Implementierung der Plattform-Schnittstelle + Prozesssuche.
#include "win32.h"
#include "platform.h"
#include "uobject.h"
#include "platform_win.h"

static HANDLE g_proc;
static HANDLE g_heap;

static HANDLE heap() {
    if (!g_heap) g_heap = GetProcessHeap();
    return g_heap;
}

namespace plat {

void* mem_alloc(u64 n) { return HeapAlloc(heap(), 0, (usize)(n ? n : 1)); }
void* mem_realloc(void* p, u64 n) {
    if (!p) return mem_alloc(n);
    return HeapReAlloc(heap(), 0, p, (usize)(n ? n : 1));
}
void mem_free(void* p) {
    if (p) HeapFree(heap(), 0, p);
}

u64  now_ms() { return GetTickCount64(); }
void sleep_ms(u32 ms) { Sleep(ms); }

struct ThreadCtx { ThreadFn fn; void* arg; };

static DWORD thread_tramp(void* p) {
    ThreadCtx c;
    mem_copy(&c, p, sizeof(c));
    mem_free(p);
    c.fn(c.arg);
    return 0;
}

bool thread_start(ThreadFn fn, void* arg) {
    ThreadCtx* c = (ThreadCtx*)mem_alloc(sizeof(ThreadCtx));
    if (!c) return false;
    c->fn = fn;
    c->arg = arg;
    HANDLE h = CreateThread(nullptr, 0, thread_tramp, c, 0, nullptr);
    if (!h) { mem_free(c); return false; }
    CloseHandle(h);
    return true;
}

bool proc_read(u64 addr, void* buf, u64 size) {
    if (!size) return true;
    if (!g_proc) return false;
    usize done = 0;
    return ReadProcessMemory(g_proc, (const void*)addr, buf, (usize)size, &done) && done == size;
}

bool proc_write(u64 addr, const void* buf, u64 size) {
    if (!size) return true;
    if (!g_proc) return false;
    usize done = 0;
    return WriteProcessMemory(g_proc, (void*)addr, buf, (usize)size, &done) && done == size;
}

u32 last_error() { return (u32)GetLastError(); }

bool proc_regions(RegionCb cb, void* ctx) {
    if (!g_proc) return false;
    u64 addr = 0x10000;
    const u64 maxAddr = 0x00007FFFFFFEFFFFull;
    MEMORY_BASIC_INFORMATION_W mbi;
    bool any = false;
    while (addr < maxAddr) {
        if (VirtualQueryEx(g_proc, (const void*)addr, &mbi, sizeof(mbi)) != sizeof(mbi)) break;
        any = true;
        const u64 base = mbi.BaseAddress, size = mbi.RegionSize;
        // nur normaler Heap-Speicher: privat, belegt, exakt PAGE_READWRITE (ohne Guard/NoCache/WriteCombine)
        if (mbi.State == W_MEM_COMMIT && mbi.Type == W_MEM_PRIVATE && mbi.Protect == W_PAGE_READWRITE) {
            if (!cb(ctx, base, size)) return true;
        }
        const u64 next = base + size;
        if (next <= addr) break;
        addr = next;
    }
    return any;
}

struct TempFile { HANDLE h; };

static void append(wchar_t* dst, u32 cap, const wchar_t* src) {
    u32 n = 0;
    while (dst[n]) n++;
    while (*src && n + 1 < cap) dst[n++] = *src++;
    dst[n] = 0;
}

TempFile* tmp_create(u64 need, int* err) {
    wchar_t path[600];
    path[0] = 0;
    const DWORD n = GetTempPathW(520, path);
    if (!n || n >= 520) { *err = 2; return nullptr; }
    u64 avail = 0;
    if (GetDiskFreeSpaceExW(path, &avail, nullptr, nullptr) && avail < need + (512ull << 20)) { *err = 1; return nullptr; }
    wchar_t name[40] = L"DI2Trainer_";
    u64 t = GetTickCount64();
    u32 k = 0;
    while (name[k]) k++;
    for (int i = 15; i >= 0; i--) name[k++] = L"0123456789ABCDEF"[(t >> (i * 4)) & 15];
    name[k] = 0;
    append(path, 600, name);
    append(path, 600, L".tmp");
    HANDLE h = CreateFileW(path, W_GENERIC_READ | W_GENERIC_WRITE, 0, nullptr, W_CREATE_ALWAYS,
                           W_FILE_ATTRIBUTE_TEMPORARY | W_FILE_FLAG_DELETE_ON_CLOSE | W_FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (handle_invalid(h)) { *err = 2; return nullptr; }
    TempFile* f = (TempFile*)mem_alloc(sizeof(TempFile));
    if (!f) { CloseHandle(h); *err = 2; return nullptr; }
    f->h = h;
    return f;
}

bool tmp_write(TempFile* f, const void* buf, u64 size) {
    const u8* p = (const u8*)buf;
    while (size) {
        const DWORD chunk = size > (1u << 30) ? (1u << 30) : (DWORD)size;
        DWORD done = 0;
        if (!WriteFile(f->h, p, chunk, &done, nullptr) || done != chunk) return false;
        p += chunk;
        size -= chunk;
    }
    return true;
}

bool tmp_rewind(TempFile* f) { return SetFilePointerEx(f->h, 0, nullptr, W_FILE_BEGIN) != 0; }

bool tmp_read(TempFile* f, void* buf, u64 size) {
    u8* p = (u8*)buf;
    while (size) {
        const DWORD chunk = size > (1u << 30) ? (1u << 30) : (DWORD)size;
        DWORD done = 0;
        if (!ReadFile(f->h, p, chunk, &done, nullptr) || done != chunk) return false;
        p += chunk;
        size -= chunk;
    }
    return true;
}

void tmp_close(TempFile* f) {
    if (!f) return;
    CloseHandle(f->h);   // Datei wird dank DELETE_ON_CLOSE automatisch geloescht
    mem_free(f);
}

}  // namespace plat

// ---------------------------------------------------------------- Prozess finden / oeffnen

static wchar_t lower(wchar_t c) { return (c >= L'A' && c <= L'Z') ? (wchar_t)(c + 32) : c; }

static bool name_equal(const wchar_t* a, const wchar_t* b) {
    while (*a && *b) {
        if (lower(*a) != lower(*b)) return false;
        a++;
        b++;
    }
    return *a == *b;
}

u32 win_find_process(const wchar_t* exeName) {
    HANDLE s = CreateToolhelp32Snapshot(W_TH32CS_SNAPPROCESS, 0);
    if (handle_invalid(s)) return 0;
    PROCESSENTRY32W_ pe;
    mem_zero(&pe, sizeof(pe));
    pe.dwSize = sizeof(pe);
    u32 pid = 0;
    if (Process32FirstW(s, &pe)) {
        do {
            if (name_equal(pe.szExeFile, exeName)) { pid = pe.th32ProcessID; break; }
        } while (Process32NextW(s, &pe));
    }
    CloseHandle(s);
    return pid;
}

bool win_open_process(u32 pid, u32* lastError) {
    win_close_process();
    g_proc = OpenProcess(W_PROCESS_VM_READ | W_PROCESS_VM_WRITE | W_PROCESS_VM_OPERATION |
                         W_PROCESS_QUERY_INFORMATION | W_SYNCHRONIZE, 0, pid);
    if (!g_proc) {
        if (lastError) *lastError = GetLastError();
        return false;
    }
    return true;
}

void win_close_process() {
    if (g_proc) CloseHandle(g_proc);
    g_proc = nullptr;
}

bool win_process_alive() { return g_proc && WaitForSingleObject(g_proc, 0) != W_WAIT_OBJECT_0; }

bool win_main_module(u32 pid, const wchar_t* exeName, u64* base, u64* size) {
    HANDLE s = CreateToolhelp32Snapshot(W_TH32CS_SNAPMODULE | W_TH32CS_SNAPMODULE32, pid);
    if (handle_invalid(s)) return false;
    MODULEENTRY32W_ me;
    mem_zero(&me, sizeof(me));
    me.dwSize = sizeof(me);
    bool ok = false;
    if (Module32FirstW(s, &me)) {
        do {
            if (name_equal(me.szModule, exeName)) { ok = true; break; }
        } while (Module32NextW(s, &me));
    }
    CloseHandle(s);
    if (!ok || !me.modBaseAddr || !me.modBaseSize) return false;
    *base = me.modBaseAddr;
    *size = me.modBaseSize;
    return true;
}

static bool pe_read_proc(void* ctx, u64 off, void* buf, u64 n) {
    const u64 base = *(const u64*)ctx;
    return plat::proc_read(base + off, buf, n);
}

bool win_module_info(u64 base, u64 size, ModuleInfo* mi) {
    u64 b = base;
    return pe_parse(pe_read_proc, &b, base, size, mi);
}
