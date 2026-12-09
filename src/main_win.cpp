// Dead Island 2 Trainer - Unendlich Leben (v2.2)
// Konsolenoberflaeche mit globalen Hotkeys (funktionieren auch, waehrend das Spiel im Vordergrund ist).
//
// Ablauf:
//  1. Automatik: Unreal-Strukturen des Spiels lesen, und erst wenn die eigene Spielfigur im Spiel ist,
//     die Eigenschaft "Health" per Name einfrieren - ohne Zutun des Spielers. Im Hauptmenue wird nur
//     still gewartet.
//  2. Rueckfall (nur auf Tastendruck): klassische Wertesuche (an die passive Regeneration von
//     Dead Island 2 angepasst) oder gespeichertes Profil (Schnellsuche).
#include "win32.h"
#include "platform.h"
#include "platform_win.h"
#include "scanner.h"
#include "uobject.h"
#include "freezer.h"
#include "profile.h"
#include "trainer_core.h"
#include "ue.h"

static const wchar_t* const GAME_EXE   = L"DeadIsland-Win64-Shipping.exe";
static const wchar_t* const PROFILE_FN = L"DeadIsland2Trainer.profile";
static const wchar_t* const LOG_FN     = L"DeadIsland2Trainer.log";
static const u32 MAX_FREEZE_CANDIDATES = 24;
static const u32 UE_RETRY_MS           = 3000;     // Unreal-Strukturen: Abstand der Versuche
static const u32 UE_RETRY_SLOW_MS      = 10000;
static const u32 UE_FAIL_NOTICE        = 5;        // ab so vielen Fehlversuchen in Folge (Aufbau unbekannt) Hinweis zeigen
static const u32 UE_SEARCH_NOTICE      = 60;       // ... bzw. wenn die Strukturen gar nicht gefunden werden
static const u32 MENU_POLL_MS          = 500;      // PlayerController ohne Spielfigur: billige Pruefung
static const u32 MENU_FULL_MS          = 5000;     // ... und gelegentlich eine vollstaendige Suche
static const u32 NOPC_FULL_MS          = 4000;

enum : WORD { C_DEFAULT = 0x07, C_DIM = 0x08, C_WHITE = 0x0F, C_GREEN = 0x0A, C_RED = 0x0C, C_YELLOW = 0x0E, C_CYAN = 0x0B };

enum : int { VK_F1_ = 0x70, VK_F2_ = 0x71, VK_F3_ = 0x72, VK_F4_ = 0x73, VK_F5_ = 0x74, VK_F6_ = 0x75,
             VK_F8_ = 0x77, VK_F9_ = 0x78 };

static HANDLE g_out;
static HANDLE g_in;
static HANDLE g_log;

// ================================================================ Textausgabe

struct Text { wchar_t b[600]; u32 n; };

static void t_init(Text& t) { t.n = 0; t.b[0] = 0; }
static void t_c(Text& t, wchar_t c) {
    if (t.n + 1 < sizeof(t.b) / sizeof(t.b[0])) { t.b[t.n++] = c; t.b[t.n] = 0; }
}
static void t_s(Text& t, const wchar_t* s) { while (*s) t_c(t, *s++); }
static void t_a(Text& t, const char* s) { while (*s) t_c(t, (wchar_t)(u8)*s++); }   // ASCII
static void t_u(Text& t, u64 v) {   // mit Tausenderpunkten
    wchar_t tmp[32];
    int k = 0, g = 0;
    do {
        if (g == 3) { tmp[k++] = L'.'; g = 0; }
        tmp[k++] = (wchar_t)(L'0' + v % 10);
        v /= 10;
        g++;
    } while (v);
    while (k) t_c(t, tmp[--k]);
}
static void t_hex(Text& t, u64 v) {
    t_s(t, L"0x");
    wchar_t tmp[17];
    int k = 0;
    do { tmp[k++] = L"0123456789ABCDEF"[v & 15]; v >>= 4; } while (v);
    while (k) t_c(t, tmp[--k]);
}
static void t_f(Text& t, float f, int dec) {
    if (f != f) { t_s(t, L"NaN"); return; }
    if (f < 0) { t_c(t, L'-'); f = -f; }
    if (f > 1e15f) { t_s(t, L"(sehr groß)"); return; }
    u64 scale = 1;
    for (int i = 0; i < dec; i++) scale *= 10;
    const u64 v = (u64)((double)f * (double)scale + 0.5);
    u64 ip = v / scale, fp = v % scale;
    t_u(t, ip);
    if (dec > 0) {
        t_c(t, L',');
        wchar_t tmp[8];
        for (int i = dec - 1; i >= 0; i--) { tmp[i] = (wchar_t)(L'0' + fp % 10); fp /= 10; }
        for (int i = 0; i < dec; i++) t_c(t, tmp[i]);
    }
}
static void t_bytes(Text& t, u64 b) {
    if (b >= (1ull << 30)) { t_f(t, (float)((double)b / (double)(1ull << 30)), 1); t_s(t, L" GB"); }
    else { t_u(t, b >> 20); t_s(t, L" MB"); }
}
static void t_secs(Text& t, u64 ms) { t_f(t, (float)ms / 1000.0f, 1); t_s(t, L" s"); }
static void t_value(Text& t, VType vt, u32 bits) {
    if (vt == VT_F32) { t_f(t, bits_f32(bits), 1); return; }
    i32 v = (i32)bits;
    if (v < 0) { t_c(t, L'-'); v = -v; }
    t_u(t, (u64)v);
}

static void out(const wchar_t* s) {
    DWORD n = 0;
    while (s[n]) n++;
    DWORD w = 0;
    WriteConsoleW(g_out, s, n, &w, nullptr);
}
static void color(WORD c) { SetConsoleTextAttribute(g_out, c); }

// ---------------------------------------------------------------- Logdatei (UTF-8, neben der .exe)

static void log_raw(const char* s, u32 n) {
    if (!g_log) return;
    DWORD w = 0;
    WriteFile(g_log, s, n, &w, nullptr);
}
static void log_wide(const wchar_t* s) {
    char buf[1800];
    u32 n = 0;
    for (; *s && n + 4 < sizeof(buf); s++) {
        const u32 c = (u16)*s;
        if (c < 0x80) buf[n++] = (char)c;
        else if (c < 0x800) { buf[n++] = (char)(0xC0 | (c >> 6)); buf[n++] = (char)(0x80 | (c & 63)); }
        else { buf[n++] = (char)(0xE0 | (c >> 12)); buf[n++] = (char)(0x80 | ((c >> 6) & 63)); buf[n++] = (char)(0x80 | (c & 63)); }
    }
    log_raw(buf, n);
}
static void timestamp(wchar_t* ts) {
    SYSTEMTIME_ st;
    GetLocalTime(&st);
    ts[0] = L'[';
    ts[1] = (wchar_t)(L'0' + st.wHour / 10);   ts[2] = (wchar_t)(L'0' + st.wHour % 10);   ts[3] = L':';
    ts[4] = (wchar_t)(L'0' + st.wMinute / 10); ts[5] = (wchar_t)(L'0' + st.wMinute % 10); ts[6] = L':';
    ts[7] = (wchar_t)(L'0' + st.wSecond / 10); ts[8] = (wchar_t)(L'0' + st.wSecond % 10);
    ts[9] = L']'; ts[10] = L' '; ts[11] = 0;
}

static void path_append(wchar_t* dst, u32 cap, const wchar_t* s) {
    u32 k = 0;
    while (dst[k]) k++;
    while (*s && k + 1 < cap) dst[k++] = *s++;
    dst[k] = 0;
}
static void exe_dir_file(wchar_t* buf, const wchar_t* fn) {   // buf: 600 Zeichen
    buf[0] = 0;
    const DWORD n = GetModuleFileNameW(nullptr, buf, 520);
    if (!n || n >= 520) { buf[0] = 0; return; }
    u32 cut = 0;
    for (u32 i = 0; i < n; i++)
        if (buf[i] == L'\\' || buf[i] == L'/') cut = i + 1;
    buf[cut] = 0;
    path_append(buf, 600, fn);
}
static void appdata_file(wchar_t* buf, const wchar_t* fn) {
    buf[0] = 0;
    const DWORD m = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, 520);
    if (!m || m >= 520) { buf[0] = 0; return; }
    path_append(buf, 600, L"\\");
    path_append(buf, 600, fn);
}

static void log_open() {
    wchar_t p[600];
    exe_dir_file(p, LOG_FN);
    HANDLE h = p[0] ? CreateFileW(p, W_GENERIC_WRITE, 1, nullptr, W_CREATE_ALWAYS, W_FILE_ATTRIBUTE_NORMAL, nullptr) : nullptr;
    if (handle_invalid(h)) {
        appdata_file(p, LOG_FN);
        h = p[0] ? CreateFileW(p, W_GENERIC_WRITE, 1, nullptr, W_CREATE_ALWAYS, W_FILE_ATTRIBUTE_NORMAL, nullptr) : nullptr;
    }
    g_log = handle_invalid(h) ? nullptr : h;
    if (g_log) log_raw("\xEF\xBB\xBF", 3);   // BOM, damit Notepad die Umlaute richtig zeigt
}

static char g_lastDiag[320];
static u32  g_lastDiagRep;

// Zaehler fuer wiederholte Diagnosezeilen ausgeben (vor jeder anderen Zeile im Log).
static void flush_diag_repeat() {
    if (g_lastDiagRep) {
        wchar_t ts[16];
        timestamp(ts);
        char b[64];
        u32 k = 0;
        const char* pre = "(vorherige Diagnosezeile noch ";
        while (*pre) b[k++] = *pre++;
        char num[12];
        int d = 0;
        u32 v = g_lastDiagRep;
        do { num[d++] = (char)('0' + v % 10); v /= 10; } while (v);
        while (d) b[k++] = num[--d];
        const char* post = "x)\r\n";
        while (*post) b[k++] = *post++;
        log_wide(ts);
        log_raw(b, k);
        g_lastDiagRep = 0;
    }
    g_lastDiag[0] = 0;
}

static void logt(WORD c, const Text& t) {
    flush_diag_repeat();
    wchar_t ts[16];
    timestamp(ts);
    color(C_DIM);
    out(ts);
    color(c);
    out(t.b);
    out(L"\r\n");
    color(C_DEFAULT);
    log_wide(ts);
    log_wide(t.b);
    log_raw("\r\n", 2);
}
static void logs(WORD c, const wchar_t* s) {
    Text t;
    t_init(t);
    t_s(t, s);
    logt(c, t);
}
// Diagnose nur in die Logdatei (fuer die Fehlersuche). Gleiche Zeilen hintereinander werden gezaehlt.
static void diag_cb(void*, const char* line) {
    u32 n = 0;
    while (line[n]) n++;
    bool same = n < sizeof(g_lastDiag) && g_lastDiag[0];
    for (u32 i = 0; same && i <= n; i++) same = g_lastDiag[i] == line[i];
    if (same) { g_lastDiagRep++; return; }
    flush_diag_repeat();
    for (u32 i = 0; i <= n && i < sizeof(g_lastDiag); i++) g_lastDiag[i] = line[i];
    g_lastDiag[sizeof(g_lastDiag) - 1] = 0;
    wchar_t ts[16];
    timestamp(ts);
    log_wide(ts);
    log_raw(line, n);
    log_raw("\r\n", 2);
}
static void diag_text(const Text& t) {
    flush_diag_repeat();
    wchar_t ts[16];
    timestamp(ts);
    log_wide(ts);
    log_wide(t.b);
    log_raw("\r\n", 2);
}

static u64  g_progStart, g_progLast;
static bool g_progShown;

static void progress_begin() {
    g_progStart = plat::now_ms();
    g_progLast = 0;
    g_progShown = false;
}
static void progress_cb(void* ctx, u32 pct) {
    const u64 now = plat::now_ms();
    if (now - g_progStart < 250) return;
    if (pct < 100 && now - g_progLast < 150) return;
    g_progLast = now;
    g_progShown = true;
    Text t;
    t_init(t);
    t_s(t, L"\r           ");
    t_s(t, (const wchar_t*)ctx);
    t_c(t, L' ');
    t_u(t, pct);
    t_s(t, L" %   ");
    color(C_DIM);
    out(t.b);
    color(C_DEFAULT);
}
static void progress_clear() {
    if (g_progShown) out(L"\r                                                                \r");
    g_progShown = false;
}

// ================================================================ Toene

static void beep_ok()    { Beep(880, 70); }
static void beep_ready() { Beep(988, 80); Beep(1319, 120); }
static void beep_err()   { Beep(220, 280); }
static void beep_on()    { Beep(784, 70); Beep(1047, 70); Beep(1568, 130); }
static void beep_off()   { Beep(1047, 70); Beep(659, 130); }

// ================================================================ Hotkeys (eigener Thread, nichts geht verloren)

static const int KEY_VK[] = { VK_F1_, VK_F2_, VK_F3_, VK_F4_, VK_F5_, VK_F6_, VK_F8_, VK_F9_ };
static const u32 KEY_COUNT = sizeof(KEY_VK) / sizeof(KEY_VK[0]);
static volatile u32 g_pendingKeys;

static void key_thread(void*) {
    bool down[KEY_COUNT];
    for (u32 i = 0; i < KEY_COUNT; i++) down[i] = (GetAsyncKeyState(KEY_VK[i]) & 0x8000) != 0;
    for (;;) {
        for (u32 i = 0; i < KEY_COUNT; i++) {
            const bool d = (GetAsyncKeyState(KEY_VK[i]) & 0x8000) != 0;
            if (d && !down[i]) __atomic_or_fetch(&g_pendingKeys, 1u << i, __ATOMIC_SEQ_CST);
            down[i] = d;
        }
        plat::sleep_ms(10);
    }
}
static int take_key() {
    u32 p = __atomic_load_n(&g_pendingKeys, __ATOMIC_SEQ_CST);
    while (p) {
        const u32 bit = p & (~p + 1);
        if (__atomic_compare_exchange_n(&g_pendingKeys, &p, p & ~bit, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
            for (u32 i = 0; i < KEY_COUNT; i++)
                if (bit == (1u << i)) return KEY_VK[i];
            return 0;
        }
    }
    return 0;
}
static void drop_keys() { __atomic_store_n(&g_pendingKeys, 0, __ATOMIC_SEQ_CST); }

// ================================================================ Zustand

struct App {
    bool       attached;
    u32        pid;
    ModuleInfo mod;
    Scanner    sc;
    Freezer    fz;
    Profile    prof;
    bool       profLoaded;
    // Unreal-Analyse
    UEContext* ue;
    bool       ueReady;
    u32        ueAttempts;
    u64        ueNext;
    u32        ueFailStreak;    // Versuche in Folge mit "Aufbau nicht erkannt"
    bool       ueNoticeShown;   // "Automatik nicht moeglich" wurde angezeigt
    // Spielfigur
    UEPlayer   player;          // zuletzt gesehen (controller != 0: PlayerController, pawn != 0: im Spiel)
    bool       inGame;
    u64        playerNextPoll;
    u64        playerNextFull;
    u64        noHealthPawn;    // fuer diese Spielfigur wurde "kein Leben-Wert" schon gemeldet
    bool       reflectMode;     // Freeze-Eintraege stammen aus der Unreal-Analyse
    bool       refreshPending;  // Spielfigur wird geladen: gleich nochmal suchen
    u32        refreshTries;
    u64        monitorNext;
    bool       loadingShown;
    // Automatik
    bool       autoOn;          // automatisch einschalten erlaubt (bis der Spieler F5 = AUS drueckt)
    bool       menuShown;       // "Warte, bis du im Spiel bist" angezeigt
    i32        staleSeen;
    bool       waitingShown;
    bool       deniedShown;
    u64        nextProcessCheck;
    u64        trackNext;       // klassische Suche: naechster Beobachtungsdurchlauf
    u64        confirmUntil;    // F8/F6 ausserhalb des Spiels: zweiter Tastendruck bis dahin = trotzdem
    int        confirmKey;
    // v2.2: Ueberwachung des Einfrierens
    u32        ueItems;         // so viele Freeze-Eintraege stammen direkt aus der Namenssuche
    u32        seenCorr[FREEZE_MAX];
    u32        statCorr[FREEZE_MAX];
    u32        statFails[FREEZE_MAX];
    bool       failWarned;
    u64        learnNext, statNext, journalNext, statStart;
    u32        learned;
    u64        dumpedPawn;
};
// Kandidaten fuer versteckte Kopien, je Wert aus der Namenssuche (die ersten 4 Freeze-Eintraege)
struct Pending { u32 n; u32 dip; u64 nextTry; u32 lines; UECopy c[16]; };
static Pending g_pend[4];
static App g;
static QuickFindResult g_qr;
static UEHealth g_hits[16];
static char g_fzDesc[FREEZE_MAX][96];
static wchar_t g_profilePath[600];
static wchar_t g_profilePath2[600];

static bool freeze_on() { return freezer_is_enabled(&g.fz); }
static bool freeze_complete() { return freeze_on() && freezer_active(&g.fz) == g.fz.count; }
static bool profile_usable() { return g.profLoaded && g.attached && profile_matches(g.prof, g.mod); }

// ================================================================ Profil-Datei

static bool profile_load_from(const wchar_t* path, Profile* p) {
    if (!path[0]) return false;
    HANDLE h = CreateFileW(path, W_GENERIC_READ, 1, nullptr, W_OPEN_EXISTING, W_FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle_invalid(h)) return false;
    DWORD done = 0;
    const bool ok = ReadFile(h, p, sizeof(Profile), &done, nullptr) && done == sizeof(Profile);
    CloseHandle(h);
    return ok && profile_valid(*p);
}
static bool profile_save_to(const wchar_t* path, const Profile* p) {
    if (!path[0]) return false;
    HANDLE h = CreateFileW(path, W_GENERIC_WRITE, 0, nullptr, W_CREATE_ALWAYS, W_FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle_invalid(h)) return false;
    DWORD done = 0;
    const bool ok = WriteFile(h, p, sizeof(Profile), &done, nullptr) && done == sizeof(Profile);
    CloseHandle(h);
    return ok;
}
static bool profile_load(Profile* p) { return profile_load_from(g_profilePath, p) || profile_load_from(g_profilePath2, p); }
static bool profile_save(const Profile* p) { return profile_save_to(g_profilePath, p) || profile_save_to(g_profilePath2, p); }

// ================================================================ Unreal-Analyse (laeuft still im Hintergrund)

static void ue_step() {
    if (g.ueReady || !g.ue) return;
    const u64 now = plat::now_ms();
    if (now < g.ueNext) return;
    g.ueAttempts++;
    g.ueReady = ue_init(g.ue);
    if (g.ueReady) {
        Text t;
        t_init(t);
        t_s(t, L"Spielstrukturen erkannt (");
        t_u(t, ue_object_count(g.ue));
        t_s(t, L" Objekte).");
        logt(C_DIM, t);
        g.playerNextFull = now;
        return;
    }
    g.ueNext = now + (g.ueAttempts < 40 ? UE_RETRY_MS : UE_RETRY_SLOW_MS);
    const UEStatus st = ue_status(g.ue);
    g.ueFailStreak = st == UES_FAILED ? g.ueFailStreak + 1 : 0;
    if (!g.ueNoticeShown && (g.ueFailStreak >= UE_FAIL_NOTICE || g.ueAttempts >= UE_SEARCH_NOTICE)) {
        g.ueNoticeShown = true;
        logs(C_YELLOW, L"Automatik nicht möglich (Spielstrukturen nicht erkannt – Details in der Logdatei).");
        logs(C_YELLOW, L"Im Spiel manuell suchen: F8 bei vollem Leben, dann Treffer + F2 usw.");
    }
}

static void set_desc(u32 i, const char* a) {
    if (i >= FREEZE_MAX) return;
    u32 k = 0;
    while (a[k] && k + 1 < sizeof(g_fzDesc[0])) { g_fzDesc[i][k] = a[k]; k++; }
    g_fzDesc[i][k] = 0;
}

static void reset_watch() {
    mem_zero(g.seenCorr, sizeof(g.seenCorr));
    mem_zero(g.statCorr, sizeof(g.statCorr));
    mem_zero(g.statFails, sizeof(g.statFails));
    mem_zero(g_pend, sizeof(g_pend));
    g.learned = 0;
    const u64 now = plat::now_ms();
    g.learnNext = now + 50;
    g.statNext = now + 3000;
    g.statStart = now;
    g.journalNext = now + 250;
}

// Unverwundbar-Schalter wieder herstellen (beim Ausschalten bzw. Beenden)
static void restore_god() {
    for (u32 i = 0; i < g.fz.count; i++) {
        const FreezeItem& it = g.fz.items[i];
        if (it.kind != FZ_BITCLEAR || !it.active) continue;
        u64 vt = 0;
        if (!plat::proc_read(it.owner, &vt, 8) || vt != it.vtable) continue;
        u8 b = 0;
        if (!plat::proc_read(it.addr, &b, 1)) continue;
        b = (u8)(b | (u8)it.target);
        plat::proc_write(it.addr, &b, 1);
    }
}

// Treffer der Unreal-Analyse einfrieren. again = Spielfigur neu geladen (kein Dreiklang).
static void stat_log();

static void apply_ue_hits(u32 n, const UEPlayer& pl, bool again) {
    if (freeze_on()) stat_log();   // Bilanz der vorigen Spielfigur
    FreezeItem items[FREEZE_MAX];
    const u32 k = core_items_from_ue(g_hits, n, items, FREEZE_MAX);
    for (u32 i = 0; i < k; i++) set_desc(i, g_hits[i].desc);
    u32 total = k;
    // Unverwundbar-Schalter der Unreal Engine (AActor::bCanBeDamaged) der eigenen Spielfigur loeschen
    u64 godAddr = 0;
    u8 godMask = 0;
    bool god = false;
    if (pl.pawn && total < FREEZE_MAX && ue_find_bool(g.ue, pl.pawn, "bCanBeDamaged", &godAddr, &godMask)) {
        FreezeItem gi;
        mem_zero(&gi, sizeof(gi));
        gi.addr = godAddr;
        gi.owner = pl.pawn;
        plat::proc_read(pl.pawn, &gi.vtable, 8);
        gi.target = godMask;
        gi.type = VT_I32;
        gi.kind = FZ_BITCLEAR;
        items[total] = gi;
        set_desc(total, "Unverwundbar-Schalter (bCanBeDamaged)");
        total++;
        god = true;
    }
    scanner_reset(&g.sc);
    freezer_enable(&g.fz, items, total);
    g.ueItems = k;
    reset_watch();
    g.staleSeen = 0;
    g.reflectMode = true;
    g.refreshPending = false;
    g.player = pl;
    g.inGame = pl.pawn != 0;
    g.monitorNext = plat::now_ms() + 500;
    g.loadingShown = false;
    g.menuShown = false;
    // anzeigen: groesster Zielwert (das eigentliche Leben, nicht Nebenwerte), bei Gleichstand die
    // einfachste Eigenschaft (Klasse.Name statt Klasse.Struct.Feld)
    u32 show = 0;
    for (u32 i = 1; i < n; i++) {
        const float a = g_hits[i].type == VT_F32 ? bits_f32(g_hits[i].target) : (float)(i32)g_hits[i].target;
        const float b = g_hits[show].type == VT_F32 ? bits_f32(g_hits[show].target) : (float)(i32)g_hits[show].target;
        u32 da = 0, db = 0;
        for (const char* d = g_hits[i].desc; *d; d++) if (*d == '.') da++;
        for (const char* d = g_hits[show].desc; *d; d++) if (*d == '.') db++;
        if (a > b + 0.01f || (a > b - 0.01f && da < db)) show = i;
    }
    Text t;
    t_init(t);
    t_s(t, again ? L"Spielfigur neu geladen – Unendlich Leben bleibt aktiv: " : L"Unendlich Leben AN (automatisch): ");
    t_a(t, g_hits[show].desc);
    t_s(t, L" = ");
    t_value(t, (VType)g_hits[show].type, g_hits[show].value);
    t_s(t, L" / ");
    t_value(t, (VType)g_hits[show].type, g_hits[show].target);
    if (k > 1) { t_s(t, L"  (+"); t_u(t, k - 1); t_s(t, k == 2 ? L" weiterer Wert)" : L" weitere Werte)"); }
    if (god) t_s(t, L"  + Unverwundbar-Schalter");
    logt(again ? C_DEFAULT : C_GREEN, t);
    for (u32 i = 0; i < total; i++) {   // vollstaendige Liste ins Log
        Text d;
        t_init(d);
        t_s(d, L"  eingefroren: ");
        t_a(d, g_fzDesc[i]);
        t_s(d, L" @ ");
        t_hex(d, items[i].addr);
        diag_text(d);
    }
    // Diagnose: Datenmodell (einmal je Spielfigur) und Aenderungs-Journal
    u64 objs[8];
    u32 no = 0;
    for (u32 i = 0; i < n && no < 4; i++) {
        bool dup = false;
        for (u32 j = 0; j < no; j++) if (objs[j] == g_hits[i].owner) dup = true;
        if (!dup) objs[no++] = g_hits[i].owner;
    }
    if (pl.pawn) objs[no++] = pl.pawn;
    if (pl.playerState) objs[no++] = pl.playerState;
    if (g.dumpedPawn != pl.pawn) {
        g.dumpedPawn = pl.pawn;
        for (u32 i = 0; i < no; i++) ue_dump_object(g.ue, objs[i]);
    }
    ue_journal_start(g.ue, objs, no);
    if (!again) beep_on();
}

static u32 ue_find(UEPlayer* pl) {
    if (!g.ueReady) { mem_zero(pl, sizeof(*pl)); return 0; }
    return ue_find_player_health(g.ue, g_hits, 16, pl);
}

enum SearchResult { SRCH_ON, SRCH_NO_HEALTH, SRCH_PAWN_UNKNOWN, SRCH_MENU, SRCH_NO_PC, SRCH_AUTO_OFF };

// Spielfigur suchen und - falls im Spiel und erlaubt - Unendlich Leben einschalten.
static SearchResult player_search(bool userRequested) {
    const u64 now = plat::now_ms();
    UEPlayer pl;
    const u32 n = ue_find(&pl);
    g.player = pl;
    g.playerNextPoll = now + MENU_POLL_MS;
    if (pl.pawn) {
        g.inGame = true;
        if (n) {
            g.menuShown = false;
            if (g.autoOn || userRequested) { apply_ue_hits(n, pl, false); return SRCH_ON; }
            g.playerNextFull = now + 15000;
            return SRCH_AUTO_OFF;
        }
        if (!pl.pawnIsCharacter) {
            // Pawn ohne Character-Klasse und ohne Leben: meist eine Kamera-/Menue-Figur -> still weiter warten
            g.inGame = false;
            g.playerNextFull = now + MENU_FULL_MS;
            return SRCH_PAWN_UNKNOWN;
        }
        g.menuShown = false;
        g.playerNextFull = now + 10000;
        if (g.noHealthPawn != pl.pawn || userRequested) {
            g.noHealthPawn = pl.pawn;
            logs(C_YELLOW, L"Spielfigur gefunden, aber kein Leben-Wert erkannt (Details in der Logdatei).");
            logs(C_YELLOW, L"Bitte manuell suchen: F8 bei vollem Leben, dann Treffer einstecken + F2.");
            beep_err();
        }
        return SRCH_NO_HEALTH;
    }
    g.inGame = false;
    g.playerNextFull = now + (pl.controller ? MENU_FULL_MS : NOPC_FULL_MS);
    return pl.controller ? SRCH_MENU : SRCH_NO_PC;
}

// Darf eine manuelle Suche starten? Ist sicher erkennbar, dass man noch im Menue ist (PlayerController
// ohne Spielfigur), wird erst nachgefragt: ein zweiter Druck auf dieselbe Taste sucht trotzdem.
static bool allow_manual_search(int key) {
    if (!g.ueReady) return true;   // unbekannt -> dem Spieler vertrauen
    UEPlayer pl;
    const u32 n = ue_find(&pl);
    g.player = pl;
    g.inGame = pl.pawn && (pl.pawnIsCharacter || n);
    if (g.inGame || !pl.controller) return true;
    const u64 now = plat::now_ms();
    if (g.confirmKey == key && now < g.confirmUntil) { g.confirmUntil = 0; return true; }
    g.confirmKey = key;
    g.confirmUntil = now + 10000;
    logs(C_YELLOW, L"Du bist noch nicht im Spiel – erst einen Spielstand laden. (Trotzdem suchen: Taste nochmal drücken.)");
    beep_err();
    return false;
}

// ================================================================ Aktionen: klassische Suche

static void report_scan_error(i32 r) {
    switch (r) {
        case SR_NO_MEMORY:  logs(C_RED, L"Nicht genug Arbeitsspeicher für die Suche."); break;
        case SR_NO_DISK:    logs(C_RED, L"Nicht genug freier Platz im TEMP-Ordner für das Speicherabbild."); break;
        case SR_TEMPFILE:   logs(C_RED, L"Temporäre Datei konnte nicht angelegt werden."); break;
        case SR_IO:         logs(C_RED, L"Lese-/Schreibfehler während der Suche."); break;
        case SR_NO_REGIONS: logs(C_RED, L"Kein Spielspeicher lesbar – läuft das Spiel noch?"); break;
        case SR_TOO_MANY:   logs(C_RED, L"Zu viele Treffer. Bitte neu starten (F8)."); break;
        default:            logs(C_RED, L"Unbekannter Fehler bei der Suche."); break;
    }
    beep_err();
}

static void print_candidates(u32 maxList) {
    for (u64 i = 0; i < g.sc.count && i < maxList; i++) {
        Text t;
        t_init(t);
        t_s(t, L"           ");
        t_hex(t, g.sc.addr[i]);
        t_s(t, L"  =  ");
        t_value(t, g.sc.type, g.sc.val[i]);
        t_s(t, L"   (höchster Wert ");
        t_value(t, g.sc.type, g.sc.maxv[i]);
        t_s(t, L")\r\n");
        color(C_DIM);
        out(t.b);
        color(C_DEFAULT);
        diag_text(t);
    }
}

static void act_classic_search() {
    if (freeze_on()) { logs(C_YELLOW, L"Unendlich Leben ist aktiv – zuerst mit F5 ausschalten."); beep_err(); return; }
    if (!allow_manual_search(VK_F8_)) return;
    const u64 t0 = plat::now_ms();
    progress_begin();
    logs(C_WHITE, L"Klassische Suche: Speicherabbild wird erstellt (Leben sollte jetzt voll sein) ...");
    const i32 r = scanner_snapshot(&g.sc, progress_cb, (void*)L"Speicher sichern:");
    progress_clear();
    if (r != SR_OK) { report_scan_error(r); return; }
    Text t;
    t_init(t);
    t_s(t, L"Abbild fertig: ");
    t_bytes(t, g.sc.snapBytes);
    t_s(t, L" in ");
    t_u(t, g.sc.regionCount);
    t_s(t, L" Bereichen (");
    t_secs(t, plat::now_ms() - t0);
    t_s(t, L").");
    logt(C_GREEN, t);
    logs(C_DEFAULT, L"Jetzt einen Treffer einstecken (dabei nicht selbst schlagen oder sprinten) und SOFORT F2 drücken.");
    beep_ok();
}

static void act_filter(FilterKind k) {
    if (freeze_on()) { logs(C_YELLOW, L"Unendlich Leben ist aktiv – zuerst mit F5 ausschalten."); beep_err(); return; }
    if (!scanner_active(&g.sc)) { logs(C_YELLOW, L"Es läuft keine klassische Suche – mit F8 starten (bei vollem Leben)."); beep_err(); return; }
    if (g.sc.snap && k == FK_UNCHANGED) { logs(C_YELLOW, L"Als ersten Schritt bitte einen Treffer einstecken und F2 drücken."); beep_err(); return; }

    const wchar_t* what = k == FK_DECREASED ? L"Treffer" : k == FK_INCREASED ? L"Leben gestiegen" : L"Voll und stillstehend";
    const bool first = g.sc.snap != nullptr;
    const u64 t0 = plat::now_ms();
    progress_begin();
    const i32 r = scanner_filter(&g.sc, k, progress_cb, (void*)(first ? L"Vergleiche Speicher:" : L"Prüfe Kandidaten:"));
    progress_clear();
    if (r != SR_OK) { report_scan_error(r); scanner_reset(&g.sc); return; }
    g.trackNext = plat::now_ms() + 200;

    const u64 n = g.sc.count;
    Text t;
    t_init(t);
    t_s(t, what);
    t_s(t, L": ");
    t_u(t, n);
    t_s(t, n == 1 ? L" Kandidat (" : L" Kandidaten (");
    t_secs(t, plat::now_ms() - t0);
    t_s(t, L")");
    if (n == 0) {
        logt(C_RED, t);
        logs(C_RED, L"Nichts mehr übrig. Neue Suche mit F8 (bei vollem Leben).");
        logs(C_DIM, L"Tipp: F2 sofort nach dem Treffer, F4 erst wenn der Balken ganz voll ist und stillsteht.");
        scanner_reset(&g.sc);
        beep_err();
        return;
    }
    if (n <= MAX_FREEZE_CANDIDATES) {
        logt(C_GREEN, t);
        print_candidates(8);
        logs(C_GREEN, L"Bereit! F5 schaltet Unendlich Leben ein.");
        beep_ready();
        return;
    }
    logt(C_DEFAULT, t);
    if (k == FK_DECREASED)
        logs(C_DEFAULT, L"Leben wächst nach: F3. Ist der Balken wieder ganz voll und steht still: F4.");
    else if (k == FK_INCREASED)
        logs(C_DEFAULT, L"Weiter: F4, sobald der Balken ganz voll ist und stillsteht – oder Treffer + sofort F2.");
    else
        logs(C_DEFAULT, L"Weiter: Treffer einstecken + sofort F2.");
    beep_ok();
}

static void act_freeze_candidates() {
    if (g.sc.count > MAX_FREEZE_CANDIDATES) {
        Text t;
        t_init(t);
        t_s(t, L"Noch ");
        t_u(t, g.sc.count);
        t_s(t, L" Kandidaten – bitte weiter eingrenzen (höchstens 24).");
        logt(C_YELLOW, t);
        beep_err();
        return;
    }
    FreezeItem items[FREEZE_MAX];
    u32 owners = 0;
    const u32 found = core_build_freeze(&g.sc, &g.mod, items, FREEZE_MAX, &owners);
    const u32 n = core_prefer_owned(items, found);
    freezer_enable(&g.fz, items, n);
    g.staleSeen = 0;
    g.reflectMode = false;

    Text t;
    t_init(t);
    t_s(t, L"Unendlich Leben AN – ");
    t_u(t, n);
    t_s(t, n == 1 ? L" Adresse, Zielwert " : L" Adressen, Zielwert ");
    t_value(t, g.sc.type, items[0].target);
    t_s(t, L".");
    logt(C_GREEN, t);
    if (n < found) {
        t_init(t);
        t_u(t, found - n);
        t_s(t, L" Kandidaten außerhalb von Spielobjekten übersprungen. Sinkt dein Leben trotzdem: F5 aus und weiter eingrenzen.");
        logt(C_DIM, t);
    }
    beep_on();
    Profile p;
    if (core_build_profile(items, n, &g.mod, g.sc.type, &p)) {
        if (profile_save(&p)) {
            g.prof = p;
            g.profLoaded = true;
            logs(C_DIM, L"Profil gespeichert – Rückfall für die Schnellsuche (F6).");
        }
    }
}

// Zwischen den Suchschritten beobachten (kleinster/groesster Wert seit dem letzten Schritt).
static void track_step() {
    if (!g.sc.trackOn || g.sc.snap || freeze_on()) return;
    const u64 now = plat::now_ms();
    if (now < g.trackNext) return;
    scanner_track(&g.sc);
    const u64 dt = plat::now_ms() - now;
    g.trackNext = plat::now_ms() + (dt * 3 > 200 ? dt * 3 : 200);
}

// ================================================================ Aktionen: Automatik / Profil

static void act_auto_find() {
    if (freeze_complete()) { logs(C_YELLOW, L"Unendlich Leben ist bereits aktiv (F5 = aus)."); beep_err(); return; }
    g.autoOn = true;
    if (!g.ueReady) {
        if (g.ueNoticeShown || ue_status(g.ue) == UES_FAILED)
            logs(C_YELLOW, L"Automatik nicht verfügbar (Details in der Logdatei). Im Spiel manuell suchen: F8.");
        else
            logs(C_YELLOW, L"Die Spielstrukturen werden noch gelesen – bitte kurz warten (das Spiel startet noch).");
        beep_err();
        return;
    }
    if (scanner_active(&g.sc)) scanner_reset(&g.sc);   // laufende klassische Suche verwerfen
    switch (player_search(true)) {
        case SRCH_ON: break;
        case SRCH_NO_HEALTH: break;   // Meldung kommt aus player_search
        case SRCH_PAWN_UNKNOWN:
            logs(C_YELLOW, L"Du bist wohl noch nicht im Spiel (keine Spielfigur mit Leben gefunden). Falls doch: manuell suchen mit F8.");
            g.menuShown = true;
            beep_err();
            break;
        default:
            logs(C_YELLOW, L"Du bist noch nicht im Spiel – lade einen Spielstand, dann schaltet sich Unendlich Leben von selbst ein.");
            g.menuShown = true;
            beep_err();
            break;
    }
}

static int quick_find_try(bool requireAll) {
    core_quick_find(&g.prof, &g.mod, &g_qr);
    if (g_qr.n == 0) return 0;
    if (core_quick_max_per_entry(&g.prof, &g_qr) > 1) return 2;
    if (requireAll && core_quick_entries_found(&g.prof, &g_qr) < g.prof.count) return 3;
    FreezeItem items[FREEZE_MAX];
    const u32 n = core_items_from_quick(&g_qr, &g.prof, &g.mod, items, FREEZE_MAX);
    scanner_reset(&g.sc);
    g.sc.type = (VType)g.prof.type;
    freezer_enable(&g.fz, items, n);
    g.staleSeen = 0;
    g.reflectMode = false;
    return 1;
}
static void load_ambiguous() {
    scanner_reset(&g.sc);
    g.sc.type = (VType)g.prof.type;
    scanner_set_candidates(&g.sc, g_qr.addr, g_qr.val, g_qr.n);
    g.trackNext = plat::now_ms() + 200;
}
static void report_quick_on() {
    Text t;
    t_init(t);
    t_s(t, L"Profil: Spielfigur gefunden – Unendlich Leben AN (Zielwert ");
    t_value(t, (VType)g.prof.type, g.fz.items[0].target);
    t_s(t, L").");
    logt(C_GREEN, t);
    beep_on();
}
static void report_quick_ambiguous() {
    Text t;
    t_init(t);
    t_u(t, g_qr.n);
    t_s(t, L" mögliche Treffer – einen Treffer einstecken, F2 drücken, danach F5.");
    logt(C_YELLOW, t);
    beep_ok();
}

static void act_quick() {
    if (freeze_complete()) { logs(C_YELLOW, L"Unendlich Leben ist bereits aktiv."); beep_err(); return; }
    if (!g.profLoaded) { logs(C_YELLOW, L"Noch kein Profil vorhanden (entsteht nach einer klassischen Suche)."); beep_err(); return; }
    if (!profile_matches(g.prof, g.mod)) { logs(C_YELLOW, L"Profil passt nicht zu dieser Spielversion."); beep_err(); return; }
    if (!allow_manual_search(VK_F6_)) return;
    logs(C_DEFAULT, L"Schnellsuche über das Profil ...");
    switch (quick_find_try(false)) {
        case 1: report_quick_on(); break;
        case 2: freezer_disable(&g.fz); load_ambiguous(); report_quick_ambiguous(); break;
        default: logs(C_YELLOW, L"Nichts gefunden – bist du schon im Spiel?"); beep_err(); break;
    }
}

static void act_toggle_freeze() {
    if (freeze_on()) {
        freezer_disable(&g.fz);
        stat_log();
        restore_god();
        ue_journal_stop(g.ue);
        g.autoOn = false;
        g.reflectMode = false;
        g.refreshPending = false;
        logs(C_YELLOW, L"Unendlich Leben AUS. (Wieder an: F5 oder F1)");
        beep_off();
        return;
    }
    if (g.sc.haveCandidates && g.sc.count) { act_freeze_candidates(); return; }
    act_auto_find();
}

static void act_toggle_type() {
    if (freeze_on()) { logs(C_YELLOW, L"Erst Unendlich Leben ausschalten (F5)."); beep_err(); return; }
    scanner_reset(&g.sc);
    g.sc.type = g.sc.type == VT_F32 ? VT_I32 : VT_F32;
    logs(C_DEFAULT, g.sc.type == VT_F32 ? L"Datentyp: Kommazahl (Float, Standard). Neue klassische Suche mit F8."
                                        : L"Datentyp: Ganzzahl (Integer). Neue klassische Suche mit F8.");
    beep_ok();
}

// ================================================================ Automatik + Ueberwachung

// Spielfigur neu per Name suchen (Respawn, Schnellreise, Ladebildschirm, HUD neu aufgebaut).
static void reflect_refresh() {
    UEPlayer pl;
    const u32 n = ue_find(&pl);
    if (n && pl.pawn) { apply_ue_hits(n, pl, true); return; }
    // Keine (fertige) Spielfigur: vorhandene Werte (z. B. im PlayerState) weiter halten und gleich
    // erneut suchen.
    if (n) {
        FreezeItem items[FREEZE_MAX];
        const u32 k = core_items_from_ue(g_hits, n, items, FREEZE_MAX);
        freezer_enable(&g.fz, items, k);
        g.staleSeen = 0;
    }
    g.player = pl;
    g.inGame = pl.pawn != 0;
    if (!g.refreshPending) g.refreshTries = 0;
    g.refreshPending = true;
    g.refreshTries++;
    g.monitorNext = plat::now_ms() + (pl.controller && g.refreshTries < 10 ? 700 : 3000);
    if (!g.loadingShown) { logs(C_DIM, L"Spielfigur wird geladen – Leben wird gleich neu gefunden ..."); g.loadingShown = true; }
}

// Laeuft in jeder Runde: im Spiel? Leben einschalten? Spielfigur gewechselt?
static void player_step() {
    if (!g.ueReady || scanner_active(&g.sc)) return;
    const u64 now = plat::now_ms();
    if (g.reflectMode && freeze_on()) {            // Ueberwachung
        if (now < g.monitorNext) return;
        g.monitorNext = now + 500;
        if (g.refreshPending || ue_player_changed(g.ue, &g.player)) reflect_refresh();
        return;
    }
    if (!g.autoOn || freeze_complete()) return;
    bool full = now >= g.playerNextFull;
    if (!full && g.player.controller && now >= g.playerNextPoll) {
        g.playerNextPoll = now + MENU_POLL_MS;
        full = ue_player_changed(g.ue, &g.player);
    }
    if (!full) return;
    const SearchResult r = player_search(false);
    if ((r == SRCH_MENU || r == SRCH_NO_PC || r == SRCH_PAWN_UNKNOWN) && !g.menuShown) {
        logs(C_DIM, L"Warte, bis du im Spiel bist (Spielstand laden) ...");
        g.menuShown = true;
    }
}

static void check_stale() {
    if (!freeze_on()) return;
    const i32 st = __atomic_load_n(&g.fz.stale, __ATOMIC_SEQ_CST);
    if (st == g.staleSeen) return;
    g.staleSeen = st;
    const u32 active = freezer_active(&g.fz);
    if (g.reflectMode) { reflect_refresh(); return; }
    if (profile_usable()) {
        if (quick_find_try(true) == 1) { logs(C_DEFAULT, L"Spielfigur neu geladen – Unendlich Leben bleibt aktiv."); return; }
    }
    if (active == 0) {
        freezer_disable(&g.fz);
        scanner_reset(&g.sc);
        g.autoOn = true;
        g.playerNextFull = plat::now_ms() + 2000;
        logs(C_YELLOW, L"Adressen ungültig geworden (Ladebildschirm/Tod) – Unendlich Leben pausiert, Automatik sucht neu.");
        beep_off();
    }
}

// ================================================================ Ueberwachung des Einfrierens (v2.2)

static bool same_value(u8 type, u32 a, u32 b) {
    if (type == VT_I32) return a == b;
    float d = bits_f32(a) - bits_f32(b);
    if (d < 0) d = -d;
    float tol = bits_f32(b) * 1e-5f;
    if (tol < 0) tol = -tol;
    if (tol < 0.01f) tol = 0.01f;
    return d <= tol;
}

// Kopien bestaetigt: mit einfrieren
static void add_learned(const UECopy* cp, u32 n, u32 targetBits) {
    FreezeItem items[8];
    u32 k = 0;
    for (u32 i = 0; i < n && k < 8 && g.learned + k < 4; i++) {
        FreezeItem it;
        mem_zero(&it, sizeof(it));
        it.addr = cp[i].addr;
        it.owner = cp[i].owner;
        it.vtable = cp[i].vtable;
        it.outerVtable = cp[i].outerVtable;
        it.type = cp[i].type;
        it.kind = FZ_VALUE;
        it.target = cp[i].type == VT_F32 ? targetBits : (u32)(i32)(bits_f32(targetBits) + 0.5f);
        items[k++] = it;
    }
    const u32 base = g.fz.count;
    const u32 added = freezer_add(&g.fz, items, k);
    for (u32 i = 0; i < added; i++) {
        set_desc(base + i, cp[i].desc);
        Text t;
        t_init(t);
        t_s(t, L"Versteckte Kopie des Lebens gefunden: ");
        t_a(t, cp[i].desc);
        t_s(t, L" – wird jetzt mit eingefroren.");
        logt(C_GREEN, t);
    }
    g.learned += added;
}

// Ein Wert aus der Namenssuche musste korrigiert werden (Treffer). Liegt das Leben noch an einer
// zweiten, nicht benannten Stelle, hat diese jetzt denselben Wert - beim naechsten (anderen) Wert
// wird bestaetigt und mit eingefroren.
// Liegt v zwischen a und b (Float, mit Toleranz)? a/b: Leben vor und nach einem Spiel-Tick.
static bool in_span(u32 v, u32 a, u32 b) {
    if (same_value(VT_F32, v, a) || same_value(VT_F32, v, b)) return true;
    const float fv = bits_f32(v), fa = bits_f32(a), fb = bits_f32(b);
    return (fv >= fa && fv <= fb) || (fv >= fb && fv <= fa);
}

// Hat sich v seit der Suche (Wert was) in dieselbe Richtung und ungefaehr so weit bewegt wie das
// sichtbare Leben (jetzt now)? Das echte Leben ist dem sichtbaren oft ein paar Spiel-Ticks voraus.
static bool co_moving(u32 v, u32 was, u32 now) {
    const float fv = bits_f32(v), fw = bits_f32(was), fn = bits_f32(now);
    const float d = fn - fw, dv = fv - fw;
    if (d == 0.0f || (d > 0) != (dv > 0)) return false;
    const float ad = d < 0 ? -d : d, adv = dv < 0 ? -dv : dv;
    return adv >= ad * 0.5f && adv <= ad * 2.0f + 0.01f;
}

static u32 last_dip(u32 i) { return __atomic_load_n(&g.fz.items[i].lastDip, __ATOMIC_ACQUIRE); }

// Der Wert "dip" ist beim Aufruf bis zu ~100 ms alt; regeneriert das Spiel in der Zeit weiter, liegt das
// versteckte Leben schon hoeher. Deshalb wird immer gegen die Spanne bis zum frischesten Stand verglichen.
static void on_dip(u32 i, u32 dip) {
    if (i >= 4) return;
    const FreezeItem& it = g.fz.items[i];
    Pending& p = g_pend[i];
    if (p.n) {
        if (same_value(VT_F32, dip, p.dip)) return;   // derselbe Stand: auf eine Aenderung warten
        UECopy conf[8];
        u32 nc = 0;
        for (u32 k = 0; k < p.n && nc < 8; k++) {
            u64 vt = 0;
            u32 v = 0;
            if (!plat::proc_read(p.c[k].owner, &vt, 8) || vt != p.c[k].vtable) continue;
            const u32 before = last_dip(i);
            if (!plat::proc_read(p.c[k].addr, &v, 4)) continue;
            const u32 after = last_dip(i);
            bool match;
            if (p.c[k].type == VT_F32)
                match = !same_value(VT_F32, v, p.dip) &&
                        (in_span(v, dip, before) || in_span(v, before, after) || co_moving(v, p.dip, after));
            else
                match = (i32)v != (i32)(bits_f32(p.dip) + 0.5f) &&
                        ((i32)v == (i32)(bits_f32(dip) + 0.5f) || (i32)v == (i32)(bits_f32(after) + 0.5f));
            if (match) conf[nc++] = p.c[k];
        }
        p.n = 0;
        if (nc) { add_learned(conf, nc, it.target); return; }
    }
    const u64 now = plat::now_ms();
    if (now < p.nextTry) return;                    // zuletzt nichts gefunden: nicht bei jedem Bild neu suchen
    u64 objs[3] = { it.owner, g.player.pawn, g.player.playerState };
    u64 ex[FREEZE_MAX];
    for (u32 k = 0; k < g.fz.count; k++) ex[k] = g.fz.items[k].addr;
    const u32 fresh = last_dip(i);
    // Spanne um die gemessene Aenderung erweitern: das echte Leben kann dem sichtbaren voraus sein
    float lo = bits_f32(dip), hi = bits_f32(fresh);
    if (lo > hi) { const float t = lo; lo = hi; hi = t; }
    const float ext = hi - lo;
    u32 n = ue_find_copies_range(g.ue, objs, 3, f32_bits(lo - ext), f32_bits(hi + ext), ex, g.fz.count, p.c, 16);
    if (n == 0) {                                   // Spiel hat waehrend der Suche weitergezaehlt: einmal nachfassen
        const u32 fresh2 = last_dip(i);
        if (!same_value(VT_F32, fresh2, fresh)) n = ue_find_copies_range(g.ue, objs, 3, fresh, fresh2, ex, g.fz.count, p.c, 16);
        dip = fresh2;
    } else {
        dip = fresh;
    }
    if (n >= 16) p.nextTry = now + 2000;
    else if (n == 0) p.nextTry = now + 300;
    if (p.lines >= 40) { p.n = n < 16 ? n : 0; p.dip = dip; return; }
    p.lines++;
    Text t;
    t_init(t);
    t_s(t, L"Treffer abgefangen: ");
    t_a(t, g_fzDesc[i]);
    t_s(t, L" fiel auf ");
    t_value(t, VT_F32, dip);
    if (n >= 16) { t_s(t, L" – zu viele gleiche Werte, keine Kopiensuche"); p.n = 0; }
    else {
        t_s(t, L" – ");
        t_u(t, n);
        t_s(t, L" mögliche versteckte Kopie(n)");
        p.n = n;
        p.dip = dip;
    }
    diag_text(t);
    for (u32 k = 0; k < p.n && k < 8; k++) {
        Text d;
        t_init(d);
        t_s(d, L"    Kandidat ");
        t_a(d, p.c[k].desc);
        diag_text(d);
    }
}

// Statistik der Korrekturen ins Log (nur geaenderte Eintraege)
static void stat_log() {
    for (u32 i = 0; i < g.fz.count; i++) {
        const FreezeItem& it = g.fz.items[i];
        const u32 corr = __atomic_load_n(&it.corrections, __ATOMIC_RELAXED);
        const u32 fails = __atomic_load_n(&it.fails, __ATOMIC_RELAXED);
        if (corr == g.statCorr[i] && fails == g.statFails[i]) continue;
        Text t;
        t_init(t);
        t_s(t, L"Freeze-Statistik ");
        t_a(t, g_fzDesc[i]);
        t_s(t, L": ");
        t_u(t, corr);
        t_s(t, L" Korrekturen (+");
        t_u(t, corr - g.statCorr[i]);
        t_s(t, L" seit ");
        t_secs(t, plat::now_ms() - g.statStart);
        t_s(t, L")");
        if (it.kind == FZ_VALUE && corr) {
            t_s(t, L", tiefster Wert ");
            t_value(t, (VType)it.type, it.minSeen);
            t_s(t, L", zuletzt ");
            t_value(t, (VType)it.type, it.lastDip);
        }
        if (fails) { t_s(t, L", Schreibfehler "); t_u(t, fails); t_s(t, L" (Code "); t_u(t, it.lastErr); t_s(t, L")"); }
        if (!it.active) t_s(t, L", inaktiv");
        diag_text(t);
        g.statCorr[i] = corr;
        g.statFails[i] = fails;
    }
    g.statStart = plat::now_ms();
}

static void freeze_watch() {
    if (!freeze_on()) return;
    const u64 now = plat::now_ms();
    // a) Schreibfehler sofort melden
    if (!g.failWarned) {
        for (u32 i = 0; i < g.fz.count; i++) {
            if (!__atomic_load_n(&g.fz.items[i].fails, __ATOMIC_ACQUIRE)) continue;
            g.failWarned = true;
            Text t;
            t_init(t);
            t_s(t, L"Schreiben in den Spielspeicher schlägt fehl (Fehler ");
            t_u(t, __atomic_load_n(&g.fz.items[i].lastErr, __ATOMIC_RELAXED));
            t_s(t, L"). Virenscanner-Ausnahme für den Trainer-Ordner anlegen oder Trainer als Administrator starten.");
            logt(C_RED, t);
            beep_err();
            break;
        }
    }
    // b) versteckte Kopien lernen
    if (g.reflectMode && g.learned < 4 && now >= g.learnNext) {
        // Wartet eine Kopie auf Bestaetigung, jede Runde nachsehen: regeneriert das Spiel schnell,
        // ist der naechste (andere) Wert sonst schon vorbei, bevor er gesehen wird.
        bool pending = false;
        for (u32 k = 0; k < 4; k++) pending |= g_pend[k].n != 0;
        g.learnNext = now + (pending ? 20 : 100);
        for (u32 i = 0; i < g.ueItems && i < g.fz.count; i++) {
            FreezeItem& it = g.fz.items[i];
            if (it.kind != FZ_VALUE || it.type != VT_F32 || !it.active) continue;
            const u32 corr = __atomic_load_n(&it.corrections, __ATOMIC_ACQUIRE);
            if (corr == g.seenCorr[i]) continue;
            g.seenCorr[i] = corr;
            on_dip(i, __atomic_load_n(&it.lastDip, __ATOMIC_RELAXED));
            break;
        }
    }
    // c) Statistik ins Log (alle 3 s, nur bei Aenderung)
    if (now >= g.statNext) {
        g.statNext = now + 3000;
        stat_log();
    }
    // d) Aenderungs-Journal (Diagnose)
    if (g.reflectMode && now >= g.journalNext) {
        g.journalNext = now + 250;
        ue_journal_step(g.ue);
    }
}

// ================================================================ Prozess

static void try_attach() {
    const u64 now = plat::now_ms();
    if (now < g.nextProcessCheck) return;
    g.nextProcessCheck = now + 1000;
    const u32 pid = win_find_process(GAME_EXE);
    if (!pid) {
        if (!g.waitingShown) { logs(C_DEFAULT, L"Warte auf Dead Island 2 ... (Spiel starten)"); g.waitingShown = true; }
        return;
    }
    u32 err = 0;
    if (!win_open_process(pid, &err)) {
        if (!g.deniedShown) {
            Text t;
            t_init(t);
            t_s(t, L"Kein Zugriff auf das Spiel (Fehler ");
            t_u(t, err);
            t_s(t, L"). Trainer bitte als Administrator starten.");
            logt(C_RED, t);
            g.deniedShown = true;
            beep_err();
        }
        return;
    }
    u64 base = 0, size = 0;
    if (!win_main_module(pid, GAME_EXE, &base, &size) || !win_module_info(base, size, &g.mod)) {
        win_close_process();
        return;
    }
    g.attached = true;
    g.pid = pid;
    g.waitingShown = false;
    g.deniedShown = false;
    Text t;
    t_init(t);
    t_s(t, L"Dead Island 2 gefunden (PID ");
    t_u(t, pid);
    t_s(t, L", Spielversion ");
    t_hex(t, g.mod.timestamp);
    t_s(t, L").");
    logt(C_GREEN, t);
    t_init(t);
    t_s(t, L"Modul ");
    t_hex(t, g.mod.base);
    t_s(t, L" +");
    t_hex(t, g.mod.size);
    t_s(t, L", .rdata ");
    t_hex(t, g.mod.rdataBegin);
    t_s(t, L"-");
    t_hex(t, g.mod.rdataEnd);
    t_s(t, L", .data ");
    t_hex(t, g.mod.dataBegin);
    t_s(t, L"-");
    t_hex(t, g.mod.dataEnd);
    diag_text(t);
    beep_ok();

    g.ue = ue_create(g.mod, diag_cb, nullptr);
    g.ueReady = false;
    g.ueAttempts = 0;
    g.ueFailStreak = 0;
    g.ueNext = now + 1500;
    g.ueNoticeShown = false;
    mem_zero(&g.player, sizeof(g.player));
    g.inGame = false;
    g.playerNextFull = 0;
    g.noHealthPawn = 0;
    g.reflectMode = false;
    g.refreshPending = false;
    g.autoOn = true;
    g.menuShown = true;   // die naechste Zeile sagt schon, worauf gewartet wird
    logs(C_DEFAULT, L"Sobald du im Spiel bist (Spielstand geladen), schaltet sich Unendlich Leben automatisch ein.");
}

static void check_alive() {
    if (win_process_alive()) return;
    freezer_disable(&g.fz);
    scanner_reset(&g.sc);
    win_close_process();
    ue_destroy(g.ue);
    g.ue = nullptr;
    g.ueReady = false;
    g.attached = false;
    g.autoOn = false;
    g.reflectMode = false;
    g.refreshPending = false;
    logs(C_YELLOW, L"Dead Island 2 wurde beendet.");
}

// ================================================================ Start

static void print_header() {
    color(C_CYAN);
    out(L"\r\n  ==================================================================\r\n");
    out(L"     DEAD ISLAND 2 TRAINER  –  Unendlich Leben                 v2.2\r\n");
    out(L"  ==================================================================\r\n");
    const wchar_t* keys[] = {
        L"",   L"Automatisch: Sobald du im Spiel bist, wird das Leben gefunden und eingefroren.",
        L"F1", L"Jetzt suchen / wieder einschalten",
        L"F5", L"Unendlich Leben AN / AUS",
        L"",   L"",
        L"",   L"Manuelle Suche – nur falls die Automatik nichts findet:",
        L"F8", L"Neue Suche starten (im Spiel, bei vollem Leben)",
        L"F2", L"Treffer eingesteckt (sofort drücken)",
        L"F3", L"Leben ist gestiegen (Regeneration/Heilung)",
        L"F4", L"Leben ist wieder ganz voll und steht still",
        L"F6", L"Schnellsuche mit gespeichertem Profil",
        L"F9", L"Datentyp Float/Integer",
    };
    for (u32 i = 0; i < sizeof(keys) / sizeof(keys[0]); i += 2) {
        if (!keys[i][0] && !keys[i + 1][0]) { out(L"\r\n"); continue; }
        color(C_WHITE);
        out(L"     ");
        out(keys[i][0] ? keys[i] : L"  ");
        color(keys[i][0] ? C_DEFAULT : C_DIM);
        out(L"   ");
        out(keys[i + 1]);
        out(L"\r\n");
    }
    color(C_DIM);
    out(L"\r\n     Die Tasten funktionieren auch im Spiel. Beenden: Fenster schließen.\r\n");
    out(L"     Nur für Solo-Spiel bzw. als Host. Protokoll: DeadIsland2Trainer.log\r\n");
    color(C_CYAN);
    out(L"  ------------------------------------------------------------------\r\n");
    color(C_DEFAULT);
}

// Fenster wird geschlossen: Unverwundbar-Schalter zuruecksetzen, damit das Spiel normal weiterlaeuft
static BOOL ctrl_handler(DWORD) {
    if (g.attached && freeze_on()) {
        freezer_disable(&g.fz);
        restore_god();
    }
    return 0;
}

static void wait_enter() {
    out(L"\r\nEnter drücken zum Beenden ...");
    wchar_t b[8];
    DWORD r = 0;
    FlushConsoleInputBuffer(g_in);
    ReadConsoleW(g_in, b, 8, &r, nullptr);
}

extern "C" void trainer_main() {
    g_out = GetStdHandle(W_STD_OUTPUT_HANDLE);
    g_in  = GetStdHandle(W_STD_INPUT_HANDLE);
    DWORD mode = 0;
    // QuickEdit aus: ein Klick ins Fenster wuerde sonst die Ausgabe (und damit die Hotkeys) anhalten
    if (GetConsoleMode(g_in, &mode)) SetConsoleMode(g_in, (mode & ~W_ENABLE_QUICK_EDIT_MODE) | W_ENABLE_EXTENDED_FLAGS);
    SetConsoleTitleW(L"Dead Island 2 Trainer – Unendlich Leben");
    SetConsoleCtrlHandler(ctrl_handler, 1);
    print_header();
    log_open();
    logs(C_DIM, L"Dead Island 2 Trainer v2.2 gestartet.");

    timeBeginPeriod(1);
    scanner_init(&g.sc);
    freezer_init(&g.fz, 2);
    if (!freezer_start(&g.fz)) {
        logs(C_RED, L"Interner Fehler: Hintergrund-Thread konnte nicht gestartet werden.");
        wait_enter();
        return;
    }
    exe_dir_file(g_profilePath, PROFILE_FN);
    appdata_file(g_profilePath2, PROFILE_FN);
    g.profLoaded = profile_load(&g.prof);
    if (!plat::thread_start(key_thread, nullptr)) {
        logs(C_RED, L"Interner Fehler: Tastatur-Thread konnte nicht gestartet werden.");
        wait_enter();
        return;
    }

    for (;;) {
        if (!g.attached) {
            try_attach();
            drop_keys();
            plat::sleep_ms(50);
            continue;
        }
        check_alive();
        if (!g.attached) continue;
        check_stale();

        const int vk = take_key();
        switch (vk) {
            case VK_F1_: act_auto_find(); break;
            case VK_F2_: act_filter(FK_DECREASED); break;
            case VK_F3_: act_filter(FK_INCREASED); break;
            case VK_F4_: act_filter(FK_UNCHANGED); break;
            case VK_F5_: act_toggle_freeze(); break;
            case VK_F6_: act_quick(); break;
            case VK_F8_: act_classic_search(); break;
            case VK_F9_: act_toggle_type(); break;
            default: break;
        }
        if (vk) drop_keys();
        ue_step();
        player_step();
        freeze_watch();
        track_step();
        plat::sleep_ms(25);
    }
}
