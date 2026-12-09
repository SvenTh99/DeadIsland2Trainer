// End-to-End-Test der echten Windows-Oberflaeche (main_win.cpp + platform_win.cpp) unter Linux.
// Die benoetigten Win32-Funktionen werden hier nachgebildet (Prozessspeicher, Toolhelp, Konsole,
// Dateien, Hotkeys). Ein Szenario-Thread "drueckt" F-Tasten und steuert das simulierte Spiel.
// Bauen: siehe tests/run_tests.sh (Flags: -DTRAINER_WIN_EMU -fshort-wchar)
#include "../src/win32.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <atomic>
#include <string>

// ================================================================ Emulationszustand

static std::atomic<int> g_pid{0};           // PID des simulierten Spiels (0 = laeuft nicht)
static std::atomic<int> g_key{0};           // aktuell "gedrueckte" Taste
static u64 g_modBase = 0, g_modSize = 0;
static pthread_mutex_t g_outMx = PTHREAD_MUTEX_INITIALIZER;
static std::string g_out;
static const char* GAME = "DeadIsland-Win64-Shipping.exe";

static HANDLE H(intptr_t v) { return (HANDLE)v; }
static const intptr_t H_PROC = 0x7000, H_SNAP_PROC = 0x8001, H_SNAP_MOD = 0x8002, H_FILE0 = 0x10000;
static int g_procIter = 0;

static void wstr_set(wchar_t* dst, const char* src) {
    while (*src) *dst++ = (wchar_t)(unsigned char)*src++;
    *dst = 0;
}
static std::string to_utf8(const wchar_t* s, size_t n) {
    std::string r;
    for (size_t i = 0; i < n; i++) {
        unsigned c = (unsigned short)s[i];
        if (c < 0x80) r += (char)c;
        else if (c < 0x800) { r += (char)(0xC0 | (c >> 6)); r += (char)(0x80 | (c & 63)); }
        else { r += (char)(0xE0 | (c >> 12)); r += (char)(0x80 | ((c >> 6) & 63)); r += (char)(0x80 | (c & 63)); }
    }
    return r;
}
static std::string wpath(const wchar_t* s) { size_t n = 0; while (s[n]) n++; return to_utf8(s, n); }

static bool module_range(int pid, u64* lo, u64* hi) {
    char p[64], exe[512];
    snprintf(p, sizeof p, "/proc/%d/exe", pid);
    ssize_t n = readlink(p, exe, sizeof exe - 1);
    if (n <= 0) return false;
    exe[n] = 0;
    snprintf(p, sizeof p, "/proc/%d/maps", pid);
    FILE* f = fopen(p, "r");
    if (!f) return false;
    *lo = ~0ull; *hi = 0;
    char line[1024];
    while (fgets(line, sizeof line, f)) {
        unsigned long long a, b;
        int c = 0;
        if (sscanf(line, "%llx-%llx %*s %*s %*s %*s%n", &a, &b, &c) < 2) continue;
        const char* rest = line + c;
        while (*rest == ' ') rest++;
        if (!strncmp(rest, exe, strlen(exe))) { if (a < *lo) *lo = a; if (b > *hi) *hi = b; }
    }
    fclose(f);
    return *hi > *lo;
}

// Synthetischer PE-Header am Modulanfang (der Dummy ist ein ELF-Programm).
static void pe_header(u8* h) {
    memset(h, 0, 0x400);
    h[0] = 'M'; h[1] = 'Z';
    *(u32*)(h + 0x3C) = 0x80;
    memcpy(h + 0x80, "PE\0\0", 4);
    *(u16*)(h + 0x84) = 0x8664;
    *(u16*)(h + 0x86) = 1;              // 1 Sektion
    *(u32*)(h + 0x88) = 0x5EED1234;     // TimeDateStamp
    *(u16*)(h + 0x94) = 0xF0;           // SizeOfOptionalHeader
    *(u16*)(h + 0x98) = 0x20B;          // PE32+
    *(u32*)(h + 0x98 + 56) = (u32)g_modSize;
    u8* sh = h + 0x98 + 0xF0;
    memcpy(sh, ".rdata\0\0", 8);
    *(u32*)(sh + 8) = (u32)g_modSize - 0x40;
    *(u32*)(sh + 12) = 0x40;
}

// ================================================================ kernel32 / user32 / winmm

extern "C" {

HANDLE OpenProcess(DWORD, BOOL, DWORD pid) { return (int)pid == g_pid.load() && pid ? H(H_PROC) : nullptr; }

BOOL CloseHandle(HANDLE h) {
    intptr_t v = (intptr_t)h;
    if (v >= H_FILE0) close((int)(v - H_FILE0));
    return 1;
}

BOOL ReadProcessMemory(HANDLE, const void* addr, void* buf, usize size, usize* done) {
    int pid = g_pid.load();
    iovec l = { buf, size }, r = { (void*)addr, size };
    ssize_t n = pid ? process_vm_readv(pid, &l, 1, &r, 1, 0) : -1;
    if (done) *done = n > 0 ? (usize)n : 0;
    if (n != (ssize_t)size) return 0;
    const u64 a = (u64)addr;
    if (g_modBase && a < g_modBase + 0x400 && a + size > g_modBase) {   // PE-Header einblenden
        u8 hdr[0x400];
        pe_header(hdr);
        for (u64 i = 0; i < size; i++) {
            u64 x = a + i;
            if (x >= g_modBase && x < g_modBase + 0x400) ((u8*)buf)[i] = hdr[x - g_modBase];
        }
    }
    return 1;
}

BOOL WriteProcessMemory(HANDLE, void* addr, const void* buf, usize size, usize* done) {
    int pid = g_pid.load();
    iovec l = { (void*)buf, size }, r = { addr, size };
    ssize_t n = pid ? process_vm_writev(pid, &l, 1, &r, 1, 0) : -1;
    if (done) *done = n > 0 ? (usize)n : 0;
    return n == (ssize_t)size;
}

usize VirtualQueryEx(HANDLE, const void* addrp, MEMORY_BASIC_INFORMATION_W* m, usize) {
    const u64 addr = (u64)addrp;
    char p[64];
    snprintf(p, sizeof p, "/proc/%d/maps", g_pid.load());
    FILE* f = fopen(p, "r");
    if (!f) return 0;
    char line[1024];
    usize ret = 0;
    while (fgets(line, sizeof line, f)) {
        unsigned long long a, b;
        char perms[8] = {0};
        int c = 0;
        if (sscanf(line, "%llx-%llx %7s %*s %*s %*s%n", &a, &b, perms, &c) < 3) continue;
        if (b <= addr) continue;
        memset(m, 0, sizeof(*m));
        if (a > addr) {            // Luecke -> freier Bereich
            m->BaseAddress = addr; m->RegionSize = a - addr; m->State = 0x10000; m->Protect = 0x01;
        } else {
            const char* rest = line + c;
            while (*rest == ' ') rest++;
            size_t L = strlen(rest);
            while (L && (rest[L - 1] == '\n' || rest[L - 1] == ' ')) L--;
            const bool anon = L == 0 || (L == 6 && !strncmp(rest, "[heap]", 6)) || (L == 7 && !strncmp(rest, "[stack]", 7));
            m->BaseAddress = a; m->AllocationBase = a; m->RegionSize = b - a; m->State = 0x1000;
            m->Type = anon ? 0x20000 : (rest[0] == '/' ? 0x1000000 : 0x40000);
            if (!strcmp(perms, "rw-p")) m->Protect = 0x04;
            else if (!strcmp(perms, "r--p")) m->Protect = 0x02;
            else if (!strcmp(perms, "r-xp")) m->Protect = 0x20;
            else if (!strcmp(perms, "rwxp")) m->Protect = 0x40;
            else m->Protect = 0x01;
        }
        ret = sizeof(*m);
        break;
    }
    fclose(f);
    return ret;
}

HANDLE CreateToolhelp32Snapshot(DWORD flags, DWORD) {
    if (flags & W_TH32CS_SNAPPROCESS) { g_procIter = 0; return H(H_SNAP_PROC); }
    return H(H_SNAP_MOD);
}

static BOOL proc_entry(PROCESSENTRY32W_* pe) {
    // Eintrag 0: ein anderes Programm, Eintrag 1: das "Spiel" (falls es laeuft)
    if (g_procIter == 0) { pe->th32ProcessID = 4; wstr_set(pe->szExeFile, "explorer.exe"); g_procIter++; return 1; }
    if (g_procIter == 1 && g_pid.load()) { pe->th32ProcessID = (DWORD)g_pid.load(); wstr_set(pe->szExeFile, GAME); g_procIter++; return 1; }
    return 0;
}
BOOL Process32FirstW(HANDLE, PROCESSENTRY32W_* pe) { g_procIter = 0; return pe->dwSize == sizeof(*pe) ? proc_entry(pe) : 0; }
BOOL Process32NextW(HANDLE, PROCESSENTRY32W_* pe) { return proc_entry(pe); }

BOOL Module32FirstW(HANDLE, MODULEENTRY32W_* me) {
    if (me->dwSize != sizeof(*me)) return 0;
    u64 lo, hi;
    if (!g_pid.load() || !module_range(g_pid.load(), &lo, &hi)) return 0;
    g_modBase = lo;
    g_modSize = hi - lo;
    me->modBaseAddr = lo;
    me->modBaseSize = (DWORD)(hi - lo);
    wstr_set(me->szModule, GAME);
    return 1;
}
BOOL Module32NextW(HANDLE, MODULEENTRY32W_*) { return 0; }

DWORD GetLastError(void) { return 0; }
void Sleep(DWORD ms) { usleep(ms * 1000u); }
u64 GetTickCount64(void) {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (u64)ts.tv_sec * 1000ull + (u64)ts.tv_nsec / 1000000ull;
}

struct TArg { THREAD_START_FN fn; void* p; };
static void* t_tramp(void* a) { TArg t = *(TArg*)a; delete (TArg*)a; t.fn(t.p); return nullptr; }
HANDLE CreateThread(void*, usize, THREAD_START_FN fn, void* param, DWORD, DWORD*) {
    pthread_t th;
    TArg* a = new TArg{fn, param};
    if (pthread_create(&th, nullptr, t_tramp, a)) return nullptr;
    pthread_detach(th);
    return H(0x9000);
}

[[noreturn]] void ExitProcess(u32 code) { exit((int)code); }
HANDLE GetStdHandle(DWORD which) { return H(which == W_STD_OUTPUT_HANDLE ? 0x11 : 0x10); }

BOOL WriteConsoleW(HANDLE, const void* buf, DWORD n, DWORD* w, void*) {
    std::string s = to_utf8((const wchar_t*)buf, n);
    pthread_mutex_lock(&g_outMx);
    g_out += s;
    pthread_mutex_unlock(&g_outMx);
    fputs(s.c_str(), stdout);
    fflush(stdout);
    if (w) *w = n;
    return 1;
}
BOOL ReadConsoleW(HANDLE, void*, DWORD, DWORD* r, void*) { if (r) *r = 0; return 1; }
BOOL FlushConsoleInputBuffer(HANDLE) { return 1; }
BOOL SetConsoleCtrlHandler(CTRL_HANDLER_FN, BOOL) { return 1; }
BOOL GetConsoleMode(HANDLE, DWORD* m) { *m = 0x1F7; return 1; }
BOOL SetConsoleMode(HANDLE, DWORD) { return 1; }
BOOL SetConsoleTitleW(const wchar_t*) { return 1; }
BOOL SetConsoleTextAttribute(HANDLE, WORD) { return 1; }
BOOL Beep(DWORD, DWORD ms) { usleep(ms * 200u); return 1; }
HANDLE GetProcessHeap(void) { return H(0x20); }
void* HeapAlloc(HANDLE, DWORD, usize n) { return malloc(n); }
void* HeapReAlloc(HANDLE, DWORD, void* p, usize n) { return realloc(p, n); }
BOOL HeapFree(HANDLE, DWORD, void* p) { free(p); return 1; }

DWORD GetTempPathW(DWORD, wchar_t* buf) { wstr_set(buf, "/tmp/"); return 5; }

HANDLE CreateFileW(const wchar_t* name, DWORD access, DWORD, void*, DWORD disp, DWORD flags, HANDLE) {
    std::string p = wpath(name);
    int of = (access & W_GENERIC_WRITE) ? ((access & W_GENERIC_READ) ? O_RDWR : O_WRONLY) : O_RDONLY;
    if (disp == W_CREATE_ALWAYS) of |= O_CREAT | O_TRUNC;
    int fd = open(p.c_str(), of, 0644);
    if (fd < 0) return H(-1);
    if (flags & W_FILE_FLAG_DELETE_ON_CLOSE) unlink(p.c_str());
    return H(H_FILE0 + fd);
}
BOOL WriteFile(HANDLE h, const void* buf, DWORD n, DWORD* done, void*) {
    ssize_t r = write((int)((intptr_t)h - H_FILE0), buf, n);
    if (done) *done = r > 0 ? (DWORD)r : 0;
    return r == (ssize_t)n;
}
BOOL ReadFile(HANDLE h, void* buf, DWORD n, DWORD* done, void*) {
    size_t got = 0;
    while (got < n) {
        ssize_t r = read((int)((intptr_t)h - H_FILE0), (char*)buf + got, n - got);
        if (r <= 0) break;
        got += (size_t)r;
    }
    if (done) *done = (DWORD)got;
    return 1;
}
BOOL SetFilePointerEx(HANDLE h, i64 dist, i64* np, DWORD method) {
    off_t r = lseek((int)((intptr_t)h - H_FILE0), dist, method == 0 ? SEEK_SET : method == 1 ? SEEK_CUR : SEEK_END);
    if (np) *np = r;
    return r >= 0;
}
BOOL GetDiskFreeSpaceExW(const wchar_t*, u64* a, u64* t, u64* f) {
    if (a) *a = 1ull << 40;
    if (t) *t = 1ull << 41;
    if (f) *f = 1ull << 40;
    return 1;
}
DWORD GetModuleFileNameW(void*, wchar_t* buf, DWORD) { wstr_set(buf, "/tmp/di2emu/DeadIsland2Trainer.exe"); return 34; }

DWORD GetEnvironmentVariableW(const wchar_t*, wchar_t* buf, DWORD) { wstr_set(buf, "/tmp/di2emu-appdata"); return 19; }

DWORD WaitForSingleObject(HANDLE, DWORD) {
    int pid = g_pid.load();
    if (!pid) return W_WAIT_OBJECT_0;
    int st = 0;
    pid_t r = waitpid(pid, &st, WNOHANG);
    if (r == 0) return 0x102;   // WAIT_TIMEOUT -> laeuft noch
    g_pid.store(0);
    return W_WAIT_OBJECT_0;
}
void GetLocalTime(SYSTEMTIME_* st) {
    time_t t = time(nullptr);
    struct tm tm;
    localtime_r(&t, &tm);
    st->wHour = (WORD)tm.tm_hour; st->wMinute = (WORD)tm.tm_min; st->wSecond = (WORD)tm.tm_sec;
}
static u64 g_lastPoll = 0, g_maxGap = 0;
short GetAsyncKeyState(int vk) {
    if (vk == 0x70) {   // einmal pro Abfragerunde
        u64 now = GetTickCount64();
        if (g_lastPoll && now - g_lastPoll > g_maxGap) g_maxGap = now - g_lastPoll;
        g_lastPoll = now;
    }
    return g_key.load() == vk ? (short)0x8000 : 0;
}
u32 timeBeginPeriod(u32) { return 0; }

void trainer_main();
}  // extern "C"

// ================================================================ Szenario

static FILE* g_to;
static FILE* g_from;
static int g_ok = 0, g_fail = 0;
static size_t g_cursor = 0;

static void check(bool c, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char msg[512];
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    if (c) g_ok++; else g_fail++;
    fprintf(stdout, "\n        >>> %s %s\n", c ? "[OK]    " : "[FEHLER]", msg);
    fflush(stdout);
}

static void spawn_dummy(const char* path, bool staged = false) {
    int in[2], out[2];
    if (pipe(in) || pipe(out)) exit(2);
    pid_t pid = fork();
    if (pid == 0) {
        dup2(in[0], 0); dup2(out[1], 1);
        close(in[1]); close(out[0]);
        if (staged) execl(path, path, "--staged", (char*)nullptr);
        else execl(path, path, (char*)nullptr);
        _exit(127);
    }
    close(in[0]); close(out[1]);
    g_to = fdopen(in[1], "w");
    g_from = fdopen(out[0], "r");
    setvbuf(g_to, nullptr, _IOLBF, 0);
    usleep(400000);
    g_pid.store(pid);
}

static std::string cmd(const char* c) {
    char r[512] = {0};
    fprintf(g_to, "%s\n", c);
    fflush(g_to);
    if (!fgets(r, sizeof r, g_from)) r[0] = 0;
    return r;
}
static float health() { float h = -1; sscanf(cmd("get").c_str(), "HEALTH %f", &h); return h; }
static float maxh() { float m = -1; sscanf(strstr(cmd("info").c_str(), "max="), "max=%f", &m); return m; }

static void press(int vk) {
    if (getenv("DI2EMU_TRACE")) fprintf(stdout, "\n        [trace] press 0x%x, letzte Abfrage vor %llu ms, groesste Luecke %llu ms\n", vk, GetTickCount64() - g_lastPoll, g_maxGap);
    g_maxGap = 0;
    g_key.store(vk);
    usleep(120000);
    g_key.store(0);
    usleep(60000);
}

// Wartet, bis die Trainer-Ausgabe (ab der letzten Position) den Text enthaelt.
static bool wait_for(const char* text, int timeoutMs) {
    for (int t = 0; t < timeoutMs; t += 20) {
        pthread_mutex_lock(&g_outMx);
        size_t pos = g_out.find(text, g_cursor);
        if (pos != std::string::npos) g_cursor = pos + strlen(text);
        pthread_mutex_unlock(&g_outMx);
        if (pos != std::string::npos) return true;
        usleep(20000);
    }
    return false;
}

static void* trainer_thread(void*) { trainer_main(); return nullptr; }
// Nach einer Aktion verwirft der Trainer Tasten, die waehrend der Aktion gedrueckt wurden.
// Ein Mensch drueckt die naechste Taste nie innerhalb von Millisekunden - der Test wartet kurz.
static void settle() { usleep(250000); }

static bool contains_from_cursor(const char* text) {
    pthread_mutex_lock(&g_outMx);
    bool r = g_out.find(text, g_cursor) != std::string::npos;
    pthread_mutex_unlock(&g_outMx);
    return r;
}
static float gas() { float h = -1; sscanf(cmd("getgas").c_str(), "GAS %f", &h); return h; }
static float getreal() { float h = -1; sscanf(cmd("getreal").c_str(), "REAL %f", &h); return h; }
static unsigned getbit() { unsigned b = 0; sscanf(cmd("getbit").c_str(), "BIT %u", &b); return b; }

int main(int argc, char** argv) {
    const char* dummy = argc > 1 ? argv[1] : "./dummy_game";
    signal(SIGPIPE, SIG_IGN);
    mkdir("/tmp/di2emu", 0755);
    unlink("/tmp/di2emu/DeadIsland2Trainer.profile");
    unlink("/tmp/di2emu/DeadIsland2Trainer.log");

    pthread_t th;
    pthread_create(&th, nullptr, trainer_thread, nullptr);
    check(wait_for("Warte auf Dead Island 2", 3000), "Trainer startet und wartet auf das Spiel");

    // ---- 0) Wie im echten Spiel: Trainer laeuft schon, Spiel startet -> Hauptmenue -> Spielstand
    spawn_dummy(dummy, true);
    check(wait_for("Dead Island 2 gefunden", 4000), "Frueher Start: Spiel erkannt");
    check(wait_for("Sobald du im Spiel bist", 2000), "Hinweis: schaltet sich im Spiel automatisch ein");
    usleep(4500000);
    check(!contains_from_cursor("Unendlich Leben AN") && !contains_from_cursor("klassische Suche") &&
          !contains_from_cursor("Automatik nicht") && !contains_from_cursor("Abbild"),
          "Startbildschirm: keine Suche, keine Fehlermeldung");
    press(0x70);
    check(wait_for("werden noch gelesen", 2000), "F1 waehrend das Spiel noch startet -> Hinweis");
    cmd("boot");
    check(wait_for("Spielstrukturen erkannt", 7000), "Spielstrukturen erkannt, obwohl die Namen erst spaeter entstanden sind");
    usleep(2500000);
    check(!contains_from_cursor("Unendlich Leben AN") && !contains_from_cursor("Abbild"), "Hauptmenue: weiterhin keine Suche");
    press(0x70);
    check(wait_for("noch nicht im Spiel", 3000), "F1 im Hauptmenue -> 'noch nicht im Spiel'");
    press(0x77);
    check(wait_for("nochmal dr", 3000), "F8 im Hauptmenue -> Rueckfrage statt Speichersuche");
    cmd("play");
    check(wait_for("Unendlich Leben AN (automatisch): DIHealthComponent.Health", 8000), "Spielstand geladen -> Leben automatisch eingefroren");
    {
        const float m0 = maxh();
        for (int k = 0; k < 3; k++) { cmd("damage 45"); usleep(30000); }
        const float h0 = health();
        check(h0 > m0 - 0.01f, "Leben bleibt voll (%.1f)", h0);
    }
    cmd("quit");
    check(wait_for("wurde beendet", 4000), "Spielende erkannt");
    check(wait_for("Warte auf Dead Island 2", 3000), "Trainer wartet wieder");

    // ---- 1) Automatik: Spiel starten -> Leben wird ohne Zutun gefunden
    spawn_dummy(dummy);
    check(wait_for("Dead Island 2 gefunden", 4000), "Spiel erkannt (Prozess + Modul + PE-Header)");
    check(wait_for("Spielstrukturen erkannt", 6000), "Unreal-Strukturen erkannt (Namen-Tabelle + Objektliste)");
    check(wait_for("Unendlich Leben AN (automatisch): DIHealthComponent.Health", 6000), "Automatik: Leben per Name gefunden und eingefroren");
    const float mx = maxh();
    for (int k = 0; k < 4; k++) { cmd("damage 45"); usleep(30000); }
    float h = health(), hg = gas();
    check(h > mx - 0.01f && hg > mx - 0.01f, "Leben bleibt voll nach 4x 45 Schaden (Komponente %.1f, GAS %.1f)", h, hg);

    // ---- 1b) v2.2: Unverwundbar-Schalter der Engine (AActor::bCanBeDamaged)
    {
        const unsigned b = getbit();
        check((b & 0x80) == 0 && (b & 0x07) == 0x07, "Unverwundbar-Schalter geloescht, andere Bits im Byte erhalten (0x%02x)", b);
        cmd("godrespect on");
        const std::string r = cmd("damage 100");
        check(r.find("IGNORED") != std::string::npos, "Spiel mit Engine-Schadenspruefung: Treffer wird ignoriert");
        cmd("godrespect off");
    }
    // ---- 1c) v2.2: Spiel haelt das echte Leben unbenannt, "Health" ist nur eine Kopie (wie vermutlich DI2)
    {
        cmd("hidden on");
        cmd("damage 80");
        check(wait_for("Versteckte Kopie des Lebens gefunden", 4000), "Beim ersten Treffer: versteckte Kopie gefunden und mit eingefroren");
        usleep(100000);
        float rr = getreal();
        check(rr > mx - 0.01f, "Echtes Leben wieder voll (%.1f)", rr);
        for (int k = 0; k < 3; k++) { cmd("damage 50"); usleep(30000); }
        rr = getreal();
        check(rr > mx - 0.01f && health() > mx - 0.01f, "Weitere Treffer: echtes Leben und Kopie bleiben voll (%.1f)", rr);
        cmd("hidden off");
    }

    // ---- 2) Respawn + Ladebildschirm
    cmd("respawn");
    check(wait_for("Spielfigur neu geladen", 4000), "Respawn: neue Spielfigur sofort uebernommen");
    cmd("damage 60");
    usleep(50000);
    h = health();
    check(h > mx - 0.01f, "Leben weiter geschuetzt (%.1f)", h);
    cmd("despawn");
    check(wait_for("Spielfigur wird geladen", 4000), "Ladebildschirm erkannt");
    usleep(3000000);
    cmd("spawn");
    check(wait_for("Spielfigur neu geladen", 5000), "Nach dem Laden automatisch wiedergefunden");
    cmd("damage 70");
    usleep(50000);
    h = health();
    check(h > mx - 0.01f, "Leben nach Ladebildschirm geschuetzt (%.1f)", h);

    // ---- 3) F5 aus / F1 an
    press(0x74);
    check(wait_for("Unendlich Leben AUS", 2000), "F5: AUS");
    check((getbit() & 0x80) != 0, "F5 AUS stellt den Unverwundbar-Schalter wieder her");
    cmd("damage 30");
    h = health();
    check(h < mx - 1.0f, "Ohne Trainer sinkt das Leben (%.1f)", h);
    usleep(600000);
    check(!contains_from_cursor("Unendlich Leben AN"), "Nach F5 AUS schaltet sich die Automatik nicht von selbst wieder ein");
    press(0x70);
    check(wait_for("Unendlich Leben AN (automatisch)", 4000), "F1: automatische Suche schaltet wieder ein");
    usleep(50000);
    check((getbit() & 0x80) == 0, "F1: Unverwundbar-Schalter wieder geloescht");
    cmd("damage 80");
    usleep(50000);
    h = health();
    check(h > mx - 0.01f, "Leben geschuetzt nach F1 (%.1f)", h);
    press(0x71);
    check(wait_for("zuerst mit F5 ausschalten", 2000), "F2 waehrend aktivem Freeze -> Hinweis statt Absturz");

    // ---- 4) klassische Suche (falls die Automatik nichts findet) - mit Regeneration
    press(0x74);
    check(wait_for("Unendlich Leben AUS", 2000), "F5: AUS fuer die klassische Suche");
    usleep(800000);   // Leben regeneriert voll
    press(0x77);
    check(wait_for("Abbild fertig", 15000) && wait_for("SOFORT F2", 2000), "F8: Speicherabbild erstellt");
    settle();
    bool ready = false;
    for (int round = 0; round < 10 && !ready; round++) {
        cmd("damage 70");
        press(0x71);
        check(wait_for("Treffer:", 6000), "F2 sofort nach dem Treffer (Runde %d)", round + 1);
        settle();
        ready = contains_from_cursor("Bereit!");
        if (ready) break;
        usleep(700000);   // Regeneration bis voll
        press(0x72);
        check(wait_for("Leben gestiegen:", 6000), "F3 Leben gestiegen (Runde %d)", round + 1);
        settle();
        ready = contains_from_cursor("Bereit!");
        if (ready) break;
        press(0x73);
        check(wait_for("Voll und stillstehend", 6000), "F4 voll und stillstehend (Runde %d)", round + 1);
        settle();
        ready = contains_from_cursor("Bereit!");
    }
    check(ready, "Klassische Suche eingegrenzt -> 'Bereit! F5 ...'");
    press(0x74);
    check(wait_for("Unendlich Leben AN", 3000), "F5: Unendlich Leben AN (klassisch)");
    check(wait_for("Profil gespeichert", 2000), "Profil fuer die Schnellsuche gespeichert");
    for (int k = 0; k < 3; k++) { cmd("damage 50"); usleep(30000); }
    h = health();
    check(h > mx - 0.01f, "Leben geschuetzt nach klassischer Suche (%.1f)", h);

    // ---- 5) Spiel beenden und neu starten -> Automatik
    cmd("quit");
    check(wait_for("wurde beendet", 4000), "Spielende erkannt");
    spawn_dummy(dummy);
    check(wait_for("Dead Island 2 gefunden", 5000), "Neustart erkannt");
    check(wait_for("Unendlich Leben AN (automatisch)", 8000), "Neustart: Leben automatisch gefunden");
    const float mx2 = maxh();
    cmd("damage 99");
    usleep(50000);
    h = health();
    check(h > mx2 - 0.01f, "Neustart: Leben geschuetzt (%.1f)", h);

    // ---- 6) Logdatei
    FILE* lf = fopen("/tmp/di2emu/DeadIsland2Trainer.log", "rb");
    std::string log;
    if (lf) { char b[4096]; size_t n; while ((n = fread(b, 1, sizeof b, lf)) > 0) log.append(b, n); fclose(lf); }
    check(log.find("UE: FNamePool") != std::string::npos && log.find("eingefroren: DIHealthComponent.Health") != std::string::npos &&
          log.find("Unendlich Leben AN") != std::string::npos, "Logdatei neben der .exe mit Diagnose (%zu Bytes)", log.size());
    check(log.find("Freeze-Statistik DIHealthComponent.Health") != std::string::npos && log.find("UE-Journal: v ") != std::string::npos &&
          log.find("UE-Objekt DIHealthComponent") != std::string::npos && log.find("HealthFractionOnRevive @") == std::string::npos,
          "Log enthaelt Freeze-Statistik, Aenderungs-Journal und Datenmodell; Revive-Wert nicht eingefroren");

    cmd("quit");
    usleep(300000);
    printf("\n\nEnd-to-End-Ergebnis: %d bestanden, %d fehlgeschlagen\n", g_ok, g_fail);
    fflush(stdout);
    _exit(g_fail ? 1 : 0);
}
